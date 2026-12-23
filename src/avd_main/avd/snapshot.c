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
 * @file snapshot.c
 * @brief JPEG snapshots on request.
 *
 * Request: message to /ipc_rmm (16 byte header of dispatcher)
 *   target 2 (avd), mainOperation = subOperation = 0x1007, length = payload size
 *   payload: "PATH\0" (absolute path, at most 63 characters)
 *            optionally followed by "RES[,OPTION...]\0" (our extension)
 *              RES      "high" (main VIPP size), "low" (sub VIPP size), "WxH" or empty (default)
 *              OPTION   1..99 = JPEG quality, "osd" / "noosd" = with / without the OSD
 *
 * Capture: the sub VIPP when the size fits in it, else the main one; the
 * frame goes to a JPEG encoder channel (non tunnelled) that scales it to the
 * requested size. VI channel and encoder exist only during the snapshot (the
 * JPEG stream buffer is ION memory).
 */

#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <mqueue.h>
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/prctl.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#include <mm_common.h>
#include <mm_comm_region.h>
#include <mm_comm_venc.h>
#include <mpi_region.h>
#include <mpi_vi.h>
#include <mpi_venc.h>

#include "snapshot.h"
#include "osd.h"

/** @brief Size of the header of the dispatcher messages. */
#define MSG_HDR     16
/** @brief Maximum size of a message. */
#define MSG_MAX     512
/** @brief Minimum width and height of a snapshot. */
#define MIN_SIZE    64

/** @brief Configuration (copy). */
static struct snapshot_cfg cfg;
/** @brief /ipc_rmm reader thread. */
static pthread_t th;
/** @brief The reader runs. */
static volatile int running;
/** @brief /ipc_rmm, read side. */
static mqd_t q = (mqd_t) -1;
/** @brief One snapshot at a time. */
static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;

/** @brief Debug message on stderr. */
#define DBG(...) do { if (cfg.debug) fprintf(stderr, __VA_ARGS__); } while (0)

/** @brief Overlay region of the boxes (osd.c uses 20-23). */
#define BOX_HANDLE  30

/** @brief Names of the kinds of boxes (option "box="). */
static const char *const box_names[BOX_KINDS] = { "motion", "person", "animal", "vehicle" };
/** @brief Colours (ARGB1555): motion yellow, person red, animal green, vehicle cyan. */
static const uint16_t box_colors[BOX_KINDS] = { 0xffe0, 0xfc00, 0x83e0, 0x83ff };
/** @brief Last boxes of every kind and when they were seen. */
static struct {
    struct snap_box b[BOX_MAX];
    int n;
    struct timespec t;
} boxes[BOX_KINDS];
static pthread_mutex_t box_lock = PTHREAD_MUTEX_INITIALIZER;

/**
 * @brief Milliseconds elapsed since t0 (CLOCK_MONOTONIC).
 * @param t0 start time
 * @return milliseconds
 */
static long ms_since(const struct timespec *t0)
{
    struct timespec t;

    clock_gettime(CLOCK_MONOTONIC, &t);
    return (t.tv_sec - t0->tv_sec) * 1000 + (t.tv_nsec - t0->tv_nsec) / 1000000;
}

/**
 * @brief "high", "low", "WxH" -> size (multiple of 8, at most the main VIPP size).
 * @param res resolution; NULL or "" = "high"
 * @param w   receives the width
 * @param h   receives the height
 * @return 0, or -1 if invalid or out of range
 */
static int parse_res(const char *res, int *w, int *h)
{
    if (!res || !*res || !strcmp(res, "high")) {
        *w = cfg.width[0];
        *h = cfg.height[0];
    } else if (!strcmp(res, "low")) {
        *w = cfg.width[1];
        *h = cfg.height[1];
    } else if (sscanf(res, "%dx%d", w, h) != 2) {
        return -1;
    }
    *w &= ~7;
    *h &= ~7;
    if (*w < MIN_SIZE || *h < MIN_SIZE || *w > cfg.width[0] || *h > cfg.height[0]) return -1;
    return 0;
}

