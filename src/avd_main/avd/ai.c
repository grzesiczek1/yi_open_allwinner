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
 * @file ai.c
 * @brief Detection of people, animals and vehicles on the NPU.
 *
 * The network is "pav_320x192" (YOLOX width 0.25, 3 classes, 320x192, trained
 * on COCO), compiled to int8 for the NVDLA of the V831 by the y623-mainline
 * compiler https://github.com/k0tletki/y623-mainline and run by the runtime
 * in npu/ through /dev/npu (kernel module sun8i_npu_bsp).
 */

#include <errno.h>
#include <fcntl.h>
#include <math.h>
#include <mqueue.h>
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/prctl.h>
#include <sys/resource.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <time.h>
#include <unistd.h>

#include <mm_common.h>
#include <mpi_vi.h>

#ifdef __ARM_NEON
#include <arm_neon.h>
#endif
#include "ai.h"
#include "snapshot.h"
#include "npu/netcore.h"
#include "npu/nrt.h"

#define IPC_QUEUE   "/ipc_dispatch"     /**< message queue of dispatcher */
#define NCLS        3                   /**< classes of the network: person, animal, vehicle */
#define NHEAD       3                   /**< outputs (strides 8, 16, 32) */
#define SCORE_MIN   0.5f                /**< score of an object */
#define HITS        2                   /**< analyses in a row with an object before the event */
#define POLL_US     50                  /**< sleep between the polls of the NPU status */
#define AI_NICE     10                  /**< priority of the thread */
#define MAX_FAIL    10                  /**< NPU failures in a row before giving up */
#define PAD         114                 /**< letterbox gray, as in the training */
#define MAX_CAND    128                 /**< objects per class before the NMS */
#define MAX_OBJ     32                  /**< objects per class after the NMS */
#define TRACK_CLS   2                   /**< class whose still objects don't count: vehicles (parked cars) */
#define MAX_TRACK   48                  /**< tracked vehicles */
#define NEAR        1.0f                /**< centre within this x width and height of the last box of a vehicle: the same one */
#define MOVED       0.4f                /**< centre moved more than this x width (or height) from a place: it moved */
#define MAX_RATIO   2.5f                /**< sizes within this factor: can be the same vehicle */
#define STATIC_MS   30000               /**< in the same place this long: still (parked), it doesn't count */
#define LOST_MS     30000               /**< a moving vehicle not seen this long is forgotten (parked cars are
                                             detected on and off: forgotten sooner, they would come back as new) */
#define STATIC_LOST_MS 300000           /**< a still one (it may be hidden by the traffic, or missed in the dark) */
#define WARMUP_MS   2000                /**< the vehicles seen in the first analyses are still: already there */
#define NMS_IOU     0.45f               /**< NMS: boxes overlapping more than this are the same object */
#define MAX_IN_W    640                 /**< widest network input handled */
#define AI_DEBUG_INPUT "/tmp/ai_input.rgb"  /**< debug.log: one input of the network, for checks on the PC */

/** @brief Events to dispatcher: person, animal, vehicle (by class). */
static const unsigned char msg_event[NCLS][16] = {
    { 4, 0, 0, 0, 2, 0, 0, 0, 0x06, 0x70, 0x06, 0x70, 0, 0, 0, 0 },
    { 4, 0, 0, 0, 2, 0, 0, 0, 0x08, 0x70, 0x08, 0x70, 0, 0, 0, 0 },
    { 4, 0, 0, 0, 2, 0, 0, 0, 0x07, 0x70, 0x07, 0x70, 0, 0, 0, 0 },
};
/**
 * @brief End events (the id of the event + 0x100): person, animal, vehicle
 *        gone. record ends the event recording with them.
 */
static const unsigned char msg_gone[NCLS][16] = {
    { 4, 0, 0, 0, 2, 0, 0, 0, 0x06, 0x71, 0x06, 0x71, 0, 0, 0, 0 },
    { 4, 0, 0, 0, 2, 0, 0, 0, 0x08, 0x71, 0x08, 0x71, 0, 0, 0, 0 },
    { 4, 0, 0, 0, 2, 0, 0, 0, 0x07, 0x71, 0x07, 0x71, 0, 0, 0, 0 },
};
static const char *const cls_name[NCLS] = { "person", "animal", "vehicle" };

