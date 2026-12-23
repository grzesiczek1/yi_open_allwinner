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
 * @file track.c
 * @brief PTZ motion tracking.
 *
 * The motors (/dev/ssp, ssp_ms41909.ko) belong to dispatcher, which also
 * executes the manual PTZ commands. Here the camera is moved with "ipc_cmd -J":
 * a relative jump message sent to dispatcher on /ipc_dispatch (24 bytes):
 *   01 00 00 00 08 00 00 00 09 40 09 40 18 00 00 00 | x (int) | y (int)
 * x and y are relative, 50 = no move, 1 unit = 9.11 steps in x, 6.94 in y; x > 50
 * pans right, y > 50 tilts down. Values beyond 0..100 are accepted.
 * The position (steps, x 0..4100 for 360 deg) is read with the ioctl 0x6d01 of
 * /dev/ssp, like "ipc_cmd -g"; it is used to know when the move ended and to go
 * back to the start position.
 *
 * Calibration: 54 steps in x shift the image by 115 px, 34 steps in y by 60 px:
 * the frame is about 900 x 610 steps (near the centre: towards the edges the
 * fisheye compresses, the moves fall short and the next ones complete them).
 *
 * Logic: when motion.c confirms motion, the centroid of the changed cells is the
 * target; if it is farther than DEADZONE from the centre the camera turns by
 * GAIN of the distance. While the motors move the analyses are ignored; when the
 * position stops changing motion.c resets the reference with a short settle
 * (the whole image changed). After "return" seconds without motion the camera
 * goes back to the position it had before the first move.
 */

#include <errno.h>
#include <fcntl.h>
#include <mqueue.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <unistd.h>

#include "track.h"

/** @brief Message queue of dispatcher. */
#define IPC_QUEUE       "/ipc_dispatch"
/** @brief Motors device. */
#define SSP_DEV         "/dev/ssp"
/** @brief ioctl of /dev/ssp: read the position. */
#define SSP_GET_POS     0x6d01
/** @brief Steps x 100 of one unit of the jump message, in x. */
#define UNIT_X100       911
/** @brief Steps x 100 of one unit of the jump message, in y. */
#define UNIT_Y100       694
/** @brief Steps for the whole frame width. */
#define FRAME_X         900
/** @brief Steps for the whole frame height. */
#define FRAME_Y         610
/** @brief Thousandths of the frame from the centre: no move. */
#define DEADZONE        150
/** @brief % of the distance to the centre covered by a move. */
#define GAIN            80
/** @brief ms before checking if the motors stopped. */
#define MIN_MOVE_MS     300
/** @brief ms after which a move is considered ended. */
#define MOVE_TIMEOUT_MS 15000
/** @brief Steps: at the start position. */
#define HOME_TOL        8
/** @brief Moves tried to go back to the start position. */
#define RETURN_TRIES    3

/** @brief Configuration (copy). */
static struct track_cfg cfg;
/** @brief /dev/ssp (-1 = closed); tracking on. */
static int fd = -1, on;
/** @brief Tracking state. */
static struct {
    int moving, have_last, last_x, last_y, est_ms;  /**< move in progress, last position read, estimated duration without the position */
    int away, home_valid, home_x, home_y, tries;    /**< moved from the start position, start position, return moves tried */
    long long move_t0, last_motion;                 /**< start of the move, last motion (ms) */
} st;

/**
 * @brief Division rounded to the nearest (halves away from zero).
 * @param a dividend
 * @param b divisor (positive)
 * @return a / b rounded
 */
static int div_round(int a, int b)
{
    return a >= 0 ? (a + b / 2) / b : -((-a + b / 2) / b);
}

/** @brief Current position in steps of the motors (see track.h). */
int track_position(int *x, int *y)
{
    unsigned char pos[32];

    if (fd < 0) return -1;
    memset(pos, 0, sizeof(pos));
    if (ioctl(fd, SSP_GET_POS, pos) < 0) return -1;
    memcpy(x, pos, 4);
    memcpy(y, pos + 4, 4);
    return 0;
}

/**
 * @brief Send a relative jump to dispatcher (like "ipc_cmd -J").
 * @param ux units in x (0 = no move; 50 is added for the message)
 * @param uy units in y (0 = no move; 50 is added for the message)
 * @return 0, or -1 on errors
 */
static int send_jump(int ux, int uy)
{
    unsigned char msg[24] = { 1, 0, 0, 0, 8, 0, 0, 0, 0x09, 0x40, 0x09, 0x40, 0x18, 0, 0, 0 };
    mqd_t q = mq_open(IPC_QUEUE, O_WRONLY | O_NONBLOCK);
    int ret = 0;

    ux += 50;
    uy += 50;
    memcpy(msg + 16, &ux, 4);
    memcpy(msg + 20, &uy, 4);
    if (q == (mqd_t) -1) {
        fprintf(stderr, "track: %s: %s (is dispatcher running?)\n", IPC_QUEUE, strerror(errno));
        return -1;
    }
    if (mq_send(q, (const char *) msg, sizeof(msg), 0) != 0) {
        fprintf(stderr, "track: send: %s\n", strerror(errno));
        ret = -1;
    }
    mq_close(q);
    return ret;
}