/** @brief Keep the boxes of a kind (see snapshot.h). */
void snapshot_boxes(int kind, const struct snap_box *b, int n)
{
    if (kind < 0 || kind >= BOX_KINDS || n <= 0) return;
    if (n > BOX_MAX) n = BOX_MAX;
    pthread_mutex_lock(&box_lock);
    memcpy(boxes[kind].b, b, n * sizeof(*b));
    boxes[kind].n = n;
    clock_gettime(CLOCK_MONOTONIC, &boxes[kind].t);
    pthread_mutex_unlock(&box_lock);
}

/**
 * @brief Draw the outline of a rectangle in an ARGB1555 bitmap (clipped).
 * @param px     bitmap
 * @param bw     width of the bitmap
 * @param bh     height of the bitmap
 * @param x0     left (bitmap coordinates)
 * @param y0     top
 * @param x1     right (excluded)
 * @param y1     bottom (excluded)
 * @param th     thickness of the lines
 * @param color  colour
 */
static void draw_rect(uint16_t *px, int bw, int bh, int x0, int y0, int x1, int y1, int th, uint16_t color)
{
    int x, y;

    for (y = y0; y < y1; y++) {
        if (y < 0 || y >= bh) continue;
        for (x = x0; x < x1; x++) {
            if (x < 0 || x >= bw) continue;
            if (y < y0 + th || y >= y1 - th || x < x0 + th || x >= x1 - th) px[y * bw + x] = color;
        }
    }
}

/**
 * @brief Attach to the JPEG encoder a region with the recent boxes of a kind.
 *
 * One region over all the boxes (the encoder wants positions and sizes in
 * steps of 16 pixels, the lines are drawn at the exact pixels inside it),
 * in the coordinates of the final image. Call after StartRecvPic, like
 * osd_attach().
 *
 * @param kind  BOX_MOTION... BOX_VEHICLE
 * @param venc  JPEG encoder channel
 * @param w     width of the image
 * @param h     height of the image
 * @return 1 if the region is attached (box_detach()), 0 if no recent boxes or errors
 */
