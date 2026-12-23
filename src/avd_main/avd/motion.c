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
 * @file motion.c
 * @brief Motion detection.
 *
 * Method "encoder": the video engine of the V831, while encoding the
 * sub stream, writes for every 16x16 macroblock its MAD, the mean absolute
 * error of the prediction (motion compensated in P frames). A still scene is
 * predicted almost perfectly from the previous frame; something that moves,
 * appears or changes shape is not. The map (40x23 macroblocks for 640x360) is
 * requested once with AW_MPI_VENC_SetQPMAPMBInfoOutput (needs the fix of
 * patches/mpp-venc-mbinfo.patch: the MPP component passed the address of a
 * local variable to libcedarc) and read after every frame from the thread of
 * the sub stream. IDR frames (and the 2 frames after them, the encoder works
 * one frame ahead) are skipped: their MAD is the intra prediction error, high
 * everywhere. A macroblock is above threshold when its MAD exceeds its own
 * average by max(threshold of the sensitivity, 3 x its average deviation), so
 * the noisy ones (IR at night) get a higher threshold; only the macroblocks
 * above threshold with a neighbour above threshold count (noise is isolated,
 * motion is not).
 *
 * Method "software" (default): frames of a virtual channel of the sub VIPP (640x360
 * NV21). Every frame is taken and released at once (a frame kept in a virtual
 * channel would stall the VIPP and the encoder); ANALYSIS_FPS of them are
 * analysed: mean luma of the cells of a GRID_W x GRID_H grid, compared with a
 * background that follows the scene slowly, minus the global brightness change
 * (AE). A cell has changed when it differs more than the threshold.
 *
 * CPU (avd 14.6% without motion detection): software +0.6%, encoder +1.5%.
 * The MAD is free, but once the MB info is enabled libcedarc copies the
 * 920 macroblocks from the VE and computes SSE and PSNR (floating point, log10)
 * at every frame (20/s), while the software method reads 1/4 of the pixels of
 * 5 frames/s. Hence software is the default.
 *
 * Both methods: there is motion when enough cells changed in 2 analyses in a
 * row; the stop comes after hold seconds without motion. The reference (noise
 * level / background) is reset after a day/night switch and after a sudden
 * change of most of the cells (light switched on/off), and the analyses are
 * ignored for SETTLE_MS (8 s: the AE settles and the noise model learns).
 *
 * Box: the rectangle around the changed cells (or macroblocks) with a changed
 * neighbour goes to snapshot.c at every analysis with motion, for the JPEG of
 * the events.
 *
 * Tracking (track.c, PTZ cameras): when motion is confirmed the centroid of the
 * changed cells (or macroblocks) is passed to track_motion(), which may turn the
 * camera; while it turns the analyses are ignored, then the reference is reset
 * with a settle of TRACK_SETTLE_MS instead of SETTLE_MS.
 */

#include <errno.h>
#include <fcntl.h>
#include <mqueue.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/prctl.h>
#include <time.h>

#include <mm_common.h>
#include <mpi_vi.h>
#include <mpi_venc.h>

#include "daynight.h"
#include "motion.h"
#include "snapshot.h"

/** @brief Analyses per second. */
#define ANALYSIS_FPS    5
#define SETTLE_MS       8000        /**< ignore after a reset of the reference: AE settling, learning of the noise */
#define TRACK_SETTLE_MS 1000        /**< the same after a move of the camera (tracking): only the scene changed */
#define AE_WAIT_MS      4000        /**< after a move: at most this to wait for a stable brightness (new scene, AE) */
#define LIGHT_CHANGE    50          /**< % of changed cells that means a light change, not motion */
/** @brief Message queue of dispatcher, where the events are sent. */
#define IPC_QUEUE       "/ipc_dispatch"

/* software method */
/** @brief Columns of the grid of cells (software method). */
#define GRID_W          40
/** @brief Rows of the grid of cells (software method). */
#define GRID_H          24
/** @brief Number of cells (software method). */
#define CELLS           (GRID_W * GRID_H)
#define BG_SHIFT        4           /**< background: 1/16 of the new frame each analysis */
#define FIX             16          /**< fixed point of the background and of the noise level */

