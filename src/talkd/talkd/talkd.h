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
 * @file talkd.h
 * @brief Shared definitions of talkd.
 */

#ifndef TALKD_H
#define TALKD_H

#include <pthread.h>
#include <stdint.h>

#include "decode.h"

/** @brief Maximum number of sources played at the same time. */
#define MAX_SOURCES 8
#define RING        32768           /**< samples per source: 2 s at 16 kHz */
#define FEED_MIN    8200            /**< free ring space needed to decode more (see dec_feed) */

/** @brief Kind of a source. */
enum src_kind { S_SOCK = 0, S_FILE };

/** @brief A sound source: a stream from the socket or a local file. */
struct source {
    int used;                   /**< slot in use */
    int id;                     /**< number of the source (reply "OK id") */
    enum src_kind kind;         /**< socket stream or file */
    char name[64];              /**< name (name= option, file name, or the kind) */
    int fd;                     /**< input: socket connection or file */
    int reply_fd;               /**< socket waiting for "DONE" (FILE from the socket), -1 */
    struct decoder dec;         /**< decoder of the input */
    int gain;                   /**< % */
    unsigned prebuf;            /**< samples before it starts (prebuf=), 0 = PREBUF of out.c */
    int linger_ms;              /**< after the end of the input, wait this for a PLAY that continues it (linger=) */
    long long eof_at;           /**< ms: end of the input, start of the linger */
    /** ring of PCM 16 kHz mono, written by the main thread, read by the mixer */
    int16_t ring[RING];
    unsigned head, tail;        /**< free running counters, protected by lock */
    int in_eof;                 /**< no more input (main thread only) */
    int eof;                    /**< no more input and all of it decoded into the ring */
    int started;                /**< prebuffer reached: the mixer takes it */
    int done;                   /**< eof and played: the main thread frees it */
    long long last_data;        /**< ms */
    unsigned long long played;  /**< samples */
};

/** @brief The sources (slots with used = 0 are free). */
extern struct source sources[MAX_SOURCES];
/** @brief Protects the sources shared between the main thread and the mixer. */
extern pthread_mutex_t lock;
/** @brief Debug messages on stdout. */
extern int debug;

/**
 * @brief Monotonic clock.
 * @return the time in ms (CLOCK_MONOTONIC)
 */
long long now_ms(void);

/** @brief Configuration of out.c: ALSA output, mixer thread, speaker amplifier, volume. */
struct out_cfg {
    const char *device; /**< ALSA playback device */
    int amp;            /**< drive the speaker amplifier (cpld_periph 16/17) */
    int dispatcher;     /**< tell dispatcher (0x1025 / 0x1026) */
    int idle_ms;        /**< streams: inactive after this without data */
    int gain;           /**< % applied to the mix, with a soft limiter */
    const char *aec_ref; /**< daudio0 playback for the AEC reference of avd, "" = none */
    int half_duplex;    /**< microphone disconnected while the speaker plays */
};
/**
 * @brief Open the ALSA output and start the mixer thread.
 *
 * Also prepares the AEC reference (if cfg->aec_ref is set) and connects the
 * microphone.
 *
 * @param cfg     configuration (copied)
 * @param wake_fd write end of a pipe: the mixer writes to it to wake the main
 *                thread (space in the rings, sources done)
 * @return 0, or -1 on errors
 */
int  out_start(const struct out_cfg *cfg, int wake_fd);
/** @brief Stop the mixer thread and close the ALSA output. */
void out_stop(void);
/**
 * @brief Hardware volume (mixer control "LINEOUT volume").
 * @param set 0-100 (higher values are 100), -1: only read
 * @return the current one (0-100), -1 on errors
 */
int  out_volume(int set);
/**
 * @brief Whether the speaker is playing.
 * @return 1 while playing, else 0
 */
int  out_playing(void);
/** @brief A source got data: wake the mixer. */
void out_kick(void);

#endif