static int box_attach(int kind, int venc, int w, int h)
{
    struct snap_box b[BOX_MAX];
    int n = 0, i, th, ux0 = w, uy0 = h, ux1 = 0, uy1 = 0, rx, ry, rw, rh;
    RGN_ATTR_S a;
    RGN_CHN_ATTR_S ca;
    MPP_CHN_S chn = { MOD_ID_VENC, 0, venc };
    BITMAP_S bm;
    uint16_t *px;

    if (kind < 0 || kind >= BOX_KINDS) return 0;
    pthread_mutex_lock(&box_lock);
    if (boxes[kind].n && ms_since(&boxes[kind].t) <= BOX_AGE_MS) {
        n = boxes[kind].n;
        memcpy(b, boxes[kind].b, n * sizeof(*b));
    }
    pthread_mutex_unlock(&box_lock);
    if (!n) {
        DBG("snapshot: no recent %s box\n", box_names[kind]);
        return 0;
    }
    th = w / 320;                               /* 2 pixels at 640, 6 at 1920 */
    if (th < 2) th = 2;
    for (i = 0; i < n; i++) {                   /* to pixels, at least 4 lines wide */
        b[i].x0 = b[i].x0 * w / 1000;
        b[i].x1 = b[i].x1 * w / 1000;
        b[i].y0 = b[i].y0 * h / 1000;
        b[i].y1 = b[i].y1 * h / 1000;
        if (b[i].x1 - b[i].x0 < 4 * th) b[i].x1 = b[i].x0 + 4 * th;
        if (b[i].y1 - b[i].y0 < 4 * th) b[i].y1 = b[i].y0 + 4 * th;
        if (b[i].x0 < ux0) ux0 = b[i].x0;
        if (b[i].y0 < uy0) uy0 = b[i].y0;
        if (b[i].x1 > ux1) ux1 = b[i].x1;
        if (b[i].y1 > uy1) uy1 = b[i].y1;
    }
    rx = (ux0 < 0 ? 0 : ux0) & ~15;
    ry = (uy0 < 0 ? 0 : uy0) & ~15;
    rw = ((ux1 + 15) & ~15) - rx;
    rh = ((uy1 + 15) & ~15) - ry;
    if (rx + rw > (w & ~15)) rw = (w & ~15) - rx;
    if (ry + rh > (h & ~15)) rh = (h & ~15) - ry;
    if (rw < 16 || rh < 16) return 0;
    if (!(px = calloc((size_t) rw * rh, 2))) return 0;
    for (i = 0; i < n; i++)
        draw_rect(px, rw, rh, b[i].x0 - rx, b[i].y0 - ry, b[i].x1 - rx, b[i].y1 - ry, th, box_colors[kind]);

    memset(&a, 0, sizeof(a));
    a.enType = OVERLAY_RGN;
    a.unAttr.stOverlay.mPixelFmt = MM_PIXEL_FORMAT_RGB_1555;
    a.unAttr.stOverlay.mBgColor = 0;
    a.unAttr.stOverlay.mSize.Width = rw;
    a.unAttr.stOverlay.mSize.Height = rh;
    if (AW_MPI_RGN_Create(BOX_HANDLE, &a) != SUCCESS) {
        fprintf(stderr, "snapshot: box region: create failed\n");
        free(px);
        return 0;
    }
    bm.mPixelFormat = MM_PIXEL_FORMAT_RGB_1555;
    bm.mWidth = rw;
    bm.mHeight = rh;
    bm.mpData = px;
    AW_MPI_RGN_SetBitMap(BOX_HANDLE, &bm);
    free(px);
    memset(&ca, 0, sizeof(ca));
    ca.bShow = TRUE;
    ca.enType = OVERLAY_RGN;
    ca.unChnAttr.stOverlayChn.stPoint.X = rx;
    ca.unChnAttr.stOverlayChn.stPoint.Y = ry;
    ca.unChnAttr.stOverlayChn.mFgAlpha = 0;     /* the alpha of every pixel decides */
    ca.unChnAttr.stOverlayChn.mBgAlpha = 0;
    ca.unChnAttr.stOverlayChn.mLayer = 1;
    if (AW_MPI_RGN_AttachToChn(BOX_HANDLE, &chn, &ca) != SUCCESS) {
        fprintf(stderr, "snapshot: box region %dx%d at %d,%d: attach failed\n", rw, rh, rx, ry);
        AW_MPI_RGN_Destroy(BOX_HANDLE);
        return 0;
    }
    DBG("snapshot: %d %s box(es), region %dx%d at %d,%d\n", n, box_names[kind], rw, rh, rx, ry);
    return 1;
}

/**
 * @brief Detach and destroy the region of box_attach().
 * @param venc JPEG encoder channel
 */
static void box_detach(int venc)
{
    MPP_CHN_S chn = { MOD_ID_VENC, 0, venc };

    AW_MPI_RGN_DetachFromChn(BOX_HANDLE, &chn);
    AW_MPI_RGN_Destroy(BOX_HANDLE);
}

/**
 * @brief Write the JPEG as PATH.tmp and rename it to PATH.
 * @param path file
 * @param p    JPEG stream (up to 3 parts)
 * @return 0, or -1 on errors (the temporary file is removed)
 */
