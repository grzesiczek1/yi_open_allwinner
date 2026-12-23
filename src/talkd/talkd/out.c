/*
 * MIT License
 *
 * Copyright (c) 2026 roleo
 *
 * Permission is hereby granted, free of charge, to any person obtaining a copy
 * of this software and associated documentation files (the "Software"), to deal
 * in the Software without restriction, including without limitation the rights
 * to use, copy, modify, merge, publish, distribute, sublicense, and/or sell
 * copies of the Software, and to permit persons to whom the Software is
 * furnished to do so, subject to the following conditions:
 *
 * The above copyright notice and this permission notice shall be included in all
 * copies or substantial portions of the Software.
 *
 * THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
 * IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
 * FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE
 * AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
 * LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
 * OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE
 * SOFTWARE.
 */

/**
 * @file out.c
 * @brief ALSA output of talkd: mixer of the sources, speaker amplifier, volume.
 *
 * The mixer thread takes PERIOD samples from every started source (the ones
 * not started yet are prebuffering), adds them with their gain, clips and
 * writes to ALSA (blocking: the sound card sets the pace). A live source that
 * runs dry (network jitter) is silence for that period. With no active source
 * the output drains, the amplifier goes off and the thread sleeps.
 *
 * Device: "default" of the libasound of the firmware (/usr/share/alsa), 16 kHz
 * mono s16; hardware volume: mixer control "LINEOUT volume" (0-31) of hw:0.
 * Amplifier: cpld_periph 16 (on) / 17 (off); turned on again every second while
 * playing.
 */

#include <alsa/asoundlib.h>
#include <errno.h>
#include <math.h>
#include <fcntl.h>
#include <mqueue.h>
#include <stdio.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/prctl.h>
#include <unistd.h>

#include "talkd.h"

#define PERIOD          512             /**< samples per mixer period: 32 ms */
#define LATENCY_US      120000          /**< ALSA buffer */
#define PREBUF          1600            /**< 100 ms before a source starts */
#define AMP_REFRESH_MS  1000            /**< the amplifier is turned on again this often while playing */
#define CPLD_DEV        "/dev/cpld_periph" /**< device of the speaker amplifier */
#define CPLD_SPK_ON     _IOC(0, 0x70, 16, 0) /**< ioctl: amplifier on */
#define CPLD_SPK_OFF    _IOC(0, 0x70, 17, 0) /**< ioctl: amplifier off */
#define IPC_QUEUE       "/ipc_dispatch" /**< message queue of dispatcher */
#define MIXER_CARD      "hw:0"          /**< card of the hardware volume */
#define MIXER_ELEM      "LINEOUT volume" /**< mixer control of the hardware volume (0-31) */

/** @brief Configuration given to out_start(). */
static struct out_cfg cfg;
static void mixer_set(const char *card, const char *name, int value, int is_enum);

/**
 * @brief Mixer control that connects the microphone (half duplex).
 *
 * Half duplex: the microphone is disconnected from the codec input mixer while
 * the speaker plays, and connected again #ECHO_TAIL_MS after the last sample.
 * The AEC of the MPP AI removes about 20 dB of echo but damages the voice of who
 * speaks at the same time (y291ga, 01/12: speaker a few cm from the microphone,
 * echo 85 dB against a voice of 60 dB; also with the gain at 100 %), so it stays
 * off; this way the remote side never hears itself back and the sound detection
 * of avd doesn't react to the speaker.
 */
#define MIC_SWITCH      "Left Input Mixer MIC1 Boost"
/** @brief ms after the last sample before the microphone is connected again. */
#define ECHO_TAIL_MS    150
/**
 * @brief Connect or disconnect the microphone (only in half duplex mode).
 * @param on 1 = connected, 0 = disconnected
 */
static void mic(int on)
{
    if (cfg.half_duplex) mixer_set("hw:0", MIC_SWITCH, on, 0);
}
static snd_pcm_t *pcm, *ref_pcm;        /**< speaker output; daudio0 playback of the AEC reference (NULL = none) */
static pthread_t th;                    /**< mixer thread */
static volatile int running;            /**< the mixer thread must keep running */
static volatile int playing;            /**< the speaker is playing (amplifier on) */
static int wake;                        /**< pipe to the main thread: space in the rings */
static pthread_cond_t cond = PTHREAD_COND_INITIALIZER; /**< wakes the idle mixer (out_kick()) */