/* encoder method */
#define MAX_MB          4096        /**< macroblocks of the sub stream (640x368: 920) */
#define AVG_SHIFT       5           /**< MAD average and deviation: 1/32 of the new value (~6 s) */
#define DEV_MULT        3           /**< threshold: at least 3 times the average deviation */
#define KEY_SKIP        2           /**< frames not analysed after an IDR */

/** @brief Message to dispatcher: motion start (0x7c). */
static const unsigned char msg_start[16] = { 1, 0, 0, 0, 2, 0, 0, 0, 0x7c, 0, 0x7c, 0, 0, 0, 0, 0 };
/** @brief Message to dispatcher: motion stop (0x7d). */
static const unsigned char msg_stop[16]  = { 1, 0, 0, 0, 2, 0, 0, 0, 0x7d, 0, 0x7d, 0, 0, 0, 0, 0 };

/** @brief By sensitivity: luma difference of a changed cell (software). */
static const int cell_threshold[] = { 24, 16, 10 };
/** @brief By sensitivity: MAD above the noise level of a changed macroblock (encoder). */
static const int mad_threshold[] = { 12, 8, 5 };
/** @brief By sensitivity: minimum changed cells, in tenths of %. */
static const int min_cells_pct10[] = { 20, 10, 5 };

/** @brief Configuration in use (copy of the one given to motion_start()). */
static struct motion_cfg cfg;
/** @brief Thread of the software method. */
static pthread_t th;
/** @brief The detection runs while set. */
static volatile int running;
/** @brief Names of the methods, indexed by MOTION_ENCODER, MOTION_SOFTWARE. */
static const char *const method_names[] = { "encoder", "software" };

/* ------------------------------------------------------------------------ */
/* Events (both methods)                                                    */

/**
 * @brief State of the event logic (both methods).
 *
 * hits: analyses in a row with enough changed cells; moving: motion in
 * progress (start sent); night: day/night state of the reference; settle_ms:
 * settle of the next reset of the reference; last_mean: mean luma of the
 * previous analysis while waiting for the AE after a move (-1 unknown);
 * settle_until: analyses ignored until this time; last_motion: time of the
 * last motion; last_log: time of the last debug message; ae_until: after a
 * move, wait for a stable brightness until this time (ms, monotonic).
 */
static struct {
    int hits, moving, night, settle_ms, last_mean;
    long long settle_until, last_motion, last_log, ae_until;
} st;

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

/**
 * @brief Send an event to dispatcher (message queue #IPC_QUEUE, non blocking).
 * @param msg  the 16 bytes message
 * @param name name of the event, for the messages
 */
static void send_event(const unsigned char *msg, const char *name)
{
    mqd_t q = mq_open(IPC_QUEUE, O_WRONLY | O_NONBLOCK);

    printf("motion: %s\n", name);
    if (q == (mqd_t) -1) {
        fprintf(stderr, "motion: %s: %s (is dispatcher running?)\n", IPC_QUEUE, strerror(errno));
        return;
    }
    if (mq_send(q, (const char *) msg, 16, 0) != 0)
        fprintf(stderr, "motion: send %s: %s\n", name, strerror(errno));
    mq_close(q);
}

/**
 * @brief Whether the reference must be reset (day/night switch), before an analysis.
 * @return 1 if it must be reset, 0 otherwise
 */
static int need_reset(void)
{
    if (daynight_is_night() != st.night) {     /* other tuning, IR light */
        st.night = daynight_is_night();
        return 1;
    }
    return 0;
}

/**
 * @brief After a reset of the reference: ignore the next analyses for a while.
 *
 * The settle is st.settle_ms (TRACK_SETTLE_MS after a move), then back to
 * #SETTLE_MS for the next reset.
 *
 * @param t current time (ms, monotonic)
 */
static void reference_reset(long long t)
{
    st.hits = 0;
    st.settle_until = t + st.settle_ms;
    st.settle_ms = SETTLE_MS;
}