static int write_file(const char *path, const VENC_PACK_S *p)
{
    char tmp[PATH_MAX];
    FILE *f;
    int ok;

    snprintf(tmp, sizeof(tmp), "%s.tmp", path);
    if (!(f = fopen(tmp, "wb"))) {
        fprintf(stderr, "snapshot: %s: %s\n", tmp, strerror(errno));
        return -1;
    }
    ok = fwrite(p->mpAddr0, 1, p->mLen0, f) == p->mLen0;
    if (ok && p->mLen1) ok = fwrite(p->mpAddr1, 1, p->mLen1, f) == p->mLen1;
    if (ok && p->mLen2) ok = fwrite(p->mpAddr2, 1, p->mLen2, f) == p->mLen2;
    if (fclose(f) != 0) ok = 0;
    if (!ok || rename(tmp, path) != 0) {
        fprintf(stderr, "snapshot: can't write %s: %s\n", path, strerror(errno));
        unlink(tmp);
        return -1;
    }
    return 0;
}

/**
 * @brief Encoder callback: nothing to do.
 *
 * Non tunnelled encoder: it reports here when it's done with the input frame
 * (released after GetStream).
 *
 * @param cookie unused
 * @param chn    unused
 * @param ev     unused
 * @param data   unused
 * @return SUCCESS
 */
static ERRORTYPE venc_event(void *cookie, MPP_CHN_S *chn, MPP_EVENT_TYPE ev, void *data)
{
    return SUCCESS;
}

/**
 * @brief Take a snapshot now (see snapshot.h).
 *
 * The sub VIPP when the size fits in it, else the main one; VI channel and
 * JPEG encoder exist only during the snapshot.
 */
int snapshot_jpeg(const char *path, const char *res, int quality, int osd, int box)
{
    MPPCallbackInfo cb = { NULL, venc_event };
    VENC_CHN_ATTR_S a;
    VENC_PARAM_JPEG_S jp;
    VIDEO_FRAME_INFO_S f;
    VENC_STREAM_S st;
    VENC_PACK_S pack;
    struct timespec t0;
    int w, h, s, vipp, chn, ret = -1, have_frame = 0, venc_ok = 0, rgn = 0, boxed = 0;

    if (!running) return -1;
    if (!res || !*res) res = cfg.resolution;
    if (parse_res(res, &w, &h) < 0) {
        fprintf(stderr, "snapshot: invalid resolution \"%s\"\n", res);
        return -1;
    }
    if (quality <= 0) quality = cfg.quality;
    if (quality > 99) quality = 99;
    if (osd < 0) osd = cfg.osd;
    s = (w <= cfg.width[1] && h <= cfg.height[1]) ? 1 : 0;      /* source VIPP */
    vipp = cfg.vipp[s];
    chn = cfg.chn[s];

    pthread_mutex_lock(&lock);
    clock_gettime(CLOCK_MONOTONIC, &t0);
    if (AW_MPI_VI_CreateVirChn(vipp, chn, NULL) != SUCCESS) {
        fprintf(stderr, "snapshot: can't open vipp %d chn %d\n", vipp, chn);
        goto out;
    }
    if (AW_MPI_VI_EnableVirChn(vipp, chn) != SUCCESS) {
        fprintf(stderr, "snapshot: can't enable vipp %d chn %d\n", vipp, chn);
        goto out_vi;
    }

    memset(&a, 0, sizeof(a));
    a.VeAttr.Type = PT_JPEG;
    a.VeAttr.SrcPicWidth = cfg.width[s];
    a.VeAttr.SrcPicHeight = cfg.height[s];
    a.VeAttr.Field = VIDEO_FIELD_FRAME;
    a.VeAttr.PixelFormat = MM_PIXEL_FORMAT_YVU_SEMIPLANAR_420;
    a.VeAttr.AttrJpeg.bByFrame = TRUE;
    a.VeAttr.AttrJpeg.PicWidth = w;
    a.VeAttr.AttrJpeg.PicHeight = h;
    a.VeAttr.AttrJpeg.BufSize = ((w * h * 3 / 4) + 1023) & ~1023;
    if (AW_MPI_VENC_CreateChn(cfg.venc, &a) != SUCCESS) {
        fprintf(stderr, "snapshot: can't create the JPEG encoder (chn %d)\n", cfg.venc);
        goto out_vi_en;
    }
    venc_ok = 1;
    AW_MPI_VENC_RegisterCallback(cfg.venc, &cb);
    memset(&jp, 0, sizeof(jp));
    jp.Qfactor = quality;
    AW_MPI_VENC_SetJpegParam(cfg.venc, &jp);
    if (AW_MPI_VENC_StartRecvPic(cfg.venc) != SUCCESS) {
        fprintf(stderr, "snapshot: JPEG encoder start failed\n");
        goto out_venc;
    }
    /* OSD: the regions of the stream of the same VIPP (after StartRecvPic, see osd_attach) */
    if (osd) rgn = osd_attach(s, cfg.venc, w, h);
    if (box >= 0) boxed = box_attach(box, cfg.venc, w, h);

    if (AW_MPI_VI_GetFrame(vipp, chn, &f, 2000) != SUCCESS) {
        fprintf(stderr, "snapshot: no frame from vipp %d\n", vipp);
        goto out_stop;
    }
    have_frame = 1;
    if (AW_MPI_VENC_SendFrame(cfg.venc, &f, 0) != SUCCESS) {
        fprintf(stderr, "snapshot: SendFrame failed\n");
        goto out_stop;
    }
    memset(&st, 0, sizeof(st));
    memset(&pack, 0, sizeof(pack));
    st.mPackCount = 1;
    st.mpPack = &pack;
    if (AW_MPI_VENC_GetStream(cfg.venc, &st, 3000) != SUCCESS) {
        fprintf(stderr, "snapshot: no JPEG from the encoder\n");
        goto out_stop;
    }
    ret = write_file(path, &pack);
    if (ret == 0)       /* only with debug: /tmp/avd.log is in RAM */
        DBG("snapshot: %s %dx%d q%d %u bytes (vipp %d, %ld ms)\n", path, w, h, quality,
               pack.mLen0 + pack.mLen1 + pack.mLen2, vipp, ms_since(&t0));
    AW_MPI_VENC_ReleaseStream(cfg.venc, &st);

out_stop:
    AW_MPI_VENC_StopRecvPic(cfg.venc);
    if (have_frame) AW_MPI_VI_ReleaseFrame(vipp, chn, &f);
out_venc:
    if (boxed) box_detach(cfg.venc);
    osd_detach(s, cfg.venc, rgn);
    if (venc_ok) {
        AW_MPI_VENC_ResetChn(cfg.venc);
        AW_MPI_VENC_DestroyChn(cfg.venc);
    }
out_vi_en:
    AW_MPI_VI_DisableVirChn(vipp, chn);
out_vi:
    AW_MPI_VI_DestoryVirChn(vipp, chn);
out:
    pthread_mutex_unlock(&lock);
    return ret;
}