/**
 * @brief Threshold of the soft limiter: 75 % of full scale.
 *
 * Soft limiter: below KNEE the samples pass unchanged, above they are compressed
 * smoothly towards full scale (tanh) instead of being clipped. The small speakers
 * of the cameras need a high gain (the prompts peak at 41 % of full scale).
 */
#define KNEE 24576
/**
 * @brief Soft limiter (see #KNEE).
 * @param v sample of the mix, any range
 * @return the limited sample
 */
static int16_t limit(int64_t v)
{
    double x, room = 32767 - KNEE;

    if (v >= -KNEE && v <= KNEE) return (int16_t) v;
    x = (double) (v > 0 ? v - KNEE : -v - KNEE);
    x = KNEE + room * tanh(x / room);
    return (int16_t) (v > 0 ? x : -x);
}

/**
 * @brief Turn the speaker amplifier on or off (ioctl on cpld_periph), if enabled.
 * @param on 1 = on, 0 = off
 */
static void amp(int on)
{
    int fd;

    if (!cfg.amp) return;
    fd = open(CPLD_DEV, O_RDWR);
    if (fd < 0) return;
    ioctl(fd, on ? CPLD_SPK_ON : CPLD_SPK_OFF, 0);
    close(fd);
}

/**
 * @brief Send a message to dispatcher (its POSIX queue), if enabled.
 * @param code 0x1025 = the speaker starts, 0x1026 = it stops
 */
static void dispatch_msg(uint16_t code)
{
    unsigned char msg[16] = { 1, 0, 0, 0, 2, 0, 0, 0 };
    mqd_t q;

    if (!cfg.dispatcher) return;
    q = mq_open(IPC_QUEUE, O_WRONLY | O_NONBLOCK);
    if (q == (mqd_t) -1) return;
    msg[8] = msg[10] = code & 0xff;
    msg[9] = msg[11] = code >> 8;
    mq_send(q, (const char *) msg, sizeof(msg), 0);
    mq_close(q);
}

/** @brief Set and/or read the hardware volume, in % of the range of the control. */
int out_volume(int set)
{
    snd_mixer_t *m = NULL;
    snd_mixer_selem_id_t *sid;
    snd_mixer_elem_t *e;
    long min, max, v;
    int ret = -1;

    if (snd_mixer_open(&m, 0) < 0) return -1;
    if (snd_mixer_attach(m, MIXER_CARD) < 0 || snd_mixer_selem_register(m, NULL, NULL) < 0 ||
        snd_mixer_load(m) < 0)
        goto out;
    snd_mixer_selem_id_alloca(&sid);
    snd_mixer_selem_id_set_name(sid, MIXER_ELEM);
    e = snd_mixer_find_selem(m, sid);
    if (!e || snd_mixer_selem_get_playback_volume_range(e, &min, &max) < 0 || max <= min) goto out;
    if (set >= 0) {
        if (set > 100) set = 100;
        snd_mixer_selem_set_playback_volume_all(e, min + ((max - min) * set + 50) / 100);
    }
    if (snd_mixer_selem_get_playback_volume(e, 0, &v) == 0)
        ret = (int) (((v - min) * 100 + (max - min) / 2) / (max - min));
out:
    snd_mixer_close(m);
    return ret;
}

/** @brief Whether the speaker is playing. */
int out_playing(void)
{
    return playing;
}

/**
 * @brief Whether a source takes part in the mix: data in the ring, or more coming.
 *
 * A file is read at will: active until its end. A stream (socket) is active
 * only while data arrives (the last idle_ms): an open connection that sends
 * nothing (an RTSP session without voice) doesn't keep the amplifier on.
 *
 * @param s source (called with lock held)
 * @param t current time (now_ms())
 * @return 1 if active, 0 if not
 */
