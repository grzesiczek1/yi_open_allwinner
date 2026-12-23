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
 * @file sound.h
 * @brief Sound detection on the microphone: abnormal (loud) sound and baby crying.
 */

#ifndef SOUND_H
#define SOUND_H

#include <stdint.h>

/** @brief Sound detection configuration. */
struct sound_cfg {
    int abnormal;       /**< loud sound detection */
    int babycry;        /**< baby crying detection */
    int threshold;      /**< dB "SPL" of the scale (full scale = 94 dB): 30-90 */
    int interval;       /**< seconds between two starts of the same kind */
    int debug;          /**< debug messages */
};

/**
 * @brief Start (or restart) the sound detection.
 *
 * Sends the stop of the events in progress (sound_end()), then resets the
 * history and the noise floor. A threshold outside 20..94 becomes
 * 50, a negative interval 0.
 *
 * @param c   configuration (copied)
 * @return 0 if at least one detection is on, else -1
 */
int  sound_start(const struct sound_cfg *c);
/**
 * @brief Feed the samples of the microphone.
 * @param x PCM s16 16 kHz mono from the microphone
 * @param n number of samples
 * @param t time in ms (monotonic)
 */
void sound_feed(const int16_t *x, int n, long long t);

/**
 * @brief Send the stop of the events in progress (abnormal sound 0x6005, baby
 * crying 0x6003) and mark them ended. Call when the samples stop coming (exit).
 */
void sound_end(void);

/** @brief Last values, for tests: level of the last second (dB), cry frames in the window (%). */
extern int sound_last_db, sound_last_cry_pct;

#endif