/* ------------------------------------------------------------------------ */
/* /ipc_rmm                                                                 */

/**
 * @brief Handle a message of /ipc_rmm: snapshot request (AVD_SNAPSHOT), key frame
 *        request (AVD_IDR), the others are ignored.
 *
 * Payload: "PATH\0" (absolute path) optionally followed by "RES[,OPTION...]\0";
 * options: quality 1..99, osd, noosd, box=motion|person|animal|vehicle.
 *
 * @param m message (16 byte header and payload)
 * @param n size of the message
 */
static void handle(const uint8_t *m, int n)
{
    uint16_t op;
    uint32_t len;
    char path[PATH_MAX], opt[64] = "", *tok, *sp;
    const char *p, *end;
    int quality = 0, osd = -1, box = -1, k;

    if (n < MSG_HDR) return;
    op = m[8] | (m[9] << 8);
    len = m[12] | (m[13] << 8) | (m[14] << 16) | ((uint32_t) m[15] << 24);
    DBG("snapshot: /ipc_rmm message 0x%04x from 0x%x, %d bytes\n", op, m[4] | (m[5] << 8), n);
    if (op == AVD_IDR) {
        if (cfg.idr) cfg.idr(n > MSG_HDR ? m[MSG_HDR] : 0);
        return;
    }
    if (op != AVD_SNAPSHOT) return;
    if (cfg.off && cfg.off()) {             /* the lens is covered: no file, the client times out */
        fprintf(stderr, "snapshot: camera switched off, no snapshot\n");
        return;
    }

    /* payload: the header length is not always reliable, the message size is */
    if (len == 0 || len > (uint32_t) (n - MSG_HDR)) len = n - MSG_HDR;
    p = (const char *) m + MSG_HDR;
    end = p + len;
    n = strnlen(p, len);
    if (n == 0 || n >= (int) sizeof(path) || p[0] != '/') {
        fprintf(stderr, "snapshot: request without an absolute path\n");
        return;
    }
    memcpy(path, p, n);
    path[n] = 0;
    p += n + 1;
    if (p < end) {
        n = strnlen(p, end - p);
        if (n >= (int) sizeof(opt)) n = sizeof(opt) - 1;
        memcpy(opt, p, n);
        opt[n] = 0;
        if ((tok = strchr(opt, ','))) {
            *tok++ = 0;
            for (tok = strtok_r(tok, ",", &sp); tok; tok = strtok_r(NULL, ",", &sp)) {
                if (!strcmp(tok, "osd")) osd = 1;
                else if (!strcmp(tok, "noosd")) osd = 0;
                else if (!strncmp(tok, "box=", 4)) {
                    for (k = 0; k < BOX_KINDS; k++)
                        if (!strcmp(tok + 4, box_names[k])) box = k;
                }
                else if (atoi(tok) > 0) quality = atoi(tok);
            }
        }
    }
    snapshot_jpeg(path, opt, quality, osd, box);
}

