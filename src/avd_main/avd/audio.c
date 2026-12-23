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
 * @file audio.c
 * @brief Microphone.
 *
 * AI0 16 kHz mono 16 bit, one audio codec in fshare (audio.codec, exclusive):
 *   - aac:  channel 0 bound to AENC0 -> AAC with ADTS header -> fshare (FT_AAC);
 *   - alaw, ulaw: channel 1 -> low-pass and decimation to 8 kHz -> G.711 (A-law or
 *     u-law, the static RTP payloads 8 and 0) -> fshare (FT_PCMA / FT_PCMU), one
 *     frame per AI frame (64 ms, 512 bytes), with the timestamp of fshare like the
 *     video and the AAC.
 * Channel 1 also feeds the sound detection (sound.c).
 *
 * Echo cancellation (audio.aec): WebRTC AEC of the MPP AI. The reference is the
 * speaker output captured in hardware (loopback of the codec on the daudio0 card,
 * kept prepared by talkd). Noise suppression (audio.ans): WebRTC NS of the MPP AI.
 */

#define _GNU_SOURCE
#include <math.h>
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/prctl.h>
#include <time.h>

#include <mm_common.h>
#include <mm_comm_aio.h>
#include <mm_comm_aenc.h>
#include <mpi_sys.h>
#include <mpi_ai.h>
#include <mpi_aenc.h>

#include "audio.h"
#include "fshare.h"
#include "sound.h"

/** @brief Audio input device. */
#define AIO_DEV         0
/** @brief AI channel bound to the AAC encoder. */
#define AI_CHN_AENC     0
/** @brief AI channel read as PCM (G.711, sound detection). */
#define AI_CHN_PCM      1
/** @brief AENC channel. */
#define AENC_CHN        0
/** @brief Sample rate of the microphone (Hz). */
#define RATE            16000
#define TAPS            23              /**< low-pass FIR for 16 -> 8 kHz */
#define MAX_SAMPLES     4096            /**< of an AI frame */

/** @brief Names of the codecs, indexed by AUDIO_AAC, AUDIO_ALAW, AUDIO_ULAW. */
static const char *const codec_names[] = { "AAC", "G.711 A-law", "G.711 u-law" };

/** @brief Configuration in use (copy of the one given to audio_start()). */
static struct audio_cfg cfg;
/** @brief Cleared to stop the threads. */
static volatile int running;
/** @brief Threads: AAC stream reader, PCM channel reader. */
static pthread_t aenc_th, pcm_th;
/** @brief What is started: AI device, AENC (1 created, 2 thread running), PCM thread. */
static int ai_on, aenc_on, pcm_on;

#define AAC_FRAME_US    64000   /**< an AAC frame: 1024 samples at 16 kHz */
#define AAC_RESYNC_US   200000  /**< AAC time stamp this far from the anchor: anchor again */
#define AAC_CREEP_US    50      /**< the anchor goes up at most this much per frame (clock drift) */

/**
 * @brief Monotonic clock.
 * @return milliseconds of CLOCK_MONOTONIC
 */
static long long now_ms(void)
{
    struct timespec ts;

    clock_gettime(CLOCK_MONOTONIC, &ts);
    return ts.tv_sec * 1000LL + ts.tv_nsec / 1000000;
}

/* ------------------------------------------------------------------------ */
/* G.711 (ITU-T G.711, as the reference implementation of Sun)              */

/**
 * @brief Segment of a value in a G.711 segment table.
 * @param v   magnitude
 * @param tab the 8 segment ends
 * @return index of the first segment end >= v, or 8 if v is beyond the last
 */
static int seg_search(int v, const int16_t *tab)
{
    int i;

    for (i = 0; i < 8; i++)
        if (v <= tab[i]) return i;
    return 8;
}

/**
 * @brief Encode a linear sample to G.711 A-law.
 * @param pcm 16 bit linear sample
 * @return A-law byte
 */
static uint8_t lin2alaw(int16_t pcm)
{
    static const int16_t seg_end[8] = { 0x1f, 0x3f, 0x7f, 0xff, 0x1ff, 0x3ff, 0x7ff, 0xfff };
    int v = pcm >> 3, mask, seg;
    uint8_t a;

    if (v >= 0) {
        mask = 0xd5;
    } else {
        mask = 0x55;
        v = -v - 1;
    }
    seg = seg_search(v, seg_end);
    if (seg >= 8) return 0x7f ^ mask;
    a = seg << 4;
    a |= (seg < 2 ? v >> 1 : v >> seg) & 0x0f;
    return a ^ mask;
}

