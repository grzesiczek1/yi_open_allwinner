/*
 * Copyright (c) 2026 roleo.
 *
 * This program is free software: you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation, version 3.
 *
 * This program is distributed in the hope that it will be useful, but
 * WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE. See the GNU
 * General Public License for more details.
 *
 * You should have received a copy of the GNU General Public License
 * along with this program. If not, see <http://www.gnu.org/licenses/>.
 */

/**
 * @file ai.c
 * @brief Detection of people, animals and vehicles on the NPU.
 *
 * The network is "pav_320x192" (kernel/work/npu/train: YOLOX width 0.25, 3 classes,
 * 320x192, trained on COCO), compiled to int8 for the NVDLA of the V831 by the
 * y623-mainline https://github.com/k0tletki/y623-mainline compiler and run by
 * the runtime in npu/ through /dev/npu (kernel module sun8i_npu_bsp).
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
#define MAX_CAND    64                  /**< objects per class before the NMS */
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
 * @brief Boxes of a class to snapshot.c: NMS of #cand (best first, a box
 *        overlapping a kept one more than #NMS_IOU is the same object), in
 *        thousandths of the frame (the letterbox is top-left).
 * @param k class
 */
static void send_boxes(int k)
{
    struct snap_box out[BOX_MAX];
    float sx, sy, r;
    int used[MAX_CAND], i, j, best, n = 0;

    /* the frame fills the input from the top-left corner, scaled by r */
    r = fminf((float) net_hd[10] / cfg.width, (float) net_hd[11] / cfg.height);
    sx = 1000.0f / (cfg.width * r);
    sy = 1000.0f / (cfg.height * r);
    memset(used, 0, sizeof(used));
    while (n < BOX_MAX) {
        best = -1;
        for (i = 0; i < ncand[k]; i++)
            if (!used[i] && (best < 0 || cand[k][i].score > cand[k][best].score)) best = i;
        if (best < 0) break;
        used[best] = 1;
        for (j = 0; j < ncand[k]; j++)
            if (!used[j] && iou(&cand[k][best], &cand[k][j]) > NMS_IOU) used[j] = 1;
        out[n].x0 = (short) fmaxf(0, fminf(1000, cand[k][best].x0 * sx));
        out[n].y0 = (short) fmaxf(0, fminf(1000, cand[k][best].y0 * sy));
        out[n].x1 = (short) fmaxf(0, fminf(1000, cand[k][best].x1 * sx));
        out[n].y1 = (short) fmaxf(0, fminf(1000, cand[k][best].y1 * sy));
        n++;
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
    int k;

    for (k = 0; k < NCLS; k++) {
        if (!enabled[k]) continue;
        cls[k].streak = cls[k].count ? cls[k].streak + 1 : 0;
        if (cls[k].count) {
            cls[k].last_seen = t;
            send_boxes(k);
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
    enabled[0] = cfg.human;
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