/**
 * @brief Open /ipc_rmm, creating it if missing (mode 0666; dispatcher creates it too).
 * @param flags open flags (O_CREAT is added)
 * @return the queue, (mqd_t) -1 on errors
 */
static mqd_t queue_open(int flags)
{
    struct mq_attr at = { .mq_maxmsg = 8, .mq_msgsize = MSG_MAX };
    mode_t old = umask(0);
    mqd_t r = mq_open(AVD_QUEUE, flags | O_CREAT, 0666, &at);   /* dispatcher creates it too */

    umask(old);
    return r;
}

/**
 * @brief Thread: reads /ipc_rmm (stale messages dropped at the start) and handles the requests.
 * @param arg unused
 * @return NULL
 */
static void *ipc_thread(void *arg)
{
    struct mq_attr at;
    uint8_t *buf;
    long size = MSG_MAX;

    prctl(PR_SET_NAME, "ipc_rmm");
    if (mq_getattr(q, &at) == 0 && at.mq_msgsize > size) size = at.mq_msgsize;
    if (!(buf = malloc(size))) return NULL;
    /*
     * Messages queued before the start are stale: a client that gave up (avd
     * -s waits 5 s, snapshot.sh then uses imggrabber) has already removed its
     * file, and a late snapshot would be left in /tmp (RAM).
     */
    {
        struct timespec t = { 0, 0 };   /* absolute time in the past: don't wait */
        int stale = 0;

        while (mq_timedreceive(q, (char *) buf, size, NULL, &t) >= 0) stale++;
        if (stale) printf("snapshot: %d stale messages on %s dropped\n", stale, AVD_QUEUE);
    }
    while (running) {
        struct timespec t;
        ssize_t n;

        clock_gettime(CLOCK_REALTIME, &t);
        t.tv_sec += 1;
        n = mq_timedreceive(q, (char *) buf, size, NULL, &t);
        if (n < 0) {
            if (errno != ETIMEDOUT && errno != EINTR) {
                fprintf(stderr, "snapshot: %s: %s\n", AVD_QUEUE, strerror(errno));
                sleep(1);
            }
            continue;
        }
        handle(buf, n);
    }
    free(buf);
    return NULL;
}