/**
 * @brief Rectangle of grid cells (included) -> box in thousandths of the frame.
 * @param b  receives the box
 * @param x0 first column
 * @param y0 first row
 * @param x1 last column
 * @param y1 last row
 * @param gw columns of the grid
 * @param gh rows of the grid
 */
static void grid_box(struct snap_box *b, int x0, int y0, int x1, int y1, int gw, int gh)
{
    b->x0 = x0 * 1000 / gw;
    b->y0 = y0 * 1000 / gh;
    b->x1 = (x1 + 1) * 1000 / gw;
    b->y1 = (y1 + 1) * 1000 / gh;
}

/**
 * @brief One analysis: motion start/stop events and tracking.
 *
 * Motion when enough cells changed in 2 analyses in a row; stop after hold
 * seconds without motion. Analyses are ignored while the camera turns and
 * during the settle.
 *
 * @param changed changed cells (or macroblocks)
 * @param total   total cells (or macroblocks)
 * @param cx      x of the centroid of the changed cells, thousandths of the frame
 * @param cy      y of the centroid of the changed cells, thousandths of the frame
 * @param mean    mean luma (-1: unknown)
 * @param box     rectangle of the changed cells (NULL: none), to snapshot.c when there is motion
 * @param t       current time (ms, monotonic)
 * @param extra   text added to the debug message
 * @return 1 if the reference must be reset (light change, camera moved by the
 *         tracking, AE still adapting after a move), else 0
 */
static int analysis(int changed, int total, int cx, int cy, int mean, const struct snap_box *box, long long t,
                    const char *extra)
{
    int min_cells = (total * min_cells_pct10[cfg.sensitivity] + 999) / 1000;

    switch (track_poll(t)) {
    case TRACK_MOVING:                          /* the whole image moves: meaningless */
        st.hits = 0;
        return 0;
    case TRACK_STOPPED:                         /* new scene: new reference, short settle */
        st.settle_ms = TRACK_SETTLE_MS;
        st.ae_until = t + AE_WAIT_MS;
        st.last_mean = -1;
        return 1;
    }
    /* After a move the AE adapts to the new scene: the reference taken now would be
     * wrong in a moment. Take it again until the mean luma stays still. */
    if (mean >= 0 && t < st.ae_until) {
        if (st.last_mean < 0 || abs(mean - st.last_mean) > 1) {
            if (cfg.debug) printf("motion: after the move, mean luma %d\n", mean);
            st.last_mean = mean;
            st.settle_ms = TRACK_SETTLE_MS;
            return 1;
        }
        st.ae_until = 0;
    }

    /* debug: every analysis above the threshold, else one every 5 s */
    if (cfg.debug && (changed >= min_cells || t - st.last_log >= 5000)) {
        printf("motion: changed %d/%d (min %d) at %d,%d%s, %s\n", changed, total, min_cells, cx, cy,
               extra, st.moving ? "moving" : "still");
        st.last_log = t;
    }
    if (t < st.settle_until) return 0;
    if (changed * 100 >= total * LIGHT_CHANGE) return 1;   /* light switched on/off: not motion */
    if (box && changed >= min_cells) snapshot_boxes(BOX_MOTION, box, 1);

    st.hits = (changed >= min_cells) ? st.hits + 1 : 0;
    if (st.hits >= 2) {
        st.last_motion = t;
        if (!st.moving) {
            st.moving = 1;
            send_event(msg_start, "start");
        }
        if (track_motion(cx, cy, t)) st.hits = 0;
    }
    if (st.moving && t - st.last_motion >= cfg.hold * 1000LL) {
        st.moving = 0;
        send_event(msg_stop, "stop");
    }
    return 0;
}

/* ------------------------------------------------------------------------ */
/* Encoder method                                                           */