static struct ai_cfg cfg;           /**< configuration in use */
static pthread_t th, th_grab;       /**< analysis and frame threads */
static volatile int running;        /**< the threads run while set */
/** @brief Frame for the network: RGB, u8 - 128, W x H of the input (letterbox done). */
static uint8_t *rgb;
static volatile int rgb_ready;              /**< rgb holds a frame not analysed yet */
static pthread_mutex_t rgb_lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t rgb_cond = PTHREAD_COND_INITIALIZER;
static int enabled[NCLS];           /**< classes enabled */

/** @brief State of a class: analyses in a row with an object, present, last time seen (ms). */
static struct {
    int streak, present, count;
    float best;
    long long last_seen;
} cls[NCLS];

static float sig_lut[NHEAD][256];   /**< sigmoid(q x scale) of every int8 q, by head */
static float hscale[NHEAD];         /**< scale of the int8 values of every head */

/** @brief An object of an analysis: box in pixels of the input of the network, score. */
struct cand {
    float x0, y0, x1, y1, score;
};
static struct cand cand[NCLS][MAX_CAND];    /**< objects above #SCORE_MIN of the last analysis, by class */
static int ncand[NCLS];

/** @brief A tracked vehicle: last box, where it appeared, place and time where it stopped, last seen. */
static struct track {
    struct cand b, origin, anchor;
    long long anchor_t, last_seen;
    int moved, still, used;
} trk[MAX_TRACK];
static long long trk_t0;            /**< time of the first analysis (warm-up), 0 = none yet */
static int8_t *hbuf[NHEAD];         /**< cached copy of the heads (the arena is uncached) */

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
 * @param k class
 * @param on 1: the class appears (#msg_event), 0: it is gone (#msg_gone)
 */
static void send_event(int k, int on)
{
    mqd_t q = mq_open(IPC_QUEUE, O_WRONLY | O_NONBLOCK);

    if (q == (mqd_t) -1) {
        fprintf(stderr, "ai: %s: %s (is dispatcher running?)\n", IPC_QUEUE, strerror(errno));
        return;
    }
    if (mq_send(q, (const char *) (on ? msg_event[k] : msg_gone[k]), 16, 0) != 0)
        fprintf(stderr, "ai: send %s%s: %s\n", cls_name[k], on ? "" : " gone", strerror(errno));
    mq_close(q);
}

/**
 * @brief Load the NPU kernel module (#AI_MODULE) if /dev/npu is missing.
 * @return 0 if /dev/npu is there, -1 otherwise
 */
static int load_module(void)
{
    struct stat sb;
    void *buf;
    FILE *f;
    long n;
    int i;

    if (stat("/dev/npu", &sb) == 0) return 0;
    if (!(f = fopen(AI_MODULE, "rb"))) {
        fprintf(stderr, "ai: no /dev/npu and no %s\n", AI_MODULE);
        return -1;
    }
    fseek(f, 0, SEEK_END);
    n = ftell(f);
    rewind(f);
    buf = malloc(n > 0 ? n : 1);
    if (!buf || fread(buf, 1, n, f) != (size_t) n) {
        fclose(f);
        free(buf);
        return -1;
    }
    fclose(f);
    if (syscall(SYS_init_module, buf, (unsigned long) n, "") != 0 && errno != EEXIST) {
        fprintf(stderr, "ai: insmod %s: %s\n", AI_MODULE, strerror(errno));
        free(buf);
        return -1;
    }
    free(buf);
    for (i = 0; i < 20 && stat("/dev/npu", &sb) != 0; i++) usleep(50000);  /* mdev */
    if (stat("/dev/npu", &sb) != 0) {
        fprintf(stderr, "ai: module loaded but no /dev/npu\n");
        return -1;
    }
    printf("ai: NPU module loaded\n");
    return 0;
}

/**
 * @brief Frame -> #rgb.
 *
 * NV21 sub stream frame -> letterbox (top-left, gray #PAD around) of the size
 * of the input -> RGB, u8 - 128. Above a 2x reduction a pixel is the mean of a
 * 2x2 block (like a bilinear resize), else the nearest one. Full range BT.601
 * (the ISP output).
 *
 * @param fr frame
 */
#ifdef __ARM_NEON
/**
 * @brief convert() for a frame already of the network size (own VIPP): 8 pixels at a time.
 *
 * The same integer math as the C loop, bit exact: (359 v) >> 8 = v + ((103 v) >> 8),
 * (454 u) >> 8 = u + ((198 u) >> 8), (88 u + 183 v) >> 8 = v + ((88 u - 73 v) >> 8),
 * all in 16 bits; vqmovun saturates like the clamps.
 */
static void convert_neon(const uint8_t *Y, const uint8_t *VU, int sw, int sh, int W, int H)
{
    const uint8x8_t x80 = vdup_n_u8(0x80);
    const int16x8_t c128 = vdupq_n_s16(128);
    uint8_t *o = rgb;
    int x, y;

    for (y = 0; y < sh; y++) {
        const uint8_t *py = Y + y * sw, *pc = VU + (y / 2) * sw;
        for (x = 0; x < sw; x += 8, o += 24) {
            uint8x8_t c = vld1_u8(pc + x);
            uint8x8x2_t vu = vuzp_u8(c, c);                   /* val[0] v0 v1 v2 v3, val[1] u0 u1 u2 u3 */
            int16x8_t v = vsubq_s16(vreinterpretq_s16_u16(vmovl_u8(vzip_u8(vu.val[0], vu.val[0]).val[0])), c128);
            int16x8_t u = vsubq_s16(vreinterpretq_s16_u16(vmovl_u8(vzip_u8(vu.val[1], vu.val[1]).val[0])), c128);
            int16x8_t l = vreinterpretq_s16_u16(vmovl_u8(vld1_u8(py + x)));
            int16x8_t r = vaddq_s16(l, vaddq_s16(v, vshrq_n_s16(vmulq_n_s16(v, 103), 8)));
            int16x8_t g = vsubq_s16(l, vaddq_s16(v, vshrq_n_s16(vsubq_s16(vmulq_n_s16(u, 88), vmulq_n_s16(v, 73)), 8)));
            int16x8_t b = vaddq_s16(l, vaddq_s16(u, vshrq_n_s16(vmulq_n_s16(u, 198), 8)));
            uint8x8x3_t px;
            px.val[0] = veor_u8(vqmovun_s16(r), x80);
            px.val[1] = veor_u8(vqmovun_s16(g), x80);
            px.val[2] = veor_u8(vqmovun_s16(b), x80);
            vst3_u8(o, px);
        }
        for (x = sw; x < W; x++, o += 3) o[0] = o[1] = o[2] = PAD ^ 0x80;
    }
    for (; y < H; y++)
        for (x = 0; x < W; x++, o += 3) o[0] = o[1] = o[2] = PAD ^ 0x80;
}
#endif

static void convert(const VIDEO_FRAME_INFO_S *fr)
{
    static int xmap[MAX_IN_W];
    const int W = net_hd[10], H = net_hd[11], sw = fr->VFrame.mWidth, sh = fr->VFrame.mHeight;
    const uint8_t *Y, *VU;
    uint8_t *o = rgb;
    int nw, nh, x, y, box;

    Y = fr->VFrame.mpVirAddr[0];
    VU = fr->VFrame.mpVirAddr[1];
    if (sw * H > sh * W) {
        nw = W;
        nh = sh * W / sw;
    } else {
        nh = H;
        nw = sw * H / sh;
    }
    box = sw >= 2 * nw && sh >= 2 * nh;
#ifdef __ARM_NEON
    if (nw == sw && nh == sh && sw % 8 == 0) {          /* own VIPP: already the size */
        convert_neon(Y, VU, sw, sh, W, H);
        return;
    }
#endif
    for (x = 0; x < nw; x++) xmap[x] = x * sw / nw;
    for (y = 0; y < H; y++) {
        x = 0;
        if (y < nh) {
            int sy = y * sh / nh;
            const uint8_t *py = Y + sy * sw, *pc = VU + (sy / 2) * sw;
            for (; x < nw; x++, o += 3) {
                int sx = xmap[x], l, v, u, r, g, b;
                l = box ? (py[sx] + py[sx + 1] + py[sx + sw] + py[sx + sw + 1] + 2) >> 2 : py[sx];
                v = pc[sx & ~1] - 128;
                u = pc[(sx & ~1) + 1] - 128;
                r = l + ((359 * v) >> 8);
                g = l - ((88 * u + 183 * v) >> 8);
                b = l + ((454 * u) >> 8);
                o[0] = (uint8_t) ((r < 0 ? 0 : r > 255 ? 255 : r) ^ 0x80);
                o[1] = (uint8_t) ((g < 0 ? 0 : g > 255 ? 255 : g) ^ 0x80);
                o[2] = (uint8_t) ((b < 0 ? 0 : b > 255 ? 255 : b) ^ 0x80);
            }
        }
        for (; x < W; x++, o += 3) o[0] = o[1] = o[2] = PAD ^ 0x80;
    }
}

/**
 * @brief #rgb -> input of the network: 3 of the 8 channels of an int8 NVDLA
 *        surface (the input slot of the arena is reused by the layers: written
 *        again for every analysis).
 */
static void expand(void)
{
    static uint8_t row[MAX_IN_W * 8];
    const int W = net_hd[10], H = net_hd[11];
    const uint8_t *p = rgb;
    int x, y;

    memset(row, 0, sizeof(row));
    for (y = 0; y < H; y++) {
        for (x = 0; x < W; x++, p += 3) {
            row[x * 8] = p[0];
            row[x * 8 + 1] = p[1];
            row[x * 8 + 2] = p[2];
        }
        memcpy(net_A + net_hd[7] + (size_t) y * net_hd[8], row, (size_t) W * 8);
    }
}

/**
 * @brief Add an object to #cand; when full it replaces the worst one, if better.
 * @param k  class
 * @param sc score
 * @param cx centre (pixels of the input of the network)
 * @param cy centre
 * @param w  width
 * @param h  height
 */
static void add_cand(int k, float sc, float cx, float cy, float w, float h)
{
    struct cand *c;
    int i, worst = 0;

    if (ncand[k] < MAX_CAND) {
        c = &cand[k][ncand[k]++];
    } else {
        for (i = 1; i < MAX_CAND; i++)
            if (cand[k][i].score < cand[k][worst].score) worst = i;
        if (cand[k][worst].score >= sc) return;
        c = &cand[k][worst];
    }
    c->x0 = cx - w / 2;
    c->y0 = cy - h / 2;
    c->x1 = cx + w / 2;
    c->y1 = cy + h / 2;
    c->score = sc;
}

/**
 * @brief Intersection over union of two boxes.
 * @param a box
 * @param b box
 * @return IoU 0..1
 */
static float iou(const struct cand *a, const struct cand *b)
{
    float w = fminf(a->x1, b->x1) - fmaxf(a->x0, b->x0), h = fminf(a->y1, b->y1) - fmaxf(a->y0, b->y0), in, un;

    if (w <= 0 || h <= 0) return 0;
    in = w * h;
    un = (a->x1 - a->x0) * (a->y1 - a->y0) + (b->x1 - b->x0) * (b->y1 - b->y0) - in;
    return un > 0 ? in / un : 0;
}

/**
 * @brief NMS of the objects of a class in #cand: best first, a box overlapping
 *        a kept one more than #NMS_IOU is the same object.
 * @param k   class
 * @param idx receives the indexes in cand[k] of the objects kept, best first
 * @param max size of idx
 * @return number of objects
 */
static int nms(int k, int *idx, int max)
{
    int used[MAX_CAND], i, j, best, n = 0;

    memset(used, 0, sizeof(used));
    while (n < max) {
        best = -1;
        for (i = 0; i < ncand[k]; i++)
            if (!used[i] && (best < 0 || cand[k][i].score > cand[k][best].score)) best = i;
        if (best < 0) break;
        used[best] = 1;
        for (j = 0; j < ncand[k]; j++)
            if (!used[j] && iou(&cand[k][best], &cand[k][j]) > NMS_IOU) used[j] = 1;
        idx[n++] = best;
    }
    return n;
}

/**
 * @brief Two boxes with the centres within f x the width and height (the
 *        larger of the two) and sizes within #MAX_RATIO.
 * @param d box
 * @param a box
 * @param f fraction of the size
 * @return 1 if near
 */
static int near(const struct cand *d, const struct cand *a, float f)
{
    float aw = a->x1 - a->x0, ah = a->y1 - a->y0, dw = d->x1 - d->x0, dh = d->y1 - d->y0;

    if (aw <= 0 || ah <= 0 || dw <= 0 || dh <= 0) return 0;
    return fabsf((d->x0 + d->x1) - (a->x0 + a->x1)) / 2 <= f * fmaxf(aw, dw) &&
           fabsf((d->y0 + d->y1) - (a->y0 + a->y1)) / 2 <= f * fmaxf(ah, dh) &&
           dw <= MAX_RATIO * aw && aw <= MAX_RATIO * dw && dh <= MAX_RATIO * ah && ah <= MAX_RATIO * dh;
}

/**
 * @brief Distance of the centres of two boxes, in widths and heights of the first.
 * @param d box
 * @param a box
 * @return distance
 */
static float dist(const struct cand *d, const struct cand *a)
{
    float dx = ((d->x0 + d->x1) - (a->x0 + a->x1)) / 2 / (a->x1 - a->x0);
    float dy = ((d->y0 + d->y1) - (a->y0 + a->y1)) / 2 / (a->y1 - a->y0);

    return dx * dx + dy * dy;
}

/**
 * @brief Is a box in the place where a vehicle stopped?
 *
 * The centre within #MOVED x the width and height (the larger of the two
 * boxes), and the sizes within #MAX_RATIO. Not IoU: the vehicles are small at 320x180 (a parked car
 * 25x12 pixels) and their boxes move by 2-3 pixels from analysis to analysis,
 * enough to drop the IoU of a still car below any useful threshold.
 *
 * @param d box
 * @param a place
 * @return 1 if in the same place
 */
static int same_place(const struct cand *d, const struct cand *a)
{
    return near(d, a, MOVED);
}

/**
 * @brief Vehicles: match the objects of the analysis with the tracked ones and
 *        keep only the ones that appeared or move.
 *
 * Every object, best first, goes to the still vehicle in whose place it is
 * (same_place()), else to the nearest vehicle not still whose last box is near
 * (near() with #NEAR: a car moves a lot in 0.2 s), else it is a new vehicle.
 * Still first: a car passing near a parked one would take the box of the
 * parked one, which would then count as moving. A vehicle out
 * of the place where it appeared has moved, and counts until it is still; out
 * of the place where it stopped it stops again where it is now; in the same
 * place for #STATIC_MS it is still. Vehicles not seen for #LOST_MS
 * (#STATIC_LOST_MS if still) are forgotten.
 *
 * @param k   class (#TRACK_CLS)
 * @param t   time of the analysis (ms)
 * @param idx objects (indexes in cand[k]); the moving ones are left at the start
 * @param n   number of objects
 * @return number of objects that moved
 */
static int track(int k, long long t, int *idx, int n)
{
    int matched[MAX_TRACK], i, j, best, nm = 0;
    float v, bv;

    if (!trk_t0) trk_t0 = t;
    memset(matched, 0, sizeof(matched));
    for (i = 0; i < n; i++) {
        const struct cand *d = &cand[k][idx[i]];
        struct track *r;

        /* a still vehicle in its place first: a moving one passing near would take its box */
        best = -1;
        bv = -1;
        for (j = 0; j < MAX_TRACK; j++) {
            if (!trk[j].used || !trk[j].still || matched[j] || !same_place(d, &trk[j].anchor)) continue;
            if ((v = iou(d, &trk[j].anchor)) > bv) {
                bv = v;
                best = j;
            }
        }
        if (best < 0) {
            bv = 1e9f;
            for (j = 0; j < MAX_TRACK; j++) {
                if (!trk[j].used || trk[j].still || matched[j] || !near(d, &trk[j].b, NEAR)) continue;
                if ((v = dist(d, &trk[j].b)) < bv) {
                    bv = v;
                    best = j;
                }
            }
        }
        if (best < 0) {                         /* new: a free entry, else the one not seen for longest */
            for (j = 0; j < MAX_TRACK && trk[j].used; j++) ;
            if (j == MAX_TRACK) {               /* MAX_OBJ < MAX_TRACK: an unmatched one exists */
                for (best = -1, j = 0; j < MAX_TRACK; j++)
                    if (!matched[j] && (best < 0 || trk[j].last_seen < trk[best].last_seen)) best = j;
                j = best;
            }
            best = j;
            trk[best].used = 1;
            trk[best].origin = *d;
            trk[best].moved = 0;
            trk[best].anchor = *d;
            trk[best].anchor_t = t;
            trk[best].still = t - trk_t0 < WARMUP_MS;
            if (cfg.debug) printf("ai: %s %d new at %.0f,%.0f %.0fx%.0f%s\n", cls_name[k], best, (d->x0 + d->x1) / 2,
                                  (d->y0 + d->y1) / 2, d->x1 - d->x0, d->y1 - d->y0, trk[best].still ? " (still)" : "");
        }
        r = &trk[best];
        matched[best] = 1;
        r->b = *d;
        r->last_seen = t;
        if (!r->still && !same_place(d, &r->anchor)) {         /* it moves */
            r->anchor = *d;
            r->anchor_t = t;
        }
        if (!r->still && !r->moved && !same_place(d, &r->origin)) {
            r->moved = 1;
            if (cfg.debug) printf("ai: %s %d moving at %.0f,%.0f\n", cls_name[k], best, (d->x0 + d->x1) / 2, (d->y0 + d->y1) / 2);
        }
        if (!r->still && t - r->anchor_t >= STATIC_MS) {
            r->still = 1;
            if (cfg.debug) printf("ai: %s %d still at %.0f,%.0f\n", cls_name[k], best, (d->x0 + d->x1) / 2, (d->y0 + d->y1) / 2);
        }
        if (!r->still && r->moved) idx[nm++] = idx[i];
    }
    for (j = 0; j < MAX_TRACK; j++)
        if (trk[j].used && !matched[j] && t - trk[j].last_seen > (trk[j].still ? STATIC_LOST_MS : LOST_MS))
            trk[j].used = 0;
    return nm;
}

/**
 * @brief Boxes of a class to snapshot.c, in thousandths of the frame (the
 *        letterbox is top-left).
 * @param k   class
 * @param idx objects (indexes in cand[k]), best first
 * @param n   number of objects (at most #BOX_MAX are sent)
 */
static void send_boxes(int k, const int *idx, int n)
{
    struct snap_box out[BOX_MAX];
    float sx, sy, r;
    int i;

    if (n > BOX_MAX) n = BOX_MAX;
    /* the frame fills the input from the top-left corner, scaled by r */
    r = fminf((float) net_hd[10] / cfg.width, (float) net_hd[11] / cfg.height);
    sx = 1000.0f / (cfg.width * r);
    sy = 1000.0f / (cfg.height * r);
    for (i = 0; i < n; i++) {
        const struct cand *c = &cand[k][idx[i]];
        out[i].x0 = (short) fmaxf(0, fminf(1000, c->x0 * sx));
        out[i].y0 = (short) fmaxf(0, fminf(1000, c->y0 * sy));
        out[i].x1 = (short) fmaxf(0, fminf(1000, c->x1 * sx));
        out[i].y1 = (short) fmaxf(0, fminf(1000, c->y1 * sy));
    }
    snapshot_boxes(BOX_PERSON + k, out, n);
}

/**
 * @brief Read the heads: objects per enabled class (count and best score).
 *
 * Channel ch of head i at (y, x) is at off + (ch / 8) * surf + y * line +
 * x * 8 + ch % 8; channels 0-3 box, 4 objectness, 8.. classes. The count is of
 * the cells above the score (no NMS: the events need only presence); the boxes
 * of the cells go to #cand (at most #MAX_CAND per class, the best ones kept).
 */
static void decode(void)
{
    int i, k, x, y;

    for (k = 0; k < NCLS; k++) {
        cls[k].count = 0;
        cls[k].best = 0;
        ncand[k] = 0;
    }
    for (i = 0; i < NHEAD; i++) {
        uint32_t off = net_outs[i][0], line = net_outs[i][1], surf = net_outs[i][2];
        int ns = (net_outs[i][3] + 7) / 8, gh = net_outs[i][4], gw = net_outs[i][5];
        float stride = (float) net_hd[10] / gw, q = hscale[i];

        memcpy(hbuf[i], net_A + off, (size_t) surf * ns);
#define V(ch, yy, xx) hbuf[i][(size_t) ((ch) / 8) * surf + (size_t) (yy) * line + (size_t) (xx) * 8 + (ch) % 8]
        for (y = 0; y < gh; y++)
            for (x = 0; x < gw; x++) {
                float obj = sig_lut[i][(uint8_t) V(4, y, x)];
                if (obj < SCORE_MIN) continue;
                for (k = 0; k < NCLS; k++) {
                    float sc;
                    if (!enabled[k]) continue;
                    sc = obj * sig_lut[i][(uint8_t) V(8 + k, y, x)];
                    if (sc < SCORE_MIN) continue;
                    cls[k].count++;
                    if (sc > cls[k].best) cls[k].best = sc;
                    add_cand(k, sc, ((int8_t) V(0, y, x) * q + x) * stride, ((int8_t) V(1, y, x) * q + y) * stride,
                             expf((int8_t) V(2, y, x) * q) * stride, expf((int8_t) V(3, y, x) * q) * stride);
                }
            }
#undef V
    }
}

/**
 * @brief Events after an analysis: a class appears after #HITS analyses in a
 *        row with an object, is gone after hold seconds without.
 * @param t current time (ms, monotonic)
 */
static void events(long long t)
{
    int idx[MAX_OBJ], n, k;

    for (k = 0; k < NCLS; k++) {
        if (!enabled[k]) continue;
        n = cls[k].count ? nms(k, idx, MAX_OBJ) : 0;
        if (k == TRACK_CLS) n = track(k, t, idx, n);    /* parked cars don't count */
        cls[k].count = n;
        cls[k].streak = cls[k].count ? cls[k].streak + 1 : 0;
        if (cls[k].count) {
            cls[k].last_seen = t;
            send_boxes(k, idx, n);
        }
        if (!cls[k].present && cls[k].streak >= HITS) {
            cls[k].present = 1;
            printf("ai: %s (score %.2f)\n", cls_name[k], cls[k].best);
            send_event(k, 1);
        } else if (cls[k].present && t - cls[k].last_seen >= cfg.hold * 1000LL) {
            cls[k].present = 0;
            printf("ai: %s gone\n", cls_name[k]);
            send_event(k, 0);
        }
    }
}

/**
 * @brief Frame thread: takes and releases every frame of the virtual channel;
 *        detect.ai.fps of them per second go to #rgb, if the previous one has
 *        been taken by the analysis.
 * @param arg unused
 * @return NULL
 */
static void *grab_thread(void *arg)
{
    VIDEO_FRAME_INFO_S f;
    long long t, next = 0, period = 1000 / cfg.fps;

    (void) arg;
    prctl(PR_SET_NAME, "avd_ai_grab");
    while (running) {
        if (AW_MPI_VI_GetFrame(cfg.vipp, cfg.chn, &f, 500) != SUCCESS) continue;
        t = now_ms();
        if (t >= next && !rgb_ready) {
            next = (next && t - next < period) ? next + period : t + period;
            convert(&f);
            pthread_mutex_lock(&rgb_lock);
            rgb_ready = 1;
            pthread_cond_signal(&rgb_cond);
            pthread_mutex_unlock(&rgb_lock);
        }
        AW_MPI_VI_ReleaseFrame(cfg.vipp, cfg.chn, &f);
    }
    return NULL;
}

/**
 * @brief Analysis thread: network on the frames of #rgb, decode, events.
 * @param arg unused
 * @return NULL
 */
static void *ai_thread(void *arg)
{
    long long t, stat_t = now_ms(), start_t = stat_t;
    double npu_ms, cpu_ms, sum_ms = 0, sum_npu = 0;
    int fails = 0, n = 0, dumped = 0;

    (void) arg;
    prctl(PR_SET_NAME, "avd_ai");
    setpriority(PRIO_PROCESS, (id_t) syscall(SYS_gettid), AI_NICE);

    while (running) {
        double t0;
        pthread_mutex_lock(&rgb_lock);
        while (running && !rgb_ready) pthread_cond_wait(&rgb_cond, &rgb_lock);
        pthread_mutex_unlock(&rgb_lock);
        if (!running) break;
        t = now_ms();
        t0 = net_now_ms();
        if (cfg.debug && !dumped && t - start_t >= 30000) {    /* debug: an input after 30 s (AE settled) */
            FILE *fp = fopen(AI_DEBUG_INPUT, "wb");
            if (fp) {
                fwrite(rgb, 3, (size_t) net_hd[10] * net_hd[11], fp);
                fclose(fp);
                printf("ai: input %ux%u RGB (u8 ^ 0x80) in %s\n", net_hd[10], net_hd[11], AI_DEBUG_INPUT);
            }
            dumped = 1;
        }
        expand();
        rgb_ready = 0;                          /* rgb can take the next frame */
        if (net_run(&npu_ms, &cpu_ms) != 0) {
            if (++fails >= MAX_FAIL) {
                fprintf(stderr, "ai: the NPU failed %d times in a row: detection stopped\n", fails);
                break;                          /* avd_ai_grab goes on releasing the frames */
            }
            continue;
        }
        fails = 0;
        decode();
        events(t);
        sum_ms += net_now_ms() - t0;
        sum_npu += npu_ms;
        n++;
        if (cfg.debug && (cls[0].count || cls[1].count || cls[2].count))
            printf("ai: person %d (%.2f), animal %d (%.2f), vehicle %d (%.2f), %.1f ms (NPU %.1f, CPU ops %.1f)\n",
                   cls[0].count, cls[0].best, cls[1].count, cls[1].best, cls[2].count, cls[2].best,
                   net_now_ms() - t0, npu_ms, cpu_ms);
        if (cfg.debug && t - stat_t >= 60000) {
            printf("ai: %d analyses in %lld s, %.1f ms each (NPU %.1f)\n", n, (t - stat_t) / 1000,
                   sum_ms / n, sum_npu / n);
            stat_t = t;
            sum_ms = sum_npu = 0;
            n = 0;
        }
    }
    return NULL;
}

/** @brief Start the detection (see ai.h). */
int ai_start(const struct ai_cfg *c)
{
    int i, q;

    cfg = *c;
    enabled[0] = cfg.person;
    enabled[1] = cfg.animal;
    enabled[2] = cfg.vehicle;
    if (cfg.face) fprintf(stderr, "ai: face detection is not available\n");
    if (!enabled[0] && !enabled[1] && !enabled[2]) return 0;
    if (cfg.fps < 1) cfg.fps = 1;
    if (cfg.hold < 1) cfg.hold = 1;
    memset(cls, 0, sizeof(cls));

    if (load_module() < 0) return -1;
    if (net_load(AI_MODEL, -1) != 0) {
        fprintf(stderr, "ai: can't load %s\n", AI_MODEL);
        net_unload();
        return -1;
    }
    if (net_hd[12] != NHEAD || net_hd[10] > MAX_IN_W || net_outs[0][3] < 8 + NCLS) {
        fprintf(stderr, "ai: %s: not a %d class network\n", AI_MODEL, NCLS);
        net_unload();
        return -1;
    }
    nrt_set_poll_us(POLL_US);
    for (i = 0; i < NHEAD; i++) {
        float sc;
        memcpy(&sc, &net_hd[13 + i], 4);
        hscale[i] = sc;
        for (q = 0; q < 256; q++) sig_lut[i][q] = 1 / (1 + expf(-(int8_t) q * sc));
        hbuf[i] = malloc((size_t) net_outs[i][2] * ((net_outs[i][3] + 7) / 8));
        if (!hbuf[i]) {
            ai_stop();
            return -1;
        }
    }
    rgb = malloc((size_t) net_hd[10] * net_hd[11] * 3);
    rgb_ready = 0;
    if (!rgb) {
        ai_stop();
        return -1;
    }
    if (AW_MPI_VI_CreateVirChn(cfg.vipp, cfg.chn, NULL) != SUCCESS ||
        AW_MPI_VI_EnableVirChn(cfg.vipp, cfg.chn) != SUCCESS) {
        fprintf(stderr, "ai: can't open vipp %d chn %d\n", cfg.vipp, cfg.chn);
        ai_stop();
        return -1;
    }
    running = 1;
    if (pthread_create(&th_grab, NULL, grab_thread, NULL) != 0) {
        running = 0;
        AW_MPI_VI_DisableVirChn(cfg.vipp, cfg.chn);
        AW_MPI_VI_DestoryVirChn(cfg.vipp, cfg.chn);
        ai_stop();
        return -1;
    }
    if (pthread_create(&th, NULL, ai_thread, NULL) != 0) {
        running = 0;
        pthread_join(th_grab, NULL);
        AW_MPI_VI_DisableVirChn(cfg.vipp, cfg.chn);
        AW_MPI_VI_DestoryVirChn(cfg.vipp, cfg.chn);
        ai_stop();
        return -1;
    }
    printf("ai: on (%s%s%s), %d analyses/s, hold %d s, frames %dx%d of vipp %d chn %d\n",
           enabled[0] ? "person " : "", enabled[1] ? "animal " : "", enabled[2] ? "vehicle " : "",
           cfg.fps, cfg.hold, cfg.width, cfg.height, cfg.vipp, cfg.chn);
    return 0;
}

/** @brief Stop the detection (see ai.h). */
void ai_stop(void)
{
    int i;

    if (running) {
        pthread_mutex_lock(&rgb_lock);
        running = 0;
        pthread_cond_broadcast(&rgb_cond);
        pthread_mutex_unlock(&rgb_lock);
        pthread_join(th, NULL);
        pthread_join(th_grab, NULL);
        for (i = 0; i < NCLS; i++) {          /* no event left open in record */
            if (cls[i].present) send_event(i, 0);
            cls[i].present = 0;
        }
        AW_MPI_VI_DisableVirChn(cfg.vipp, cfg.chn);
        AW_MPI_VI_DestoryVirChn(cfg.vipp, cfg.chn);
    }
    for (i = 0; i < NHEAD; i++) {
        free(hbuf[i]);
        hbuf[i] = NULL;
    }
    free(rgb);
    rgb = NULL;
    if (net_A) net_unload();
}
