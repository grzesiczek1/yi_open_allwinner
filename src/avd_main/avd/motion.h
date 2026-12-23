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
 * @file motion.h
 * @brief Motion detection on the sub stream.
 *
 * Two methods (detect.motion.method in system.json):
 *   software  (default) luma of a 40x24 grid of the sub VIPP frames compared with a
 *             background: +0.6% CPU
 *   encoder   the video engine computes, while encoding the sub stream, the MAD
 *             (prediction error) of every 16x16 macroblock; libcedarc copies the map
 *             (and computes PSNRs) at every frame: +1.5% CPU
 */

#ifndef MOTION_H
#define MOTION_H

#include "track.h"

/** @brief Sensitivity (motion_cfg::sensitivity). */
enum { MOTION_LOW = 0, MOTION_MEDIUM, MOTION_HIGH };
/** @brief Method (motion_cfg::method). */
enum { MOTION_ENCODER = 0, MOTION_SOFTWARE };

/** @brief Motion detection configuration. */
struct motion_cfg {
    int enable;         /**< motion detection on */
    int method;         /**< MOTION_ENCODER, MOTION_SOFTWARE */
    int sensitivity;    /**< MOTION_LOW, MOTION_MEDIUM, MOTION_HIGH */
    int hold;           /**< seconds without motion before the stop event */
    int vipp;           /**< software: VIPP of the sub stream */
    int chn;            /**< software: virtual channel of the VIPP used here */
    int venc;           /**< encoder: encoder channel of the sub stream */
    int width, height;  /**< size of the sub stream */
    int fps;            /**< frame rate of the sub stream */
    int debug;          /**< debug messages (also passed to the tracking) */
    struct track_cfg track;     /**< PTZ motion tracking */
};

/**
 * @brief Start the motion detection (nothing if cfg->enable is 0).
 *
 * Call after the sub encoder is started (encoder method). An unknown
 * sensitivity becomes MOTION_MEDIUM, an unknown method MOTION_SOFTWARE, hold
 * is at least 1 s. Starts the tracking too.
 *
 * @param c   motion detection configuration
 * @return 0, or -1 on errors
 */
int  motion_start(const struct motion_cfg *c);
/**
 * @brief Stop the motion detection and the tracking; sends the stop event if
 *        motion is in progress.
 */
void motion_stop(void);
/**
 * @brief Encoder method: call after every encoded frame of the sub stream.
 * @param key 1 for an IDR frame
 */
void motion_encoder_frame(int key);

#endif