/** @brief MB info of every macroblock, written by the encoder. */
static VencMBInfoPara mb_para[MAX_MB];
/** @brief MB info output passed to the encoder (num_mb is 0 until filled). */
static VencMBInfo mb_info = { 0, mb_para };
static int mad_avg[MAX_MB];         /**< average MAD of every macroblock, fixed point FIX */
static int mad_dev[MAX_MB];         /**< average deviation from it, fixed point FIX */
static unsigned char hot[MAX_MB];   /**< macroblock above its threshold in this analysis */
/** @brief Frames counted, noise model initialized, frames still to skip after an IDR. */
static int enc_frames, enc_have_noise, enc_skip;

/** @brief Encoder method: analyse the MB info after a frame (see motion.h). */
void motion_encoder_frame(int key)
{
    int step = cfg.fps / ANALYSIS_FPS, i, n, changed = 0, d, sum = 0, max = 0, isolated = 0;
    int mbw = (cfg.width + 15) / 16, mbh, x, y, thr, sx = 0, sy = 0, cx = 500, cy = 500;
    int bx0 = mbw, by0 = 1 << 20, bx1 = -1, by1 = -1;
    struct snap_box box;
    long long t;
    char extra[64];

    if (!running || cfg.method != MOTION_ENCODER) return;
    if (step < 1) step = 1;
    /* The MAD of an IDR is intra, high everywhere: useless. The encoder works one
     * frame ahead, so the map read after the frames that follow an IDR can still be
     * the one of the IDR: skip them too. */
    if (key) {
        enc_skip = KEY_SKIP;
        return;
    }
    if (enc_skip > 0) {
        enc_skip--;
        return;
    }
    if ((++enc_frames % step) != 0) return;
    n = mb_info.num_mb;
    if (n <= 0 || n > MAX_MB) return;                    /* not filled yet */

    t = now_ms();
    if (need_reset()) enc_have_noise = 0;
    if (!enc_have_noise) {
        for (i = 0; i < n; i++) {
            mad_avg[i] = mb_para[i].mb_mad * FIX;
            mad_dev[i] = 2 * FIX;
        }
        enc_have_noise = 1;
        reference_reset(t);
        return;
    }
    /*
     * A macroblock is above its threshold when its MAD exceeds its average by
     * max(threshold of the sensitivity, DEV_MULT x its average deviation): the
     * noisy ones (IR at night, high gain) get a higher threshold by themselves.
     * Average and deviation follow the MAD slowly, also where it changed, so a
     * permanent change is absorbed in some seconds.
     */
    for (i = 0; i < n; i++) {
        int mad = mb_para[i].mb_mad, avg = mad_avg[i] / FIX;
        sum += mad;
        if (mad > max) max = mad;
        thr = DEV_MULT * mad_dev[i] / FIX;
        if (thr < mad_threshold[cfg.sensitivity]) thr = mad_threshold[cfg.sensitivity];
        hot[i] = (mad - avg > thr);
        d = mad * FIX - mad_avg[i];
        mad_avg[i] += d >> AVG_SHIFT;
        mad_dev[i] += ((d < 0 ? -d : d) - mad_dev[i]) >> AVG_SHIFT;
    }
    /* Noise gives isolated macroblocks, motion gives groups: count only the
     * macroblocks above threshold with at least one neighbour above threshold */
    for (i = 0; i < n; i++) {
        if (!hot[i]) continue;
        x = i % mbw;
        y = i / mbw;
        if ((x > 0 && hot[i - 1]) || (x < mbw - 1 && i + 1 < n && hot[i + 1]) ||
            (y > 0 && hot[i - mbw]) || (i + mbw < n && hot[i + mbw])) {
            changed++;
            sx += x;
            sy += y;
            if (x < bx0) bx0 = x;
            if (x > bx1) bx1 = x;
            if (y < by0) by0 = y;
            if (y > by1) by1 = y;
        } else
            isolated++;
    }
    mbh = (n + mbw - 1) / mbw;
    if (changed) {                              /* centroid, thousandths of the frame */
        cx = (2 * sx + changed) * 1000 / (2 * changed * mbw);
        cy = (2 * sy + changed) * 1000 / (2 * changed * mbh);
        grid_box(&box, bx0, by0, bx1, by1, mbw, mbh);
    }
    snprintf(extra, sizeof(extra), ", isolated %d, MAD mean %d max %d", isolated, sum / n, max);
    if (analysis(changed, n, cx, cy, -1, changed ? &box : NULL, t, extra)) enc_have_noise = 0;
}