/** @brief Relative move in steps of the motors (see track.h). */
int track_move_steps(int dx, int dy, long long t)
{
    int ux = div_round(dx * 100, UNIT_X100), uy = div_round(dy * 100, UNIT_Y100);
    int adx = abs(dx), ady = abs(dy);

    if (ux == 0 && uy == 0) return -1;
    if (send_jump(ux, uy) != 0) return -1;
    st.moving = 1;
    st.have_last = 0;
    st.move_t0 = t;
    /* without the position: about 300 steps/s, plus the start */
    st.est_ms = 500 + (adx > ady ? adx : ady) * 1000 / 300;
    return 0;
}

/** @brief Motion confirmed: turn the camera towards it (see track.h). */
int track_motion(int cx, int cy, long long t)
{
    int dx = cx - 500, dy = cy - 500, sx = 0, sy = 0, x, y;

    if (!on) return 0;
    st.last_motion = t;
    if (st.moving) return 0;
    if (abs(dx) >= DEADZONE) sx = dx * FRAME_X / 1000 * GAIN / 100;
    if (abs(dy) >= DEADZONE) sy = dy * FRAME_Y / 1000 * GAIN / 100;
    if (cfg.invert_x) sx = -sx;
    if (cfg.invert_y) sy = -sy;
    if (sx == 0 && sy == 0) return 0;

    if (!st.away) {             /* first move: remember where to come back */
        st.away = 1;
        st.tries = 0;
        st.home_valid = (track_position(&x, &y) == 0);
        if (st.home_valid) {
            st.home_x = x;
            st.home_y = y;
        }
    }
    printf("track: motion at %d,%d, move %d,%d steps\n", cx, cy, sx, sy);
    return track_move_steps(sx, sy, t) == 0;
}

/** @brief Call at every analysis (see track.h). */
int track_poll(long long t)
{
    int x, y;

    if (!on) return TRACK_IDLE;
    if (st.moving) {
        if (t - st.move_t0 < MIN_MOVE_MS) return TRACK_MOVING;
        if (track_position(&x, &y) == 0) {
            if (!st.have_last || x != st.last_x || y != st.last_y) {
                st.have_last = 1;
                st.last_x = x;
                st.last_y = y;
                if (t - st.move_t0 < MOVE_TIMEOUT_MS) return TRACK_MOVING;
            }
        } else if (t - st.move_t0 < st.est_ms) {
            return TRACK_MOVING;
        }
        st.moving = 0;
        if (cfg.debug) printf("track: stopped after %lld ms at %d,%d\n", t - st.move_t0, st.last_x, st.last_y);
        return TRACK_STOPPED;
    }

    /* back to the start position after "return" seconds without motion */
    if (st.away && cfg.ret > 0 && t - st.last_motion >= cfg.ret * 1000LL) {
        if (!st.home_valid || track_position(&x, &y) != 0 || st.tries >= RETURN_TRIES ||
            (abs(st.home_x - x) <= HOME_TOL && abs(st.home_y - y) <= HOME_TOL)) {
            st.away = 0;
            return TRACK_IDLE;
        }
        st.tries++;
        printf("track: back to %d,%d from %d,%d\n", st.home_x, st.home_y, x, y);
        if (track_move_steps(st.home_x - x, st.home_y - y, t) == 0) return TRACK_MOVING;
        st.away = 0;
    }
    return TRACK_IDLE;
}

/** @brief Start the tracking (see track.h). */
int track_start(const struct track_cfg *c)
{
    int x, y;

    cfg = *c;
    memset(&st, 0, sizeof(st));
    on = 0;
    if (!cfg.enable) return -1;
    fd = open(SSP_DEV, O_RDONLY);
    if (fd < 0 || track_position(&x, &y) != 0) {
        fprintf(stderr, "track: %s: %s: no motors, tracking off\n", SSP_DEV, strerror(errno));
        if (fd >= 0) close(fd);
        fd = -1;
        return -1;
    }
    on = 1;
    printf("track: on, position %d,%d, return %d s%s%s\n", x, y, cfg.ret,
           cfg.invert_x ? ", x inverted" : "", cfg.invert_y ? ", y inverted" : "");
    return 0;
}

/** @brief Stop the tracking (see track.h). */
void track_stop(void)
{
    on = 0;
    if (fd >= 0) close(fd);
    fd = -1;
}