/** @brief Start the /ipc_rmm reader (see snapshot.h). */
int snapshot_start(const struct snapshot_cfg *c)
{
    int w, h;

    cfg = *c;
    if (cfg.quality < 1 || cfg.quality > 99) cfg.quality = 80;
    running = 1;
    if (parse_res(cfg.resolution, &w, &h) < 0) {
        fprintf(stderr, "snapshot: invalid resolution \"%s\", using high\n", cfg.resolution);
        cfg.resolution = "high";
    }
    q = queue_open(O_RDONLY);
    if (q == (mqd_t) -1) {
        fprintf(stderr, "snapshot: %s: %s\n", AVD_QUEUE, strerror(errno));
        running = 0;
        return -1;
    }
    if (pthread_create(&th, NULL, ipc_thread, NULL) != 0) {
        mq_close(q);
        q = (mqd_t) -1;
        running = 0;
        return -1;
    }
    DBG("snapshot: listening on %s, default %s q%d osd %d\n", AVD_QUEUE, cfg.resolution, cfg.quality, cfg.osd);
    return 0;
}

/** @brief Stop the /ipc_rmm reader (see snapshot.h). */
void snapshot_stop(void)
{
    if (!running) return;
    running = 0;
    pthread_join(th, NULL);
    mq_close(q);
    q = (mqd_t) -1;
}

/* ------------------------------------------------------------------------ */
/* Client                                                                   */

/** @brief Client: send the request to the running avd and wait for the file (see snapshot.h). */
int snapshot_request(const char *path, const char *res, int quality, int osd, int timeout_ms)
{
    uint8_t m[MSG_MAX];
    char abs[PATH_MAX], opt[64];
    struct timespec t0;
    struct stat sb;
    size_t pl, ol = 0, len;
    mqd_t c;

    if (path[0] == '/') {
        snprintf(abs, sizeof(abs), "%s", path);
    } else {
        if (!getcwd(abs, sizeof(abs))) return -1;
        snprintf(abs + strlen(abs), sizeof(abs) - strlen(abs), "/%s", path);
    }
    pl = strlen(abs) + 1;
    if ((res && *res) || quality > 0 || osd >= 0) {
        snprintf(opt, sizeof(opt), "%s", res ? res : "");
        if (quality > 0) snprintf(opt + strlen(opt), sizeof(opt) - strlen(opt), ",%d", quality);
        if (osd >= 0) snprintf(opt + strlen(opt), sizeof(opt) - strlen(opt), ",%s", osd ? "osd" : "noosd");
        ol = strlen(opt) + 1;
    }
    len = pl + ol;
    if (MSG_HDR + len > sizeof(m)) {
        fprintf(stderr, "avd: path too long\n");
        return -1;
    }
    memset(m, 0, MSG_HDR);
    m[0] = 2;                                   /* to avd */
    m[4] = 8;                                   /* from the app (like ipc_cmd) */
    m[8] = m[10] = AVD_SNAPSHOT & 0xFF;
    m[9] = m[11] = AVD_SNAPSHOT >> 8;
    m[12] = len & 0xFF;
    m[13] = len >> 8;
    memcpy(m + MSG_HDR, abs, pl);
    if (ol) memcpy(m + MSG_HDR + pl, opt, ol);

    unlink(abs);
    c = mq_open(AVD_QUEUE, O_WRONLY | O_NONBLOCK);
    if (c == (mqd_t) -1) {
        fprintf(stderr, "avd: %s: %s (is avd running?)\n", AVD_QUEUE, strerror(errno));
        return -1;
    }
    if (mq_send(c, (const char *) m, MSG_HDR + len, 0) != 0) {
        fprintf(stderr, "avd: %s: %s\n", AVD_QUEUE, strerror(errno));
        mq_close(c);
        return -1;
    }
    mq_close(c);

    clock_gettime(CLOCK_MONOTONIC, &t0);
    while (ms_since(&t0) < timeout_ms) {
        if (stat(abs, &sb) == 0) return 0;
        usleep(10000);
    }
    fprintf(stderr, "avd: no snapshot after %d ms (see the avd log)\n", timeout_ms);
    return -1;
}