/**
 * @brief Start the encoder method: enable the MB info output of the sub encoder.
 * @return 0, or -1 on errors (too many macroblocks, MB info not enabled)
 */
static int encoder_start(void)
{
    int need = ((cfg.width + 15) / 16) * ((cfg.height + 15) / 16);

    if (need > MAX_MB) {
        fprintf(stderr, "motion: %dx%d has too many macroblocks\n", cfg.width, cfg.height);
        return -1;
    }
    memset(mb_para, 0, sizeof(mb_para));
    mb_info.num_mb = 0;
    if (AW_MPI_VENC_SetQPMAPMBInfoOutput(cfg.venc, &mb_info) != SUCCESS) {
        fprintf(stderr, "motion: can't enable the MB info of encoder %d\n", cfg.venc);
        return -1;
    }
    running = 1;
    return 0;
}

/* ------------------------------------------------------------------------ */
/* Software method                                                          */

/**
 * @brief Mean luma of every cell (Y plane of NV21, stride = width).
 *
 * Every second pixel and line is read.
 *
 * @param y      Y plane
 * @param w      width of the frame
 * @param h      height of the frame
 * @param stride bytes per line
 * @param cell   receives the #CELLS means
 */
static void cells_luma(const unsigned char *y, int w, int h, int stride, int *cell)
{
    int cw = w / GRID_W, ch = h / GRID_H, gx, gy, x, yy;

    for (gy = 0; gy < GRID_H; gy++) {
        for (gx = 0; gx < GRID_W; gx++) {
            const unsigned char *p = y + gy * ch * stride + gx * cw;
            unsigned sum = 0;
            /* every second pixel and line: enough for the mean, 4x less work */
            for (yy = 0; yy < ch; yy += 2, p += 2 * stride)
                for (x = 0; x < cw; x += 2) sum += p[x];
            cell[gy * GRID_W + gx] = sum / (((ch + 1) / 2) * ((cw + 1) / 2));
        }
    }
}

/**
 * @brief Thread of the software method.
 *
 * Takes and releases every frame of the virtual channel; #ANALYSIS_FPS of
 * them per second are compared with the background (minus the global
 * brightness change) and passed to analysis().
 *
 * @param arg unused
 * @return NULL
 */