/**
 * @brief Encode a linear sample to G.711 u-law.
 * @param pcm 16 bit linear sample (clipped to the u-law range)
 * @return u-law byte
 */
static uint8_t lin2ulaw(int16_t pcm)
{
    static const int16_t seg_end[8] = { 0x3f, 0x7f, 0xff, 0x1ff, 0x3ff, 0x7ff, 0xfff, 0x1fff };
    int v = pcm >> 2, mask, seg;

    if (v < 0) {
        v = -v;
        mask = 0x7f;
    } else {
        mask = 0xff;
    }
    if (v > 8159) v = 8159;
    v += 0x84 >> 2;
    seg = seg_search(v, seg_end);
    if (seg >= 8) return 0x7f ^ mask;
    return ((seg << 4) | ((v >> (seg + 1)) & 0x0f)) ^ mask;
}

/* Low-pass (windowed sinc, cut at 3.6 kHz) and every second sample: 16 -> 8 kHz */

/** @brief Coefficients of the low-pass FIR, Q15. */
static int32_t fir[TAPS];
/** @brief Input history: the last TAPS-1 samples of the previous frame, then the frame. */
static int16_t hist[TAPS - 1 + MAX_SAMPLES];

/**
 * @brief Compute the low-pass FIR (Hamming windowed sinc, cut at 3.6 kHz,
 *        normalized to unity gain) and clear the history.
 */
static void fir_init(void)
{
    double h[TAPS], sum = 0, fc = 3600.0 / RATE;
    int i, m = TAPS / 2;

    for (i = 0; i < TAPS; i++) {
        double x = i - m, w = 0.54 - 0.46 * cos(2 * M_PI * i / (TAPS - 1));
        h[i] = (x == 0 ? 2 * fc : sin(2 * M_PI * fc * x) / (M_PI * x)) * w;
        sum += h[i];
    }
    for (i = 0; i < TAPS; i++) fir[i] = (int32_t) lround(h[i] / sum * 32768);
    memset(hist, 0, sizeof(hist));
}

/**
 * @brief Low-pass, decimate and encode: n samples at 16 kHz -> n/2 G.711 bytes.
 *
 * A-law or u-law according to cfg.codec. The output is 11 samples late (half
 * the FIR); the last TAPS-1 input samples are kept for the next call.
 *
 * @param x   samples at 16 kHz
 * @param n   number of samples (at most #MAX_SAMPLES are used)
 * @param out receives the G.711 bytes
 * @return the bytes written to out
 */
static int g711_encode(const int16_t *x, int n, uint8_t *out)
{
    int i, k, o = 0;

    if (n > MAX_SAMPLES) n = MAX_SAMPLES;
    memcpy(hist + TAPS - 1, x, n * sizeof(int16_t));
    for (i = 0; i < n; i += 2) {                /* window hist[i .. i+TAPS-1]: 11 samples late */
        int32_t acc = 0;
        for (k = 0; k < TAPS; k++) acc += fir[k] * hist[i + k];
        acc >>= 15;
        if (acc > 32767) acc = 32767;
        if (acc < -32768) acc = -32768;
        out[o++] = cfg.codec == AUDIO_ALAW ? lin2alaw(acc) : lin2ulaw(acc);
    }
    memmove(hist, hist + n, (TAPS - 1) * sizeof(int16_t));     /* the last TAPS-1 samples */
    return o;
}

/* ------------------------------------------------------------------------ */
/* Microphone                                                               */

/** @brief CLOCK_MONOTONIC in us. */
static int64_t mono_us(void)
{
    struct timespec t;

    clock_gettime(CLOCK_MONOTONIC, &t);
    return (int64_t) t.tv_sec * 1000000 + t.tv_nsec / 1000;
}

/**
 * @brief AAC thread: AENC streams (ADTS) to fshare as FT_AAC.
 *
 * Time of the frames: the time stamp of the AENC counts the samples from the
 * start of the encoder (+64000 us per frame of 1024 samples at 16 kHz), it is
 * not a clock time. It is anchored to CLOCK_MONOTONIC with the smallest delay
 * seen (monotonic - time stamp; the delays above it are jitter of this
 * thread, up to ~20 ms) and the capture of a frame started #AAC_FRAME_US
 * before it comes out (the first AAC frame comes out with the PCM frame
 * captured 64-66 ms before). The anchor goes up by at most #AAC_CREEP_US per
 * frame towards larger delays, so it follows the drift between the sample
 * clock and CLOCK_MONOTONIC but not the jitter. A delay more than
 * #AAC_RESYNC_US away from the anchor (encoder restarted, frames lost)
 * anchors again.
 *
 * @param arg unused
 * @return NULL
 */