static int active(struct source *s, long long t)
{
    unsigned avail = s->head - s->tail;

    if (avail > 0) return 1;
    if (s->eof) return 0;
    if (s->kind == S_FILE) return 1;
    return s->last_data && t - s->last_data < cfg.idle_ms;
}

/**
 * @brief Mixer thread.
 *
 * Every period: mixes PERIOD samples of every started source with its gain,
 * applies the gain of the mix and the limiter, writes to ALSA. Starts and
 * stops the playback (amplifier, microphone, dispatcher) when sources become
 * active or inactive; marks done the sources finished; wakes the main thread.
 *
 * @param arg unused
 * @return NULL
 */
static void *mixer_thread(void *arg)
{
    static int32_t acc[PERIOD];
    static int16_t buf[PERIOD];
    long long t, last_amp = 0, start = 0;
    snd_pcm_sframes_t r;
    struct timespec ts;
    int i, k, any, n;
    char c = 0;

    (void) arg;
    prctl(PR_SET_NAME, "mixer");
    while (running) {
        memset(acc, 0, sizeof(acc));
        any = 0;
        t = now_ms();
        pthread_mutex_lock(&lock);
        for (k = 0; k < MAX_SOURCES; k++) {
            struct source *s = &sources[k];
            unsigned avail;
            if (!s->used || s->done) continue;
            avail = s->head - s->tail;
            if (!active(s, t)) {
                if (s->eof) s->done = 1;        /* played: the main thread frees it */
                s->started = 0;                 /* prebuffer again when data comes back */
                continue;
            }
            any = 1;
            if (!s->started && (avail >= (s->prebuf ? s->prebuf : PREBUF) || s->eof)) s->started = 1;
            if (!s->started) continue;
            n = avail < PERIOD ? (int) avail : PERIOD;
            for (i = 0; i < n; i++)
                acc[i] += s->ring[(s->tail + i) % RING] * s->gain / 100;
            s->tail += n;
            s->played += n;
        }
        if (!any) {
            pthread_mutex_unlock(&lock);
            if (playing) {
                snd_pcm_drain(pcm);         /* play what is in the ALSA buffer */
                amp(0);
                usleep(ECHO_TAIL_MS * 1000);
                mic(1);
                dispatch_msg(0x1026);
                playing = 0;
                if (debug) printf("out: stop after %lld ms\n", now_ms() - start);
            }
            if (write(wake, &c, 1) < 0) { /* the main thread frees the sources done */ }
            pthread_mutex_lock(&lock);
            clock_gettime(CLOCK_REALTIME, &ts);
            ts.tv_nsec += 100000000;
            if (ts.tv_nsec >= 1000000000) {
                ts.tv_sec++;
                ts.tv_nsec -= 1000000000;
            }
            pthread_cond_timedwait(&cond, &lock, &ts);
            pthread_mutex_unlock(&lock);
            continue;
        }
        pthread_mutex_unlock(&lock);
        if (write(wake, &c, 1) < 0) { /* full pipe: the main thread is already awake */ }

        if (!playing) {
            playing = 1;
            start = t;
            snd_pcm_prepare(pcm);
            mic(0);
            amp(1);
            last_amp = t;
            dispatch_msg(0x1025);
            if (debug) printf("out: start\n");
        } else if (t - last_amp >= AMP_REFRESH_MS) {
            amp(1);
            last_amp = t;
        }
        for (i = 0; i < PERIOD; i++) {
            buf[i] = limit((int64_t) acc[i] * cfg.gain / 100);
        }
        r = snd_pcm_writei(pcm, buf, PERIOD);
        if (r < 0) {
            if (debug) printf("out: %s\n", snd_strerror(r));
            snd_pcm_recover(pcm, r, 1);
        }
    }
    if (playing) {
        snd_pcm_drop(pcm);
        amp(0);
        mic(1);
        dispatch_msg(0x1026);
        playing = 0;
    }
    return NULL;
}

/** @brief Wake the mixer when a source gets data. */
void out_kick(void)
{
    pthread_cond_signal(&cond);
}

/**
 * @brief Set a mixer control by name: enum item or playback switch.
 * @param card    card ("hw:0")
 * @param name    name of the control
 * @param value   enum item index, or switch value
 * @param is_enum 1 = enum control, 0 = playback switch
 */