static void *software_thread(void *arg)
{
    static int bg[CELLS], cur[CELLS];
    static unsigned char chg[CELLS];
    VIDEO_FRAME_INFO_S f;
    int frames = 0, step, i, changed, mean_cur, mean_bg, off, d, have_bg = 0, sx, sy, cx, cy, x, y;
    int bx0, by0, bx1, by1;
    struct snap_box box;
    long long t;
    char extra[32];

    (void) arg;
    prctl(PR_SET_NAME, "avd_motion");
    step = cfg.fps / ANALYSIS_FPS;
    if (step < 1) step = 1;

    while (running) {
        if (AW_MPI_VI_GetFrame(cfg.vipp, cfg.chn, &f, 500) != SUCCESS) continue;
        if ((++frames % step) == 0)
            cells_luma(f.VFrame.mpVirAddr[0], f.VFrame.mWidth, f.VFrame.mHeight, f.VFrame.mWidth, cur);
        AW_MPI_VI_ReleaseFrame(cfg.vipp, cfg.chn, &f);
        if ((frames % step) != 0) continue;

        t = now_ms();
        if (need_reset()) have_bg = 0;
        if (!have_bg) {
            for (i = 0; i < CELLS; i++) bg[i] = cur[i] * FIX;
            have_bg = 1;
            reference_reset(t);
            continue;
        }

        mean_cur = mean_bg = 0;
        for (i = 0; i < CELLS; i++) {
            mean_cur += cur[i];
            mean_bg += bg[i] / FIX;
        }
        off = (mean_cur - mean_bg) / CELLS;         /* global brightness change */
        changed = sx = sy = 0;
        cx = cy = 500;
        for (i = 0; i < CELLS; i++) {
            d = cur[i] - bg[i] / FIX - off;
            if (d < 0) d = -d;
            chg[i] = d > cell_threshold[cfg.sensitivity];
            if (chg[i]) {
                changed++;
                sx += i % GRID_W;
                sy += i / GRID_W;
            }
            bg[i] += (cur[i] * FIX - bg[i]) >> BG_SHIFT;
        }
        /* box: the changed cells with a changed neighbour (an isolated one is noise) */
        bx0 = GRID_W;
        by0 = GRID_H;
        bx1 = by1 = -1;
        for (i = 0; i < CELLS; i++) {
            if (!chg[i]) continue;
            x = i % GRID_W;
            y = i / GRID_W;
            if (!((x > 0 && chg[i - 1]) || (x < GRID_W - 1 && chg[i + 1]) ||
                  (y > 0 && chg[i - GRID_W]) || (y < GRID_H - 1 && chg[i + GRID_W])))
                continue;
            if (x < bx0) bx0 = x;
            if (x > bx1) bx1 = x;
            if (y < by0) by0 = y;
            if (y > by1) by1 = y;
        }
        if (bx1 >= 0) grid_box(&box, bx0, by0, bx1, by1, GRID_W, GRID_H);
        if (changed) {                          /* centroid, thousandths of the frame */
            cx = (2 * sx + changed) * 1000 / (2 * changed * GRID_W);
            cy = (2 * sy + changed) * 1000 / (2 * changed * GRID_H);
        }
        snprintf(extra, sizeof(extra), ", offset %d", off);
        if (analysis(changed, CELLS, cx, cy, mean_cur / CELLS, bx1 >= 0 ? &box : NULL, t, extra)) have_bg = 0;
    }
    return NULL;
}

/**
 * @brief Start the software method: open the virtual channel of the VIPP and
 *        start its thread.
 * @return 0, or -1 on errors
 */
static int software_start(void)
{
    if (AW_MPI_VI_CreateVirChn(cfg.vipp, cfg.chn, NULL) != SUCCESS ||
        AW_MPI_VI_EnableVirChn(cfg.vipp, cfg.chn) != SUCCESS) {
        fprintf(stderr, "motion: can't open vipp %d chn %d\n", cfg.vipp, cfg.chn);
        return -1;
    }
    running = 1;
    if (pthread_create(&th, NULL, software_thread, NULL) != 0) {
        running = 0;
        return -1;
    }
    return 0;
}

/* ------------------------------------------------------------------------ */

/** @brief Start the motion detection (see motion.h). */
int motion_start(const struct motion_cfg *c)
{
    int ret;

    cfg = *c;
    if (!cfg.enable) return 0;
    if (cfg.sensitivity < MOTION_LOW || cfg.sensitivity > MOTION_HIGH) cfg.sensitivity = MOTION_MEDIUM;
    if (cfg.method != MOTION_ENCODER) cfg.method = MOTION_SOFTWARE;
    if (cfg.hold < 1) cfg.hold = 1;
    memset(&st, 0, sizeof(st));
    st.night = daynight_is_night();
    st.settle_ms = SETTLE_MS;
    cfg.track.debug = cfg.debug;
    track_start(&cfg.track);

    ret = (cfg.method == MOTION_ENCODER) ? encoder_start() : software_start();
    if (ret == 0)
        printf("motion: on, method %s, sensitivity %d, hold %d s\n", method_names[cfg.method],
               cfg.sensitivity, cfg.hold);
    return ret;
}

/** @brief Stop the motion detection (see motion.h). */
void motion_stop(void)
{
    if (!running) return;
    running = 0;
    if (cfg.method == MOTION_SOFTWARE) {
        pthread_join(th, NULL);
        AW_MPI_VI_DisableVirChn(cfg.vipp, cfg.chn);
        AW_MPI_VI_DestoryVirChn(cfg.vipp, cfg.chn);
    }
    track_stop();
    /* encoder: the MB info buffer is static, the encoder may still write it until it stops */
    if (st.moving) send_event(msg_stop, "stop");
}
