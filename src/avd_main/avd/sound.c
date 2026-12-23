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
 * @file sound.c
 * @brief Sound detection on the microphone (PCM 16 kHz mono).
 *
 * Abnormal sound:
 *   - every 25 ms (400 samples): energy, zero crossings, samples above 1% of full scale;
 *   - every second: level = 20 log10(rms / 2e-5) with rms in [0, 1] (a "dB SPL" scale
 *     where full scale is 94 dB), zero crossings and loud samples of the second;
 *   - over the last 10 seconds: at least 3 seconds at or above the threshold (with more
 *     than 5 loud samples) and at least 4 seconds with more than 1000 zero crossings
 *     (sound not only at low frequency) -> event, then the history restarts.
 *
 * Baby crying: here a heuristic on the features of a cry: above the room
 * noise, strongly periodic (voiced) with a high fundamental (250-700 Hz, adult
 * speech is mostly below 250 Hz), in repeated bursts, with a pitch that moves (a
 * steady beep or alarm tone doesn't). Every 32 ms frame (decimated to 8 kHz):
 * normalised autocorrelation for lags 11-32 (727-250 Hz); a frame is "cry" if it is
 * CRY_MARGIN dB above the noise floor and the peak is >= 0.5. Over the last 10 s: at
 * least 35% cry frames, at least 3 bursts (runs of >= 0.4 s) and a pitch spread
 * (standard deviation) of at least 25 Hz -> event.
 * The level is relative to the room, not detect.sound.threshold.
 *
 * Start and stop: an event starts when its condition is met (at most one start
 * every detect.sound.interval seconds) and lasts while the condition holds; the
 * stop comes HOLD_MS after the condition was last met (the 10 s windows already
 * keep it for a few seconds after the sound). A restart of the detection (new
 * configuration) or the exit of avd sends the stop of the events in progress.
 * Noise floor: the level of the seconds, following the decreases at once and the
 * increases by 0.1 dB/s (a long cry raises it only a little).
 */

#include <errno.h>
#include <fcntl.h>
#include <math.h>
#include <mqueue.h>
#include <stdio.h>
#include <string.h>

#include "sound.h"

/** @brief Sample rate. */
#define RATE        16000
/** @brief Abnormal sound: block of 25 ms. */
#define BLOCK       400
/** @brief Blocks in a second. */
#define BLOCKS_SEC  40
/** @brief Abnormal sound: history in seconds. */
#define HIST        10
/** @brief Cry: frame of 32 ms. */
#define FRAME       512
/** @brief Frame decimated to 8 kHz. */
#define DEC         (FRAME / 2)
/** @brief Minimum autocorrelation lag: 727 Hz at 8 kHz. */
#define LAG_MIN     11
/** @brief Maximum autocorrelation lag: 250 Hz. */
#define LAG_MAX     32
/** @brief Cry frames in 10 s. */
#define WIN         312
/** @brief Minimum burst, in frames: ~0.4 s (speech syllables are shorter). */
#define BURST_MIN   12
/** @brief Message queue of dispatcher, for the events. */
#define IPC_QUEUE   "/ipc_dispatch"
/** @brief dB above the noise floor for a cry frame. */
#define CRY_MARGIN  8
/** @brief Stop of an event: ms after its condition was last met. */
#define HOLD_MS     10000

/** @brief Event message to dispatcher: baby crying (target dispatcher, source avd, like the motion events). */
static const unsigned char msg_cry[16]   = { 1, 0, 0, 0, 2, 0, 0, 0, 0x02, 0x60, 0x02, 0x60, 0, 0, 0, 0 };
/** @brief Event message to dispatcher: baby crying stop (0x6003, not of the Yi firmware). */
static const unsigned char msg_cry_stop[16]   = { 1, 0, 0, 0, 2, 0, 0, 0, 0x03, 0x60, 0x03, 0x60, 0, 0, 0, 0 };
/** @brief Event message to dispatcher: abnormal sound. */
static const unsigned char msg_sound[16] = { 1, 0, 0, 0, 2, 0, 0, 0, 0x04, 0x60, 0x04, 0x60, 0, 0, 0, 0 };
/** @brief Event message to dispatcher: abnormal sound stop (0x6005, not of the Yi firmware). */
static const unsigned char msg_sound_stop[16] = { 1, 0, 0, 0, 2, 0, 0, 0, 0x05, 0x60, 0x05, 0x60, 0, 0, 0, 0 };

/** @brief Configuration (copy). */
static struct sound_cfg cfg;
/** @brief At least one detection is on. */
static int on;
/** @brief Noise floor in dB, 0 = not known yet. */
static double noise_floor;
/** @brief Last values, for tests (see sound.h). */
int sound_last_db, sound_last_cry_pct;

/**
 * @brief Send an event message to dispatcher (/ipc_dispatch); with SOUND_TEST only printed.
 * @param msg  16 byte message
 * @param name name of the event, for the log
 * @param db   level, for the log
 */
static void send_event(const unsigned char *msg, const char *name, int db)
{
    mqd_t q;

    printf("sound: %s (%d dB)\n", name, db);
#ifdef SOUND_TEST                               /* host test: no message queue */
    return;
#endif
    q = mq_open(IPC_QUEUE, O_WRONLY | O_NONBLOCK);
    if (q == (mqd_t) -1) {
        fprintf(stderr, "sound: %s: %s\n", IPC_QUEUE, strerror(errno));
        return;
    }
    mq_send(q, (const char *) msg, 16, 0);
    mq_close(q);
}

/**
 * @brief Level in dB "SPL" (20 log10(rms / 2e-5), full scale = 94 dB).
 * @param sum_sq sum of the squares of the samples normalised to [-1, 1]
 * @param n      number of samples
 * @return the level, 0 for silence
 */
static double level_db(double sum_sq, int n)
{
    double rms = sqrt(sum_sq / n);              /* normalised to [0, 1] */

    return rms > 0 ? 20 * log10(rms / 2e-5) : 0;
}

/* ------------------------------------------------------------------------ */
/* Abnormal sound                                                           */

/** @brief State of the abnormal sound detection. */
static struct {
    double blk_sq, sec_sq;          /**< sum of the squares of the block and of the second */
    int blk_n, blocks, sec_zc, sec_loud;    /**< samples in the block, blocks in the second, zero crossings and loud samples of the second */
    int16_t prev;                   /**< previous sample */
    int db[HIST], zc[HIST], loud[HIST], n;  /**< history of the seconds (oldest first), seconds in it */
    long long last_event;           /**< time of the last start (ms), 0 = none */
    long long last_true;            /**< time the condition was last met (ms) */
    int active;                     /**< between start and stop */
} ab;

/**
 * @brief End of a second: level, noise floor, history; decides the abnormal sound start and stop.
 * @param t time in ms
 */
static void abnormal_second(long long t)
{
    int i, n_level = 0, n_zc = 0, db = (int) level_db(ab.sec_sq, RATE);

    memmove(ab.db, ab.db + 1, (HIST - 1) * sizeof(int));
    memmove(ab.zc, ab.zc + 1, (HIST - 1) * sizeof(int));
    memmove(ab.loud, ab.loud + 1, (HIST - 1) * sizeof(int));
    ab.db[HIST - 1] = db;
    ab.zc[HIST - 1] = ab.sec_zc;
    ab.loud[HIST - 1] = ab.sec_loud;
    if (ab.n < HIST) ab.n++;
    sound_last_db = db;
    if (noise_floor == 0 || db < noise_floor) noise_floor = db;
    else noise_floor += 0.1;
    ab.sec_sq = 0;
    ab.sec_zc = ab.sec_loud = 0;
    if (!cfg.abnormal || ab.n < HIST) return;

    for (i = 0; i < HIST; i++) {
        if (ab.db[i] >= cfg.threshold && ab.loud[i] > 5) n_level++;
        if (ab.zc[i] > 1000) n_zc++;
    }
    if (n_level >= 3 && n_zc >= 4) {
        ab.last_true = t;
        if (!ab.active && (!ab.last_event || t - ab.last_event >= cfg.interval * 1000LL)) {
            send_event(msg_sound, "abnormal sound", db);
            ab.last_event = t;
            ab.active = 1;
        }
        if (!ab.active) ab.n = 0;               /* within the interval: start again */
    } else if (ab.active && t - ab.last_true >= HOLD_MS) {
        send_event(msg_sound_stop, "abnormal sound stop", db);
        ab.active = 0;
    }
}

/**
 * @brief Abnormal sound: feed samples (energy, zero crossings, loud samples).
 * @param x samples
 * @param n number of samples
 * @param t time in ms
 */
static void abnormal_feed(const int16_t *x, int n, long long t)
{
    int i;
    double v;

    for (i = 0; i < n; i++) {
        v = x[i] / 32768.0;
        ab.blk_sq += v * v;
        if ((x[i] < 0) != (ab.prev < 0)) ab.sec_zc++;
        if (fabs(v) > 0.01) ab.sec_loud++;
        ab.prev = x[i];
        if (++ab.blk_n == BLOCK) {
            ab.sec_sq += ab.blk_sq;
            ab.blk_sq = 0;
            ab.blk_n = 0;
            if (++ab.blocks == BLOCKS_SEC) {
                ab.blocks = 0;
                abnormal_second(t);
            }
        }
    }
}

/* ------------------------------------------------------------------------ */
/* Baby crying                                                              */

/** @brief State of the baby crying detection. */
static struct {
    int16_t frame[FRAME];           /**< frame being filled */
    int fill, pos, frames;          /**< samples in frame, next position in the window, frames in the window */
    unsigned char cry[WIN];         /**< window: cry frame or not */
    float f0[WIN];                  /**< window: pitch of the cry frames (Hz) */
    long long last_event, last_check;   /**< time of the last start and of the last decision (ms) */
    long long last_true;            /**< time the condition was last met (ms) */
    int active;                     /**< between start and stop */
} bc;

/**
 * @brief Is this frame voiced, loud and high pitched?
 * @param x FRAME samples
 * @return the pitch in Hz, 0 if not
 */
static float cry_frame(const int16_t *x)
{
    float d[DEC], best = 0, r, e0, e1, c, mean = 0;
    double sq = 0;
    int i, l, best_l = 0;

    for (i = 0; i < FRAME; i++) sq += (x[i] / 32768.0) * (x[i] / 32768.0);
    if (level_db(sq, FRAME) < (noise_floor ? noise_floor + CRY_MARGIN : cfg.threshold)) return 0;
    for (i = 0; i < DEC; i++) {
        d[i] = (x[2 * i] + x[2 * i + 1]) * 0.5f;
        mean += d[i];
    }
    mean /= DEC;
    for (i = 0; i < DEC; i++) d[i] -= mean;
    for (l = LAG_MIN; l <= LAG_MAX; l++) {
        c = e0 = e1 = 0;
        for (i = 0; i + l < DEC; i++) {
            c += d[i] * d[i + l];
            e0 += d[i] * d[i];
            e1 += d[i + l] * d[i + l];
        }
        r = (e0 > 0 && e1 > 0) ? c / sqrtf(e0 * e1) : 0;
        if (r > best) {
            best = r;
            best_l = l;
        }
    }
    /* a peak at the edge of the range belongs to a sound whose period is beyond it
     * (a lower voice at 250 Hz, a whistle or an appliance hum at 727 Hz): not a cry */
    if (best < 0.5f || best_l == LAG_MIN || best_l == LAG_MAX) return 0;
    return 8000.0f / best_l;
}

/**
 * @brief Decide the baby crying start and stop on the window: cry frames, bursts and pitch spread.
 * @param t time in ms
 */
static void cry_check(long long t)
{
    int i, n = 0, bursts = 0, run = 0, gap = 0;
    double s = 0, s2 = 0, sd;

    for (i = 0; i < WIN; i++) {
        int k = (bc.pos + i) % WIN;             /* oldest first */
        if (bc.cry[k]) {
            n++;
            s += bc.f0[k];
            s2 += bc.f0[k] * bc.f0[k];
            run++;
            gap = 0;
        } else if (run && ++gap > 1) {          /* one missing frame doesn't end a burst */
            if (run >= BURST_MIN) bursts++;
            run = gap = 0;
        }
    }
    if (run >= BURST_MIN) bursts++;
    sound_last_cry_pct = n * 100 / WIN;
    sd = n > 1 ? s2 / n - (s / n) * (s / n) : 0;
    sd = sd > 0 ? sqrt(sd) : 0;                 /* rounding can make it slightly negative */
    if (cfg.debug && n)
        printf("sound: cry frames %d%%, bursts %d, pitch %.0f +- %.0f Hz, noise floor %.0f dB\n",
               sound_last_cry_pct, bursts, n ? s / n : 0, sd, noise_floor);
    if (bc.frames < WIN) return;
    if (n * 100 >= WIN * 35 && bursts >= 3 && sd >= 25) {
        bc.last_true = t;
        if (!bc.active && (!bc.last_event || t - bc.last_event >= cfg.interval * 1000LL)) {
            send_event(msg_cry, "baby crying", sound_last_db);
            bc.last_event = t;
            bc.active = 1;
        }
        if (!bc.active) {                       /* within the interval: start again */
            memset(bc.cry, 0, sizeof(bc.cry));
            bc.frames = 0;
        }
    } else if (bc.active && t - bc.last_true >= HOLD_MS) {
        send_event(msg_cry_stop, "baby crying stop", sound_last_db);
        bc.active = 0;
    }
}

/**
 * @brief Baby crying: feed samples, analyse every frame, decide once a second.
 * @param x samples
 * @param n number of samples
 * @param t time in ms
 */
static void cry_feed(const int16_t *x, int n, long long t)
{
    int k;
    float f0;

    while (n > 0) {
        k = FRAME - bc.fill < n ? FRAME - bc.fill : n;
        memcpy(bc.frame + bc.fill, x, k * sizeof(int16_t));
        bc.fill += k;
        x += k;
        n -= k;
        if (bc.fill < FRAME) break;
        bc.fill = 0;
        f0 = cry_frame(bc.frame);
        bc.cry[bc.pos] = f0 > 0;
        bc.f0[bc.pos] = f0;
        bc.pos = (bc.pos + 1) % WIN;
        if (bc.frames < WIN) bc.frames++;
        if (t - bc.last_check >= 1000) {        /* decide once a second */
            bc.last_check = t;
            cry_check(t);
        }
    }
}

/* ------------------------------------------------------------------------ */

/** @brief Stop of the events in progress (see sound.h). */
void sound_end(void)
{
    if (ab.active) send_event(msg_sound_stop, "abnormal sound stop", sound_last_db);
    if (bc.active) send_event(msg_cry_stop, "baby crying stop", sound_last_db);
    ab.active = bc.active = 0;
}

/** @brief Start (or restart) the sound detection (see sound.h). */
int sound_start(const struct sound_cfg *c)
{
    sound_end();
    cfg = *c;
    if (cfg.threshold < 20 || cfg.threshold > 94) cfg.threshold = 50;
    if (cfg.interval < 0) cfg.interval = 0;
    memset(&ab, 0, sizeof(ab));
    noise_floor = 0;
    memset(&bc, 0, sizeof(bc));
    on = cfg.abnormal || cfg.babycry;
    if (on)
        printf("sound: abnormal %s, baby crying %s, threshold %d dB, interval %d s\n",
               cfg.abnormal ? "on" : "off", cfg.babycry ? "on" : "off", cfg.threshold, cfg.interval);
    return on ? 0 : -1;
}

/** @brief Feed the samples of the microphone (see sound.h). */
void sound_feed(const int16_t *x, int n, long long t)
{
    if (!on) return;
    abnormal_feed(x, n, t);                     /* also the level for the debug/tests */
    if (cfg.babycry) cry_feed(x, n, t);
}