static void *aenc_thread(void *arg)
{
    AUDIO_STREAM_S st;
    uint16_t sc = 0;
    int64_t base = 0, d;
    int have_base = 0;

    (void) arg;
    prctl(PR_SET_NAME, "aenc");
    while (running) {
        if (AW_MPI_AENC_GetStream(AENC_CHN, &st, 500) != SUCCESS) continue;
        d = mono_us() - (int64_t) st.mTimeStamp;
        if (!have_base || d < base || d > base + AAC_RESYNC_US) {
            base = d;
            have_base = 1;
        } else {
            base += d - base < AAC_CREEP_US ? d - base : AAC_CREEP_US;
        }
        if (st.mLen)
            fshare_write_at(FT_AAC, sc++, 0, st.pStream, st.mLen, NULL, 0,
                            (uint64_t) (base + (int64_t) st.mTimeStamp - AAC_FRAME_US));
        AW_MPI_AENC_ReleaseStream(AENC_CHN, &st);
    }
    return NULL;
}

/**
 * @brief Channel 1 thread: sound detection and G.711 to fshare.
 *
 * Every AI frame feeds sound.c (if audio.sound) and, with a G.711 codec, is
 * encoded and written to fshare as FT_PCMA / FT_PCMU.
 *
 * @param arg unused
 * @return NULL
 */
static void *pcm_thread(void *arg)
{
    static uint8_t g711[MAX_SAMPLES / 2];
    AUDIO_FRAME_S f;
    uint16_t sc = 0, type = cfg.codec == AUDIO_ALAW ? FT_PCMA : FT_PCMU;
    int n;

    (void) arg;
    prctl(PR_SET_NAME, "audio_pcm");
    while (running) {
        if (AW_MPI_AI_GetFrame(AIO_DEV, AI_CHN_PCM, &f, NULL, 500) != SUCCESS) continue;
        if (cfg.sound) sound_feed(f.mpAddr, f.mLen / 2, now_ms());     /* sound.c */
        if (cfg.codec != AUDIO_AAC) {
            n = g711_encode(f.mpAddr, f.mLen / 2, g711);
            if (n) fshare_write_at(type, sc++, 0, g711, n, NULL, 0, (uint64_t) f.tmp_pts);  /* capture, CLOCK_MONOTONIC */
        }
        AW_MPI_AI_ReleaseFrame(AIO_DEV, AI_CHN_PCM, &f, NULL);
    }
    return NULL;
}

/**
 * @brief Start the microphone.
 *
 * Enables AI0 (16 kHz, 16 bit, AEC and ANS as configured); with AAC creates
 * channel 0 bound to AENC0 and the AAC thread, otherwise prepares the FIR.
 * Channel 1 and its thread are created for G.711 or the sound detection; if
 * that fails only the sound detection is lost when the codec is AAC.
 * What was started is recorded in ai_on, aenc_on, pcm_on for mic_stop().
 *
 * @return 0, or -1 on errors
 */