static void mixer_set(const char *card, const char *name, int value, int is_enum)
{
    snd_mixer_t *m;
    snd_mixer_selem_id_t *sid;
    snd_mixer_elem_t *e;

    if (snd_mixer_open(&m, 0) < 0) return;
    if (snd_mixer_attach(m, card) == 0 && snd_mixer_selem_register(m, NULL, NULL) == 0 && snd_mixer_load(m) == 0) {
        snd_mixer_selem_id_alloca(&sid);
        snd_mixer_selem_id_set_name(sid, name);
        e = snd_mixer_find_selem(m, sid);
        if (!e) fprintf(stderr, "out: %s: no control '%s'\n", card, name);
        else if (is_enum) snd_mixer_selem_set_enum_item(e, 0, value);
        else snd_mixer_selem_set_playback_switch_all(e, value);
    }
    snd_mixer_close(m);
}

/**
 * @brief Prepare the reference of the echo cancellation (AEC of avd).
 *
 * The MPP AI takes the speaker signal from the I2S card daudio0 (hw:1), looped
 * back from the codec output: this works only in "hub" mode and with the daudio0 playback open and prepared, which
 * MPP does when it enables its AO (audioHw_AO_Enable). The speaker belongs to
 * talkd, so talkd does it: codec hub mode = hub_enable, daudio0 hub mode =
 * hub_enable, loopback on, daudio0 playback opened and prepared (nothing is
 * written to it). Without it the reference is silence and the AEC cancels nothing.
 * On errors a message is printed and ref_pcm stays NULL.
 */
static void aec_ref_open(void)
{
    int err;

    mixer_set("hw:0", "codec hub mode", 1, 1);
    mixer_set("hw:1", "sunxi daudio audio hub mode", 2, 1);
    mixer_set("hw:1", "sunxi daudio loopback debug", 1, 0);
    if ((err = snd_pcm_open(&ref_pcm, cfg.aec_ref, SND_PCM_STREAM_PLAYBACK, 0)) < 0 ||
        (err = snd_pcm_set_params(ref_pcm, SND_PCM_FORMAT_S16_LE, SND_PCM_ACCESS_RW_INTERLEAVED,
                                  1, OUT_RATE, 1, LATENCY_US)) < 0 ||
        (err = snd_pcm_prepare(ref_pcm)) < 0) {
        fprintf(stderr, "out: AEC reference %s: %s\n", cfg.aec_ref, snd_strerror(err));
        if (ref_pcm) snd_pcm_close(ref_pcm);
        ref_pcm = NULL;
    }
}

/** @brief Open the ALSA output and start the mixer thread. */
int out_start(const struct out_cfg *c, int wake_fd)
{
    int err;

    cfg = *c;
    wake = wake_fd;
    if ((err = snd_pcm_open(&pcm, cfg.device, SND_PCM_STREAM_PLAYBACK, 0)) < 0) {
        fprintf(stderr, "out: open %s: %s\n", cfg.device, snd_strerror(err));
        return -1;
    }
    if ((err = snd_pcm_set_params(pcm, SND_PCM_FORMAT_S16_LE, SND_PCM_ACCESS_RW_INTERLEAVED,
                                  1, OUT_RATE, 1, LATENCY_US)) < 0) {
        fprintf(stderr, "out: %s: %s\n", cfg.device, snd_strerror(err));
        snd_pcm_close(pcm);
        return -1;
    }
    if (cfg.aec_ref && *cfg.aec_ref) aec_ref_open();
    mic(1);                             /* connected, also after a crash with the speaker on */
    running = 1;
    if (pthread_create(&th, NULL, mixer_thread, NULL) != 0) {
        snd_pcm_close(pcm);
        return -1;
    }
    return 0;
}

/** @brief Stop the mixer thread and close the ALSA outputs. */
void out_stop(void)
{
    if (!running) return;
    running = 0;
    pthread_cond_signal(&cond);
    pthread_join(th, NULL);
    snd_pcm_close(pcm);
    if (ref_pcm) snd_pcm_close(ref_pcm);
    ref_pcm = NULL;
}
