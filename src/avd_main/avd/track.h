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
 * @file track.h
 * @brief PTZ motion tracking: turns the camera towards the motion found by motion.c.
 */

#ifndef TRACK_H
#define TRACK_H

/** @brief Tracking configuration. */
struct track_cfg {
    int enable;         /**< tracking on */
    int ret;            /**< seconds without motion before going back to the start position, 0 = stay */
    int invert_x;       /**< image mirrored: pan the other way */
    int invert_y;       /**< image flipped: tilt the other way */
    int debug;          /**< debug messages */
};

/** @brief State returned by track_poll(): TRACK_IDLE, TRACK_MOVING (camera moving), TRACK_STOPPED (move just ended). */
enum { TRACK_IDLE = 0, TRACK_MOVING, TRACK_STOPPED };

/**
 * @brief Start the tracking: opens the motors device and reads the position.
 * @param c   configuration (copied)
 * @return 0 if tracking is on, -1 if off or not possible (no motors)
 */
int  track_start(const struct track_cfg *c);
/** @brief Stop the tracking and close the motors device. */
void track_stop(void);
/**
 * @brief Motion confirmed: turn the camera towards it.
 *
 * Nothing happens while the camera is moving or when the motion is within the
 * dead zone around the centre. The first move remembers the start position.
 *
 * @param cx x of the motion, in thousandths of the frame (0..999)
 * @param cy y of the motion, in thousandths of the frame (0..999)
 * @param t  time in ms (monotonic)
 * @return 1 if the camera moves, else 0
 */
int  track_motion(int cx, int cy, long long t);
/**
 * @brief Call at every analysis.
 *
 * Follows the move in progress and, after "return" seconds without motion,
 * moves the camera back to the start position.
 *
 * @param t time in ms (monotonic)
 * @return TRACK_MOVING (camera moving: ignore the frame), TRACK_STOPPED (move
 *         just ended: reset the reference), TRACK_IDLE
 */
int  track_poll(long long t);
/**
 * @brief Relative move in steps of the motors (tests).
 * @param dx steps in x
 * @param dy steps in y
 * @param t  time in ms (monotonic): start of the move
 * @return 0 if sent, -1 if the move is below one unit or the message can't be sent
 */
int  track_move_steps(int dx, int dy, long long t);
/**
 * @brief Current position in steps of the motors.
 * @param x receives the x position
 * @param y receives the y position
 * @return 0 if read, -1 if not (no motors device)
 */
int  track_position(int *x, int *y);

#endif