static int mic_start(void)
{
    AIO_ATTR_S ai;
    AENC_CHN_ATTR_S ae;
    MPP_CHN_S aic = { MOD_ID_AI, AIO_DEV, AI_CHN_AENC };
    MPP_CHN_S aec = { MOD_ID_AENC, 0, AENC_CHN };

    memset(&ai, 0, sizeof(ai));
    ai.u32ChnCnt = 1;
    ai.enSamplerate = AUDIO_SAMPLE_RATE_16000;
    ai.enBitwidth = AUDIO_BIT_WIDTH_16;
    ai.ai_aec_en = cfg.aec;
    ai.aec_delay_ms = 0;
    ai.ai_ans_en = cfg.ans;
    ai.ai_ans_mode = cfg.ans_mode;
    if (AW_MPI_AI_SetPubAttr(AIO_DEV, &ai) != SUCCESS) return -1;
    if (AW_MPI_AI_Enable(AIO_DEV) != SUCCESS) return -1;
    ai_on = 1;

    if (cfg.codec == AUDIO_AAC) {
        if (AW_MPI_AI_CreateChn(AIO_DEV, AI_CHN_AENC) != SUCCESS) return -1;
        memset(&ae, 0, sizeof(ae));
        ae.AeAttr.Type = PT_AAC;
        ae.AeAttr.sampleRate = RATE;
        ae.AeAttr.channels = 1;
        ae.AeAttr.bitsPerSample = 16;
        ae.AeAttr.attachAACHeader = 1;  /* ADTS */
        if (AW_MPI_AENC_CreateChn(AENC_CHN, &ae) != SUCCESS) return -1;
        aenc_on = 1;
        if (AW_MPI_SYS_Bind(&aic, &aec) != SUCCESS) return -1;
        if (AW_MPI_AI_EnableChn(AIO_DEV, AI_CHN_AENC) != SUCCESS) return -1;
        if (AW_MPI_AENC_StartRecvPcm(AENC_CHN) != SUCCESS) return -1;
        if (pthread_create(&aenc_th, NULL, aenc_thread, NULL) != 0) return -1;
        aenc_on = 2;
    } else {
        fir_init();
    }

    /* channel 1: G.711 and the sound detection */
    if (cfg.codec != AUDIO_AAC || cfg.sound) {
        if (AW_MPI_AI_CreateChn(AIO_DEV, AI_CHN_PCM) != SUCCESS ||
            AW_MPI_AI_EnableChn(AIO_DEV, AI_CHN_PCM) != SUCCESS) {
            fprintf(stderr, "audio: can't create the PCM channel\n");
            if (cfg.codec != AUDIO_AAC) return -1;
        } else if (pthread_create(&pcm_th, NULL, pcm_thread, NULL) == 0) {
            pcm_on = 1;
        }
    }
    /* the codec keeps its power-on mic gain unless it is set (the MPP needs the AI started) */
    {
        int old = -1;

        AW_MPI_AI_GetDevVolume(AIO_DEV, &old);
        if (AW_MPI_AI_SetDevVolume(AIO_DEV, cfg.mic_gain) != SUCCESS)
            fprintf(stderr, "audio: can't set the mic gain %d\n", cfg.mic_gain);
        printf("audio: mic gain %d (was %d)\n", cfg.mic_gain, old);
    }
    printf("audio: microphone on, %s to fshare, AEC %s, ANS %s\n", codec_names[cfg.codec],
           cfg.aec ? "on" : "off", cfg.ans ? "on" : "off");
    return 0;
}

/**
 * @brief Stop what mic_start() started (also after a partial start).
 *
 * The threads must already have been told to stop (running = 0).
 */
static void mic_stop(void)
{
    if (pcm_on) {
        pthread_join(pcm_th, NULL);
        AW_MPI_AI_DisableChn(AIO_DEV, AI_CHN_PCM);
        AW_MPI_AI_ResetChn(AIO_DEV, AI_CHN_PCM);
        AW_MPI_AI_DestroyChn(AIO_DEV, AI_CHN_PCM);
        pcm_on = 0;
    }
    if (aenc_on == 2) pthread_join(aenc_th, NULL);
    if (ai_on) {
        if (aenc_on) {
            AW_MPI_AI_DisableChn(AIO_DEV, AI_CHN_AENC);
            AW_MPI_AENC_StopRecvPcm(AENC_CHN);
            AW_MPI_AI_ResetChn(AIO_DEV, AI_CHN_AENC);
            AW_MPI_AI_DestroyChn(AIO_DEV, AI_CHN_AENC);
        }
        AW_MPI_AI_Disable(AIO_DEV);
    }
    if (aenc_on) {
        AW_MPI_AENC_ResetChn(AENC_CHN);
        AW_MPI_AENC_DestroyChn(AENC_CHN);
    }
    ai_on = aenc_on = 0;
}

/* ------------------------------------------------------------------------ */

/** @brief Start the microphone (see audio.h). */
int audio_start(const struct audio_cfg *c)
{
    cfg = *c;
    if (cfg.ans_mode < 0 || cfg.ans_mode > 3) cfg.ans_mode = 2;
    if (cfg.codec < AUDIO_AAC || cfg.codec > AUDIO_ULAW) cfg.codec = AUDIO_AAC;
    running = 1;
    if (cfg.mic && mic_start() < 0) {
        fprintf(stderr, "audio: microphone start failed\n");
        mic_stop();
        return -1;
    }
    return 0;
}

/** @brief Stop the microphone (see audio.h). */
void audio_stop(void)
{
    running = 0;
    mic_stop();
}
