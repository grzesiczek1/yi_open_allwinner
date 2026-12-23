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
 * @file avd.c
 * @brief avd - minimal replacement of the media program of the Yi Allwinner
 * cameras (V831).
 *
 * Captures the sensor through the Allwinner MPP (eyesee-mpp), encodes
 *   - main stream: VIPP0 1920x1080 -> VENC0 H.264/H.265
 *   - sub stream:  VIPP1  640x360  -> VENC1 H.264
 *   - audio:       AI0 16 kHz mono -> AAC (ADTS) or G.711 8 kHz (audio.c)
 * and writes the frames to the fshare buffer (/dev/shm/fshare_frame_buf).
 *
 * Day/night (IR-cut, IR LEDs, Yi day/night ISP tunings) in daynight.c.
 *
 * JPEG snapshots on request via /ipc_rmm (snapshot.c).
 */

#define _GNU_SOURCE
#include <errno.h>
#include <getopt.h>
#include <pthread.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/prctl.h>
#include <sys/stat.h>
#include <unistd.h>

#include <mm_common.h>
#include <mm_comm_venc.h>
#include <mm_comm_rc.h>
#include <mm_comm_aio.h>
#include <mm_comm_aenc.h>
#include <mpi_sys.h>
#include <mpi_vi.h>
#include <mpi_isp.h>
#include <mpi_venc.h>
#include <mpi_videoformat_conversion.h>

#include "fshare.h"
#include "daynight.h"
#include "config.h"
#include "motion.h"
#include "audio.h"
#include "sound.h"
#include "osd.h"
#include "snapshot.h"
#include "ai.h"

/** @brief Default configuration file. */
#define DEFAULT_CONFIG "/tmp/sd/yi-hack/etc/system.json"
/** @brief Version of avd. */
#define AVD_VERSION "0.1"
/** @brief ISP device. */
#define ISP_DEV 0
/** @brief Maximum size of an encoded video frame. */
#define MAX_FRAME (512 * 1024)

/** @brief model_suffix paths. */
static const char *const paths[] = { "/tmp/sd/yi-hack/model_suffix", "/home/yi-hack/model_suffix" };

/** @brief A video stream: VIPP, encoder and the thread that writes its frames to fshare. */
struct vstream {
    const char *name;               /**< "main" or "sub" */
    VI_DEV vipp;                    /**< VIPP (capture channel) */
    VENC_CHN venc;                  /**< encoder channel */
    int width, height, fps, kbps, gop;  /**< size, frame rate, bitrate, key frame interval (frames) */
    unsigned int buf_size, thresh_size;    /**< VBV stream buffer and max frame size (ION memory) */
    PAYLOAD_TYPE_E codec;           /**< PT_H264 or PT_H265 */
    uint16_t ftype;                 /**< FT_MAIN / FT_SUB */
    uint16_t sc;                    /**< stream counter */
    uint64_t pts;                   /**< PTS of the frame being written (CLOCK_MONOTONIC us) */
    uint8_t ps[512];                /**< parameter sets from the encoder (VPS/SPS/PPS) */
    uint32_t ps_len;                /**< length of ps */
    pthread_t th;                   /**< video thread */
    int started;                    /**< encoder started */
};

/** @brief The streams: 0 main, 1 sub. */
static struct vstream vs[2] = {
    { "main", 0, 0, 1920, 1080, 20, 1000, 40, 1024 * 1024, 320 * 1024, PT_H264, FT_MAIN },
    { "sub",  1, 1,  640,  360, 20,  300, 40, 512 * 1024, 128 * 1024, PT_H264, FT_SUB },
};

/**
 * @brief VIPP of the AI detection: the network input size (320x192 has a 16:9 picture of
 * 320x180), scaled by the hardware, no encoder. Created at the start when the detection
 * is on (a VIPP can't be added once the ISP runs); without it ai.c uses the sub stream.
 */
static struct vstream ai_vs = { "ai", 2, -1, 320, 180, 20 };
/** @brief #ai_vs created. */
static int ai_vipp;

/** @brief Set by the signals: exit (SIGINT, SIGTERM), reload the configuration (SIGHUP). */
static volatile sig_atomic_t quit, reload;
/** @brief Debug messages. */
static int debug;
/** @brief Minimum level of the MPP messages printed (log.c), 0 with debug. */
extern int avd_log_level;
/** @brief Audio configuration. */
static struct audio_cfg ac = {
    .mic = 1, .aec = 0, .ans = 0, .ans_mode = 2, .codec = AUDIO_AAC, .mic_gain = 30,
};
/** @brief OSD configuration. */
static struct osd_cfg osd = {
    .enable = 1, .time = 1, .time_format = "%Y/%m/%d %H:%M:%S", .watermark = WM_OFF,
    .time_position = OSD_UPPER_LEFT, .position = OSD_UPPER_RIGHT,
    .text = "", .logo = "", .tz = "",
};
/** @brief Snapshot configuration. */
static struct snapshot_cfg snap = { .resolution = "high", .quality = 80, .osd = 1 };
/** @brief Sound detection configuration. */
static struct sound_cfg snd = { .abnormal = 0, .babycry = 0, .threshold = 50, .interval = 60 };
/** @brief Size of the fshare buffer, 0 = keep the existing buffer, else #FSHARE_DEFAULT_SIZE. */
static uint32_t fshare_size;
/** @brief debug.dump_yuv: file for one NV21 frame, NULL = none. */
static const char *yuv_file;
/** @brief Image mirrored, flipped upside down. */
static int mirror, flip;
/** @brief Day/night configuration. */
static struct daynight_cfg dn = {
    .mode = DN_AUTO, .lv_night = 300, .lv_day = 700, .delay = 5, .ir_led = 100, .ir_dim_lv = 0, .isp_dev = ISP_DEV,
};

/** @brief Debug message on stderr. */
#define DBG(...) do { if (debug) fprintf(stderr, __VA_ARGS__); } while (0)

/**
 * @brief SIGINT, SIGTERM: exit.
 * @param sig signal
 */
static void on_signal(int sig)
{
    quit = 1;
}

/**
 * @brief SIGHUP: system.json changed (dispatcher after a Yi message, or an edit).
 * @param sig signal
 */
static void on_hup(int sig)
{
    reload = 1;
}

/* ------------------------------------------------------------------------ */
/* NAL helpers                                                              */

/**
 * @brief Offset of the next start code 00 00 00 01 at or after from.
 * @param p    data
 * @param from start offset
 * @param len  length of the data
 * @return offset of the start code, len if none
 */
static uint32_t next_sc(const uint8_t *p, uint32_t from, uint32_t len)
{
    uint32_t i;

    for (i = from; i + 4 <= len; i++) {
        if (p[i] == 0 && p[i + 1] == 0 && p[i + 2] == 0 && p[i + 3] == 1) return i;
    }
    return len;
}

/**
 * @brief NAL unit type (H.264 or H.265 header).
 * @param s   stream (codec)
 * @param nal NAL with its 4 byte start code
 * @return the NAL type
 */
static int nal_type(const struct vstream *s, const uint8_t *nal)
{
    return (s->codec == PT_H265) ? ((nal[4] >> 1) & 0x3F) : (nal[4] & 0x1F);
}

/**
 * @brief Map a NAL type to the fshare frame type bits of a parameter set.
 * @param s stream (codec)
 * @param t NAL type
 * @return FT_VPS, FT_SPS or FT_PPS; 0 if it's not a parameter set
 */
static uint16_t ps_type(const struct vstream *s, int t)
{
    if (s->codec == PT_H265) {
        if (t == 32) return FT_VPS;
        if (t == 33) return FT_SPS;
        if (t == 34) return FT_PPS;
    } else {
        if (t == 7) return FT_SPS;
        if (t == 8) return FT_PPS;
    }
    return 0;
}

/**
 * @brief Key slice (IDR/IRAP) NAL type.
 * @param s stream (codec)
 * @param t NAL type
 * @return 1 if t is a key slice, else 0
 */
static int is_key_slice(const struct vstream *s, int t)
{
    return (s->codec == PT_H265) ? (t >= 16 && t <= 21) : (t == 5);
}

/**
 * @brief Does the encoded frame contain a key slice (IDR)?
 * @param s   stream (codec)
 * @param buf encoded frame
 * @param len length of the frame
 * @return 1 if the encoded frame contains a key slice (IDR), else 0
 */
static int frame_is_key(const struct vstream *s, const uint8_t *buf, uint32_t len)
{
    uint32_t p;

    for (p = next_sc(buf, 0, len); p + 4 < len; p = next_sc(buf, p + 4, len))
        if (is_key_slice(s, nal_type(s, buf + p))) return 1;
    return 0;
}

/**
 * @brief Write one parameter set NAL; the SPS gets the info prefix.
 * @param s   stream
 * @param pt  FT_VPS, FT_SPS or FT_PPS
 * @param nal NAL with its start code
 * @param len length of the NAL
 */
static void write_ps(struct vstream *s, uint16_t pt, const uint8_t *nal, uint32_t len)
{
    uint16_t type = s->ftype | pt | ((s->codec == PT_H265) ? FT_HEVC : 0);

    if (pt == FT_SPS) {
        uint8_t info[6] = { 1, (uint8_t) s->fps,
                            s->width & 0xFF, s->width >> 8, s->height & 0xFF, s->height >> 8 };
        fshare_write_at(type | FT_INFO, s->sc++, 0, info, sizeof(info), nal, len, s->pts);
    } else {
        fshare_write_at(type, s->sc++, 0, nal, len, NULL, 0, s->pts);
    }
}

/**
 * @brief Write all the parameter sets contained in buf.
 * @param s   stream
 * @param buf NAL units with start codes
 * @param len length of buf
 * @return number of parameter sets written
 */
static int write_ps_list(struct vstream *s, const uint8_t *buf, uint32_t len)
{
    uint32_t pos = next_sc(buf, 0, len), end;
    int n = 0;

    while (pos < len) {
        uint16_t pt;

        end = next_sc(buf, pos + 4, len);
        if (end - pos > 4 && (pt = ps_type(s, nal_type(s, buf + pos)))) {
            write_ps(s, pt, buf + pos, end - pos);
            n++;
        }
        pos = end;
    }
    return n;
}

/**
 * @brief Split an encoded frame: parameter sets as separate fshare frames, then the slices.
 *
 * A key frame without parameter sets gets the ones from the encoder header.
 *
 * @param s   stream
 * @param buf encoded frame
 * @param len length of the frame
 */
static void write_video_frame(struct vstream *s, const uint8_t *buf, uint32_t len)
{
    uint32_t pos = next_sc(buf, 0, len), end;
    int have_ps = 0, t, key;
    uint16_t type;

    if (pos >= len) return;

    /* Leading parameter sets (if the encoder puts them in the stream) */
    while (pos < len) {
        uint16_t pt = ps_type(s, nal_type(s, buf + pos));
        if (!pt) break;
        end = next_sc(buf, pos + 4, len);
        write_ps(s, pt, buf + pos, end - pos);
        have_ps = 1;
        pos = end;
    }
    if (pos >= len) return;

    /* First slice NAL (skip SEI/AUD) decides the frame type */
    {
        uint32_t p = pos;
        t = nal_type(s, buf + p);
        while ((s->codec == PT_H264 && (t == 6 || t == 9)) ||
               (s->codec == PT_H265 && (t == 35 || t == 39 || t == 40))) {
            p = next_sc(buf, p + 4, len);
            if (p >= len) break;
            t = nal_type(s, buf + p);
        }
    }
    key = is_key_slice(s, t);

    /* Key frame without parameter sets: send the ones from the encoder header */
    if (key && !have_ps && s->ps_len) write_ps_list(s, s->ps, s->ps_len);

    type = s->ftype | (key ? FT_IDR : 0) | ((s->codec == PT_H265) ? FT_HEVC : 0);
    fshare_write_at(type, s->sc++, 0, buf + pos, len - pos, NULL, 0, s->pts);
}

/* ------------------------------------------------------------------------ */
/* Video                                                                    */

/**
 * @brief Thread of a stream: encoded frames to fshare (and, for the sub stream, to the encoder motion detection).
 * @param arg the struct vstream
 * @return NULL
 */
static void *video_thread(void *arg)
{
    struct vstream *s = arg;
    VENC_STREAM_S st;
    VENC_PACK_S pack;
    uint8_t *buf = malloc(MAX_FRAME);
    char tname[16];

    snprintf(tname, sizeof(tname), "venc_%s", s->name);
    prctl(PR_SET_NAME, tname);
    if (!buf) return NULL;

    while (!quit) {
        uint32_t len;

        memset(&st, 0, sizeof(st));
        st.mPackCount = 1;
        st.mpPack = &pack;
        if (AW_MPI_VENC_GetStream(s->venc, &st, 1000) != SUCCESS) continue;

        len = pack.mLen0 + pack.mLen1;
        if (len > 0 && len <= MAX_FRAME) {
            memcpy(buf, pack.mpAddr0, pack.mLen0);
            if (pack.mLen1) memcpy(buf + pack.mLen0, pack.mpAddr1, pack.mLen1);
            s->pts = pack.mPTS;         /* capture time, CLOCK_MONOTONIC us */
            write_video_frame(s, buf, len);
            /* motion detection, encoder method: MB info of the frame just encoded */
            if (s->ftype == FT_SUB) motion_encoder_frame(frame_is_key(s, buf, len));
        } else if (len > MAX_FRAME) {
            fprintf(stderr, "avd: %s frame too big (%u), dropped\n", s->name, len);
        }
        AW_MPI_VENC_ReleaseStream(s->venc, &st);
    }
    free(buf);
    return NULL;
}

/** @brief Ask the sensor driver for its companding WDR mode (the Yi tuning of the y623 is wdr=2). */
static int cfg_wdr;

/**
 * @brief Create and enable the VIPP of a stream (NV21, 3 buffers).
 * @param s stream
 * @return 0, or -1 on errors
 */
static int vipp_start(struct vstream *s)
{
    VI_ATTR_S a;

    memset(&a, 0, sizeof(a));
    a.type = V4L2_BUF_TYPE_VIDEO_CAPTURE_MPLANE;
    a.memtype = V4L2_MEMORY_MMAP;
    a.format.pixelformat = map_PIXEL_FORMAT_E_to_V4L2_PIX_FMT(MM_PIXEL_FORMAT_YVU_SEMIPLANAR_420);
    a.format.field = V4L2_FIELD_NONE;
    a.format.width = s->width;
    a.format.height = s->height;
    a.fps = s->fps;
    a.use_current_win = (s->vipp == 0) ? 0 : 1;
    a.nbufs = 3;                                   /* ION memory is scarce (64 MB RAM) */
    a.nplanes = 2;
    a.wdr_mode = cfg_wdr ? 2 : 0;                  /* ISP_COMANDING_MODE: the kernel falls back to normal */

    /* without its device (vincN disabled in the device tree) CreateVipp fails and cleans up */
    if (AW_MPI_VI_CreateVipp(s->vipp) != SUCCESS) return -1;
    if (AW_MPI_VI_SetVippAttr(s->vipp, &a) != SUCCESS || AW_MPI_VI_EnableVipp(s->vipp) != SUCCESS) {
        AW_MPI_VI_DestoryVipp(s->vipp);
        return -1;
    }
    return 0;
}

/**
 * @brief Start the encoder of a stream (CBR) bound to virtual channel 0 of its VIPP, and its thread.
 *
 * Keeps the parameter sets of the encoder header for the key frames without them.
 *
 * @param s stream
 * @return 0, or non zero on errors
 */
static int venc_start(struct vstream *s)
{
    VENC_CHN_ATTR_S a;
    VENC_FRAME_RATE_S fr;
    VencHeaderData h;
    MPP_CHN_S vi = { MOD_ID_VIU, s->vipp, 0 };
    MPP_CHN_S ve = { MOD_ID_VENC, 0, s->venc };

    if (AW_MPI_VI_CreateVirChn(s->vipp, 0, NULL) != SUCCESS) return -1;

    memset(&a, 0, sizeof(a));
    a.VeAttr.Type = s->codec;
    a.VeAttr.MaxKeyInterval = s->gop;
    a.VeAttr.SrcPicWidth = s->width;
    a.VeAttr.SrcPicHeight = s->height;
    a.VeAttr.Field = VIDEO_FIELD_FRAME;
    a.VeAttr.PixelFormat = MM_PIXEL_FORMAT_YVU_SEMIPLANAR_420;
    if (s->codec == PT_H265) {
        a.VeAttr.AttrH265e.mProfile = 0;
        a.VeAttr.AttrH265e.mbByFrame = TRUE;
        a.VeAttr.AttrH265e.mPicWidth = s->width;
        a.VeAttr.AttrH265e.mPicHeight = s->height;
        a.VeAttr.AttrH265e.mLevel = H265_LEVEL_41;
        a.VeAttr.AttrH265e.mbPIntraEnable = TRUE;
        a.VeAttr.AttrH265e.mBufSize = s->buf_size;
        a.VeAttr.AttrH265e.mThreshSize = s->thresh_size;
        a.RcAttr.mRcMode = VENC_RC_MODE_H265CBR;
        a.RcAttr.mAttrH265Cbr.mBitRate = s->kbps * 1024;
        a.RcAttr.mAttrH265Cbr.mMaxQp = 51;
        a.RcAttr.mAttrH265Cbr.mMinQp = 10;
    } else {
        a.VeAttr.AttrH264e.Profile = 1;             /* main */
        a.VeAttr.AttrH264e.bByFrame = TRUE;
        a.VeAttr.AttrH264e.PicWidth = s->width;
        a.VeAttr.AttrH264e.PicHeight = s->height;
        a.VeAttr.AttrH264e.mLevel = (s->width > 1280) ? H264_LEVEL_4 : H264_LEVEL_31;
        a.VeAttr.AttrH264e.mbPIntraEnable = TRUE;
        a.VeAttr.AttrH264e.BufSize = s->buf_size;
        a.VeAttr.AttrH264e.mThreshSize = s->thresh_size;
        a.RcAttr.mRcMode = VENC_RC_MODE_H264CBR;
        a.RcAttr.mAttrH264Cbr.mBitRate = s->kbps * 1024;
        a.RcAttr.mAttrH264Cbr.mMaxQp = 51;
        a.RcAttr.mAttrH264Cbr.mMinQp = 10;
    }
    if (AW_MPI_VENC_CreateChn(s->venc, &a) != SUCCESS) return -1;

    fr.SrcFrmRate = s->fps;
    fr.DstFrmRate = s->fps;
    AW_MPI_VENC_SetFrameRate(s->venc, &fr);

    memset(&h, 0, sizeof(h));
    if (s->codec == PT_H265) AW_MPI_VENC_GetH265SpsPpsInfo(s->venc, &h);
    else AW_MPI_VENC_GetH264SpsPpsInfo(s->venc, &h);
    if (h.nLength && h.nLength <= sizeof(s->ps)) {
        memcpy(s->ps, h.pBuffer, h.nLength);
        s->ps_len = h.nLength;
    }
    DBG("avd: %s header %u bytes\n", s->name, s->ps_len);

    if (AW_MPI_SYS_Bind(&vi, &ve) != SUCCESS) return -1;
    if (AW_MPI_VI_EnableVirChn(s->vipp, 0) != SUCCESS) return -1;
    if (AW_MPI_VENC_StartRecvPic(s->venc) != SUCCESS) return -1;
    s->started = 1;
    return pthread_create(&s->th, NULL, video_thread, s);
}

/**
 * @brief Stop the encoder of a stream (joins its thread: set quit first) and its virtual channel.
 * @param s stream
 */
static void venc_stop(struct vstream *s)
{
    if (!s->started) return;
    pthread_join(s->th, NULL);
    AW_MPI_VENC_StopRecvPic(s->venc);
    AW_MPI_VI_DisableVirChn(s->vipp, 0);
    AW_MPI_VENC_ResetChn(s->venc);
    AW_MPI_VENC_DestroyChn(s->venc);
    AW_MPI_VI_DestoryVirChn(s->vipp, 0);
    s->started = 0;
}

/**
 * @brief Key frame now on a stream (AVD_IDR of /ipc_rmm, from record: the files
 *        of the recordings start at second 00 of the minute).
 * @param stream 0 main, 1 sub
 */
static void request_idr(int stream)
{
    if (stream < 0 || stream > 1 || !vs[stream].started) return;
    if (AW_MPI_VENC_RequestIDR(vs[stream].venc, TRUE) != SUCCESS)
        fprintf(stderr, "avd: key frame request of the %s stream failed\n", vs[stream].name);
    else if (debug)
        fprintf(stderr, "avd: key frame requested on the %s stream\n", vs[stream].name);
}

/**
 * @brief Debug: save one NV21 frame of the sub VIPP and print the Y statistics.
 *
 * Virtual channel 2 (1 is used by motion.c): before the start of ai.c, which uses it.
 *
 * @param path file
 */
static void dump_yuv(const char *path)
{
    VIDEO_FRAME_INFO_S f;
    VI_DEV dev = vs[1].vipp;
    FILE *fp;

    if (AW_MPI_VI_CreateVirChn(dev, 2, NULL) != SUCCESS || AW_MPI_VI_EnableVirChn(dev, 2) != SUCCESS) {
        fprintf(stderr, "avd: dump_yuv: can't open vipp %d chn 2\n", dev);
        return;
    }
    if (AW_MPI_VI_GetFrame(dev, 2, &f, 3000) == SUCCESS) {
        unsigned int w = f.VFrame.mWidth, h = f.VFrame.mHeight, i;
        unsigned char *y = f.VFrame.mpVirAddr[0];
        unsigned long long sum = 0, sq = 0;
        for (i = 0; i < w * h; i++) { sum += y[i]; sq += y[i] * y[i]; }
        printf("avd: yuv %ux%u stride %u exp %u, Y mean %llu var %llu\n", w, h, f.VFrame.mStride[0],
               f.VFrame.mExposureTime, sum / (w * h), sq / (w * h) - (sum / (w * h)) * (sum / (w * h)));
        if ((fp = fopen(path, "wb"))) {
            fwrite(f.VFrame.mpVirAddr[0], 1, w * h, fp);
            fwrite(f.VFrame.mpVirAddr[1], 1, w * h / 2, fp);
            fclose(fp);
        }
        AW_MPI_VI_ReleaseFrame(dev, 2, &f);
    } else {
        fprintf(stderr, "avd: dump_yuv: no frame\n");
    }
    AW_MPI_VI_DisableVirChn(dev, 2);
    AW_MPI_VI_DestoryVirChn(dev, 2);
    fflush(stdout);
}

/* ------------------------------------------------------------------------ */

/** @brief Configuration file: the options of avd that are not in a module configuration (see system.json). */
static int cfg_codec, cfg_fps = 20, cfg_gop = 40, cfg_fshare_size, cfg_debug;
/** @brief debug.dump_yuv, "" = none. */
static char *cfg_dump_yuv = "";
/** @brief video.codec: 0 H.264, 1 H.265. */
static const char *const codec_names[] = { "h264", "h265", NULL };
/** @brief audio.codec: AUDIO_AAC... */
static const char *const audio_codec_names[] = { "aac", "alaw", "ulaw", NULL };
/** @brief daynight.mode: DN_AUTO, DN_DAY, DN_NIGHT. */
static const char *const dn_names[] = { "auto", "day", "night", NULL };
/** @brief detect.motion.sensitivity: MOTION_LOW... */
static const char *const sens_names[] = { "low", "medium", "high", NULL };
/** @brief detect.motion.method: MOTION_ENCODER... */
static const char *const md_method_names[] = { "encoder", "software", NULL };
/** @brief osd.watermark: WM_OFF... */
static const char *const wm_names[] = { "off", "text", "image", NULL };
/** @brief osd.time_position, osd.position: OSD_UPPER_LEFT... */
static const char *const pos_names[] = { "upper-left", "upper-right", "lower-right", "lower-left", NULL };
/** @brief Motion detection (and tracking) configuration. */
static struct motion_cfg md = {
    .enable = 1, .method = MOTION_SOFTWARE, .sensitivity = MOTION_MEDIUM, .hold = 10, .chn = 1,
    .track = { .enable = 0, .ret = 30 },
};
/** @brief AI detection (NPU): sub VIPP channel 2, shared with debug.dump_yuv (done before the start). */
static struct ai_cfg ai = { .fps = 5, .chn = 2 };
/** @brief camera.power of dispatcher: 0 = camera switched off (lens covered by the PTZ, privacy). */
static int cfg_power = 1;

/** @brief Configuration file: every option of avd (see system.json). */
static const struct cfg_item cfg_items[] = {
    { "video.codec", CFG_ENUM, &cfg_codec, 0, 0, codec_names, "codec of both streams (main and sub)" },
    { "video.main_kbps", CFG_INT, &vs[0].kbps, 100, 8000, NULL, "main stream bitrate" },
    { "video.sub_kbps", CFG_INT, &vs[1].kbps, 50, 4000, NULL, "sub stream bitrate" },
    { "video.fps", CFG_INT, &cfg_fps, 1, 30, NULL, "frame rate" },
    { "video.gop", CFG_INT, &cfg_gop, 1, 600, NULL, "key frame interval in frames" },
    { "video.mirror", CFG_BOOL, &mirror, 0, 0, NULL, "mirror the image" },
    { "video.flip", CFG_BOOL, &flip, 0, 0, NULL, "flip the image upside down" },
    { "video.wdr", CFG_BOOL, &cfg_wdr, 0, 0, NULL, "companding WDR mode of the sensor, if the driver has it (restart of avd)" },
    { "audio.enable", CFG_BOOL, &ac.mic, 0, 0, NULL, "microphone: AAC audio in fshare" },
    { "audio.aec", CFG_BOOL, &ac.aec, 0, 0, NULL, "echo cancellation of the speaker sound (CPU!)" },
    { "audio.ans", CFG_BOOL, &ac.ans, 0, 0, NULL, "noise suppression" },
    { "audio.mic_gain", CFG_INT, &ac.mic_gain, 0, 31, NULL, "microphone gain of the codec, 0-31" },
    { "audio.ans_mode", CFG_INT, &ac.ans_mode, 0, 3, NULL, "noise suppression strength" },
    { "audio.codec", CFG_ENUM, &ac.codec, 0, 0, audio_codec_names, "microphone codec in fshare: aac, alaw or ulaw (G.711 8 kHz)" },
    { "daynight.mode", CFG_ENUM, &dn.mode, 0, 0, dn_names, "auto, day or night" },
    { "daynight.lv_night", CFG_INT, &dn.lv_night, 0, 100000, NULL, "auto: night when the ISP LV stays below" },
    { "daynight.lv_day", CFG_INT, &dn.lv_day, 0, 100000, NULL, "auto: day when the ISP LV stays above" },
    { "daynight.delay", CFG_INT, &dn.delay, 1, 3600, NULL, "auto: seconds beyond the threshold" },
    { "daynight.ir_led", CFG_INT, &dn.ir_led, 0, 100, NULL, "IR LEDs power at night, 0 = off" },
    { "daynight.ir_dim_lv", CFG_INT, &dn.ir_dim_lv, 0, 100000, NULL, "auto: dim the IR LEDs while the LV stays at or above (day when off), 0 = fixed power" },
    { "daynight.ircut_invert", CFG_BOOL, &dn.ircut_invert, 0, 0, NULL, "swap the IR-cut directions" },
    { "detect.motion.enable", CFG_BOOL, &md.enable, 0, 0, NULL, "motion detection" },
    { "detect.motion.method", CFG_ENUM, &md.method, 0, 0, md_method_names, "software (default) or encoder (MB info of the video engine)" },
    { "detect.motion.sensitivity", CFG_ENUM, &md.sensitivity, 0, 0, sens_names, "low, medium or high" },
    { "detect.motion.hold", CFG_INT, &md.hold, 1, 600, NULL, "seconds without motion or AI detection before the stop event (motion and AI)" },
    { "detect.tracking.enable", CFG_BOOL, &md.track.enable, 0, 0, NULL, "PTZ: turn the camera towards the motion (needs detect.motion.enable)" },
    { "detect.tracking.return", CFG_INT, &md.track.ret, 0, 3600, NULL, "PTZ: seconds without motion before going back, 0 = stay" },
    { "camera.power", CFG_BOOL, &cfg_power, 0, 0, NULL, "", 1 },
    { "detect.ai.person", CFG_BOOL, &ai.person, 0, 0, NULL, "", 1 },
    { "detect.ai.animal", CFG_BOOL, &ai.animal, 0, 0, NULL, "", 1 },
    { "detect.ai.vehicle", CFG_BOOL, &ai.vehicle, 0, 0, NULL, "", 1 },
    { "detect.ai.face", CFG_BOOL, &ai.face, 0, 0, NULL, "", 1 },
    { "detect.ai.fps", CFG_INT, &ai.fps, 1, 30, NULL, "AI detection on the NPU (people, animals, vehicles: detect.ai.person/animal/vehicle): frames analysed per second" },
    { "detect.sound.abnormal", CFG_BOOL, &snd.abnormal, 0, 0, NULL, "abnormal (loud) sound detection" },
    { "detect.sound.babycry", CFG_BOOL, &snd.babycry, 0, 0, NULL, "baby crying detection" },
    { "detect.sound.threshold", CFG_INT, &snd.threshold, 30, 90, NULL, "abnormal sound level in dB (full scale = 94 dB); baby crying: relative to the room noise" },
    { "detect.sound.interval", CFG_INT, &snd.interval, 0, 3600, NULL, "minimum seconds between two events of the same kind" },
    { "osd.enable", CFG_BOOL, &osd.enable, 0, 0, NULL, "OSD on the video" },
    { "osd.time", CFG_BOOL, &osd.time, 0, 0, NULL, "date and time" },
    { "osd.time_position", CFG_ENUM, &osd.time_position, 0, 0, pos_names, "corner of the date and time: upper-left, upper-right, lower-right or lower-left" },
    { "osd.time_format", CFG_STRING, &osd.time_format, 0, 0, NULL, "strftime format of the date and time" },
    { "osd.watermark", CFG_ENUM, &osd.watermark, 0, 0, wm_names, "watermark: off, text (osd.text) or image (osd.logo)" },
    { "osd.position", CFG_ENUM, &osd.position, 0, 0, pos_names, "corner of the watermark: upper-left, upper-right, lower-right or lower-left (not the one of the time)" },
    { "osd.text", CFG_STRING, &osd.text, 0, 0, NULL, "watermark text (Latin-1 characters)" },
    { "osd.logo", CFG_STRING, &osd.logo, 0, 0, NULL, "watermark image: PNG or BMP 32 bit with alpha, BMP 24 bit (magenta = transparent), at most 640x320" },
    { "osd.timezone", CFG_STRING, &osd.tz, 0, 0, NULL, "POSIX TZ of the OSD only, empty = the process's ($TZ)" },
    { "snapshot.resolution", CFG_STRING, &snap.resolution, 0, 0, NULL, "default size of the JPEG snapshots: high (main stream), low (sub stream) or WxH" },
    { "snapshot.quality", CFG_INT, &snap.quality, 1, 99, NULL, "default JPEG quality" },
    { "snapshot.osd", CFG_BOOL, &snap.osd, 0, 0, NULL, "default: OSD (date and time, watermark) also on the snapshots" },
    { "fshare.size", CFG_INT, &cfg_fshare_size, 0, 16 * 1024 * 1024, NULL, "buffer size" },
    { "debug.log", CFG_BOOL, &cfg_debug, 0, 0, NULL, "debug messages" },
    { "debug.dump_yuv", CFG_STRING, &cfg_dump_yuv, 0, 0, NULL, "save one NV21 frame of the sub stream" },
};
/** @brief Number of configuration items. */
#define CFG_N ((int) (sizeof(cfg_items) / sizeof(cfg_items[0])))

/** @brief Model of the camera (model_suffix: y291ga, h52ga, ...), "" = unknown. */
static char model[32];

/**
 * @brief Read the model of the camera and set the defaults that depend on it.
 *
 * Model of the camera (model_suffix: y291ga, h52ga, ...), and the
 * defaults that depend on it:
 * - ISP tuning: YI_ISP_DIR for libisp, the folder of day.bin / night.bin.
 * The settings that depend on the model (IR-cut polarity, WDR, noise
 * suppression, ...) are in system_defaults.json of each model.
 */
static void model_defaults(void)
{
    FILE *f;
    size_t i;

    for (i = 0; i < sizeof(paths) / sizeof(paths[0]) && !model[0]; i++) {
        if ((f = fopen(paths[i], "r"))) {
            if (fgets(model, sizeof(model), f)) model[strcspn(model, " \r\n")] = 0;
            fclose(f);
        }
    }
    setenv("YI_ISP_DIR", "/tmp/sd/yi-hack/etc/isp", 0);
}

/**
 * @brief Print the usage on stderr.
 * @param prog program name
 */
static void usage(const char *prog)
{
    fprintf(stderr,
        "avd " AVD_VERSION " - minimal media server for Yi Allwinner cameras\n\n"
        "usage: %s [-c FILE] [-d] [-p] [-h]\n"
        "       %s -s FILE [-r RES] [-q QUALITY] [-o on|off]\n"
        "  -c, --config FILE   configuration file (default " DEFAULT_CONFIG ")\n"
        "  -d, --debug         debug messages (as \"debug.log\": true)\n"
        "  -p, --print-config  print the configuration (the defaults merged with FILE) and exit\n"
        "  -h, --help          this help\n"
        "  -s, --snapshot FILE ask the running avd for a JPEG snapshot and wait for it\n"
        "  -r, --resolution RES  snapshot size: high, low or WxH (default snapshot.resolution)\n"
        "  -q, --quality Q     snapshot JPEG quality 1..99 (default snapshot.quality)\n"
        "  -o, --osd on|off    snapshot with or without the OSD (default snapshot.osd)\n\n"
        "All the options are in the JSON configuration file: if it is missing the\n"
        "defaults are used, \"avd -p\" prints a complete example.\n",
        prog, prog);
}

/**
 * @brief Values of the configuration before a reload, to find what changed (or restore it).
 *
 * Reload of the configuration file (SIGHUP): see config_reload().
 */
struct cfg_saved {
    struct motion_cfg md;           /**< motion detection and tracking */
    struct daynight_cfg dn;         /**< day/night */
    struct sound_cfg snd;           /**< sound detection */
    struct osd_cfg osd;             /**< OSD */
    struct audio_cfg ac;            /**< audio */
    struct snapshot_cfg snap;       /**< snapshots */
    struct ai_cfg ai;               /**< AI detection */
    int mirror, flip, codec, fps, gop, kbps[2], fshare, debug, power;  /**< the other options */
};

/**
 * @brief Save the current configuration.
 * @param c receives the values
 */
static void cfg_save(struct cfg_saved *c)
{
    c->md = md;
    c->dn = dn;
    c->snd = snd;
    c->osd = osd;
    c->ac = ac;
    c->snap = snap;
    c->ai = ai;
    c->mirror = mirror;
    c->flip = flip;
    c->codec = cfg_codec;
    c->fps = cfg_fps;
    c->gop = cfg_gop;
    c->kbps[0] = vs[0].kbps;
    c->kbps[1] = vs[1].kbps;
    c->fshare = cfg_fshare_size;
    c->debug = cfg_debug;
    c->power = cfg_power;
}

/**
 * @brief Restore a configuration saved with cfg_save().
 * @param c saved values
 */
static void cfg_restore(const struct cfg_saved *c)
{
    md = c->md;
    dn = c->dn;
    snd = c->snd;
    osd = c->osd;
    ac = c->ac;
    snap = c->snap;
    ai = c->ai;
    mirror = c->mirror;
    flip = c->flip;
    cfg_codec = c->codec;
    cfg_fps = c->fps;
    cfg_gop = c->gop;
    vs[0].kbps = c->kbps[0];
    vs[1].kbps = c->kbps[1];
    cfg_fshare_size = c->fshare;
    cfg_debug = c->debug;
    cfg_power = c->power;
}

/**
 * @brief osd.logo replaced by a new file with the same name (upload of the web interface).
 *
 * Compares mtime, size and inode with the previous call.
 *
 * @return 1 if the file changed since the previous call, else 0
 */
static int logo_changed(void)
{
    static struct stat last;
    struct stat st;
    int changed;

    memset(&st, 0, sizeof(st));
    if (osd.watermark == WM_IMAGE && osd.logo && *osd.logo) stat(osd.logo, &st);
    changed = st.st_mtime != last.st_mtime || st.st_size != last.st_size || st.st_ino != last.st_ino;
    last = st;
    return changed;
}

/**
 * @brief Compare two strings (NULL = "").
 * @param a string
 * @param b string
 * @return 1 if they differ, else 0
 */
static int str_changed(const char *a, const char *b)
{
    return strcmp(a ? a : "", b ? b : "") != 0;
}

/*
 * Camera switched off (camera.power false, dispatcher: ipc_cmd -t off, MQTT
 * switch_off, power schedules): the PTZ covers the lens. The camera stays in day
 * mode (dark image: in auto it would turn on the IR LEDs), motion, AI and sound
 * detection are off, nothing goes to fshare (no RTSP, no recordings) and there
 * are no snapshots. The pipeline keeps running: the image is back at once.
 * The modules get the configuration as it applies now (run_*()).
 */

/** @brief Day/night as it applies now: day mode with the camera switched off. */
static struct daynight_cfg run_dn(void)
{
    struct daynight_cfg c = dn;

    if (!cfg_power) c.mode = DN_DAY;
    return c;
}

/** @brief Motion detection (and tracking) as it applies now: off with the camera switched off. */
static struct motion_cfg run_md(void)
{
    struct motion_cfg c = md;

    if (!cfg_power) c.enable = 0;
    return c;
}

/** @brief AI detection as it applies now: off with the camera switched off. */
static struct ai_cfg run_ai(void)
{
    struct ai_cfg c = ai;

    if (!cfg_power) c.person = c.animal = c.vehicle = c.face = 0;
    return c;
}

/** @brief Sound detection as it applies now: off with the camera switched off. */
static struct sound_cfg run_snd(void)
{
    struct sound_cfg c = snd;

    if (!cfg_power) c.abnormal = c.babycry = 0;
    return c;
}

/** @brief Snapshot callback: 1 with the camera switched off. */
static int camera_off(void)
{
    return !cfg_power;
}

/** @brief Drain thread of #ai_vs running (the AI detection is off). */
static volatile int draining;
/** @brief Drain thread. */
static pthread_t drain_th;

/**
 * @brief Thread: takes and releases the frames of #ai_vs while the AI detection is off.
 * @param arg unused
 * @return NULL
 */
static void *drain_thread(void *arg)
{
    VIDEO_FRAME_INFO_S f;

    (void) arg;
    prctl(PR_SET_NAME, "avd_ai_drain");
    while (draining && !quit)
        if (AW_MPI_VI_GetFrame(ai_vs.vipp, 0, &f, 500) == SUCCESS) AW_MPI_VI_ReleaseFrame(ai_vs.vipp, 0, &f);
    return NULL;
}

/**
 * @brief Drain of #ai_vs on or off.
 *
 * The VIPP of the AI stays enabled when the detection stops (setting off or
 * camera switched off; a VIPP can't be added again once the ISP runs): without a
 * virtual channel the MPP logs "No Virvi Component, drop this one yuv data" for
 * every frame (20 a second in /tmp/avd.log). The drain keeps a channel and
 * releases the frames.
 *
 * @param on 1 = start (if #ai_vs exists), 0 = stop
 */
static void ai_drain(int on)
{
    if (on && ai_vipp && !draining) {
        if (AW_MPI_VI_CreateVirChn(ai_vs.vipp, 0, NULL) != SUCCESS) return;
        if (AW_MPI_VI_EnableVirChn(ai_vs.vipp, 0) != SUCCESS) {
            AW_MPI_VI_DestoryVirChn(ai_vs.vipp, 0);
            return;
        }
        draining = 1;
        if (pthread_create(&drain_th, NULL, drain_thread, NULL) != 0) {
            draining = 0;
            AW_MPI_VI_DisableVirChn(ai_vs.vipp, 0);
            AW_MPI_VI_DestoryVirChn(ai_vs.vipp, 0);
        }
    } else if (!on && draining) {
        draining = 0;
        pthread_join(drain_th, NULL);
        AW_MPI_VI_DisableVirChn(ai_vs.vipp, 0);
        AW_MPI_VI_DestoryVirChn(ai_vs.vipp, 0);
    }
}

/** @brief Start the AI detection as it applies now (run_ai()); when off, the drain of its VIPP. */
static void ai_run_start(void)
{
    struct ai_cfg c = run_ai();
    int r;

    ai_drain(0);
    r = ai_start(&c);
    if (r < 0) fprintf(stderr, "avd: AI detection start failed\n");
    if (r < 0 || !(c.person || c.animal || c.vehicle)) ai_drain(1);
}

/**
 * @brief Reload of the configuration file (SIGHUP).
 *
 * The modules whose options changed are restarted; the options of the
 * video/audio pipeline are applied at the next start. Keys removed from the
 * file keep their current value. With errors in the file nothing changes.
 *
 * @param path configuration file
 */
static void config_reload(const char *path)
{
    struct cfg_saved old;
    struct daynight_cfg dn_run;
    struct motion_cfg md_run;
    struct sound_cfg snd_run;
    int dn_changed, md_changed, flip_changed, logo_new, power_changed;

    cfg_save(&old);
    if (config_load(path, cfg_items, CFG_N) < 0) {
        fprintf(stderr, "avd: reload: invalid %s, nothing changed\n", path);
        cfg_restore(&old);
        return;
    }
    printf("avd: reload of %s\n", path);
    if (cfg_debug != old.debug) {
        debug = cfg_debug;
        avd_log_level = debug ? 0 : avd_log_level;
    }
    power_changed = cfg_power != old.power;
    if (power_changed) {
        printf("avd: camera switched %s\n", cfg_power ? "on" : "off (day mode, no detection, no video/audio)");
        fshare_pause(!cfg_power);
    }
    flip_changed = mirror != old.mirror || flip != old.flip;
    if (flip_changed) {
        printf("avd: mirror %d, flip %d\n", mirror, flip);
        AW_MPI_VI_SetVippMirror(vs[0].vipp, mirror);
        AW_MPI_VI_SetVippFlip(vs[0].vipp, flip);
    }
    dn_changed = memcmp(&dn, &old.dn, sizeof(dn)) != 0;
    if (dn_changed || power_changed) {
        daynight_stop();
        dn_run = run_dn();
        if (daynight_start(&dn_run) < 0) fprintf(stderr, "avd: day/night start failed\n");
    }
    md.track.invert_x = mirror;
    md.track.invert_y = flip;
    md.debug = debug;
    md_changed = memcmp(&md, &old.md, sizeof(md)) != 0;
    if (md_changed || power_changed) {
        motion_stop();
        md_run = run_md();
        if (motion_start(&md_run) < 0) fprintf(stderr, "avd: motion detection start failed\n");
    }
    ai.hold = md.hold;
    ai.debug = debug;
    if (memcmp(&ai, &old.ai, sizeof(ai)) != 0 || power_changed) {
        ai_stop();
        ai_run_start();
    }
    snd.debug = debug;
    if (memcmp(&snd, &old.snd, sizeof(snd)) != 0 || power_changed) {
        snd_run = run_snd();
        if (ac.sound) sound_start(&snd_run);
        else if (snd.abnormal || snd.babycry)
            fprintf(stderr, "avd: sound detection: needs audio.enable and a restart of avd\n");
    }
    logo_new = logo_changed();
    if (osd.enable != old.osd.enable || osd.time != old.osd.time || osd.time_position != old.osd.time_position ||
        str_changed(osd.time_format, old.osd.time_format) ||
        str_changed(osd.text, old.osd.text) || str_changed(osd.logo, old.osd.logo) || str_changed(osd.tz, old.osd.tz) ||
        osd.watermark != old.osd.watermark || osd.position != old.osd.position || logo_new) {
        osd.debug = debug;
        osd_stop();
        if (osd_start(&osd) < 0) fprintf(stderr, "avd: OSD start failed\n");
    }
    if (str_changed(snap.resolution, old.snap.resolution) || snap.quality != old.snap.quality || snap.osd != old.snap.osd || cfg_debug != old.debug) {
        snap.debug = debug;
        snapshot_stop();
        if (snapshot_start(&snap) < 0) fprintf(stderr, "avd: snapshot start failed\n");
    }
    if (power_changed && cfg_power) {       /* the readers start from a key frame */
        request_idr(0);
        request_idr(1);
    }
    if (cfg_codec != old.codec || cfg_fps != old.fps || cfg_gop != old.gop || vs[0].kbps != old.kbps[0] ||
        vs[1].kbps != old.kbps[1] || cfg_fshare_size != old.fshare || memcmp(&ac, &old.ac, sizeof(ac)))
        printf("avd: video/audio/fshare options: applied at the next start of avd\n");
}

/**
 * @brief Encoder day/night flag (is_night_case of libcedarc), on both encoders.
 * @param is_night 1 night, 0 day
 */
static void venc_daynight(int is_night)
{
    int i, v;

    for (i = 0; i < 2; i++) {
        v = is_night;
        if (vs[i].started) AW_MPI_VENC_SetDayOrNight(vs[i].venc, &v);
    }
}

/**
 * @brief avd: media server, or client of the running avd for a snapshot (-s).
 * @param argc number of arguments
 * @param argv arguments
 * @return 0, or 1 on errors
 */
int main(int argc, char **argv)
{
    static const struct option opts[] = {
        { "config", required_argument, 0, 'c' },
        { "debug", no_argument, 0, 'd' },
        { "print-config", no_argument, 0, 'p' },
        { "help", no_argument, 0, 'h' },
        { "snapshot", required_argument, 0, 's' },
        { "resolution", required_argument, 0, 'r' },
        { "quality", required_argument, 0, 'q' },
        { "osd", required_argument, 0, 'o' },
        { 0, 0, 0, 0 }
    };
    const char *config_file = DEFAULT_CONFIG;
    MPP_SYS_CONF_S sc;
    int c, i, ret = 1, print_only = 0, loaded, snap_q = 0, snap_osd = -1;
    const char *snap_file = NULL, *snap_res = NULL;

    while ((c = getopt_long(argc, argv, "c:dphs:r:q:o:", opts, NULL)) != -1) {
        switch (c) {
        case 'c': config_file = optarg; break;
        case 'd': cfg_debug = 1; break;
        case 'p': print_only = 1; break;
        case 's': snap_file = optarg; break;
        case 'r': snap_res = optarg; break;
        case 'q': snap_q = atoi(optarg); break;
        case 'o': snap_osd = !strcmp(optarg, "on") || !strcmp(optarg, "1") || !strcmp(optarg, "yes"); break;
        default: usage(argv[0]); return (c == 'h') ? 0 : 1;
        }
    }
    if (snap_file) return snapshot_request(snap_file, snap_res, snap_q, snap_osd, 5000) == 0 ? 0 : 1;
    if (optind < argc) {
        fprintf(stderr, "avd: the options are in the configuration file now (%s)\n\n", config_file);
        usage(argv[0]);
        return 1;
    }

    /* defaults that depend on the model (the configuration file wins) */
    model_defaults();

    i = cfg_debug;              /* -d wins over the file */
    loaded = config_load(config_file, cfg_items, CFG_N);
    if (loaded < 0) {
        fprintf(stderr, "avd: invalid configuration file %s\n", config_file);
        return 1;
    }
    cfg_debug |= i;
    config_tz(config_file);     /* $TZ, else system.timezone */
    vs[0].codec = vs[1].codec = cfg_codec ? PT_H265 : PT_H264;
    vs[0].fps = vs[1].fps = cfg_fps;
    vs[0].gop = vs[1].gop = cfg_gop;
    fshare_size = (uint32_t) cfg_fshare_size;     /* 0: the existing buffer, else FSHARE_DEFAULT_SIZE */
    yuv_file = *cfg_dump_yuv ? cfg_dump_yuv : NULL;
    if (cfg_debug) {
        debug = 1;
        avd_log_level = 0;
    }
    if (print_only) {
        config_print(cfg_items, CFG_N);
        return 0;
    }
    signal(SIGINT, on_signal);
    signal(SIGTERM, on_signal);
    signal(SIGHUP, on_hup);
    signal(SIGPIPE, SIG_IGN);
    setvbuf(stdout, NULL, _IOLBF, 0);

    printf("avd %s: %s, main %dx%d %d kbps, sub %dx%d %d kbps, %d fps, audio %s\n", AVD_VERSION,
           vs[0].codec == PT_H265 ? "h265" : "h264", vs[0].width, vs[0].height, vs[0].kbps,
           vs[1].width, vs[1].height, vs[1].kbps, vs[0].fps, ac.mic ? "on" : "off");
    printf("avd: configuration %s%s\n", config_file, loaded ? "" : " missing, defaults used");
    printf("avd: model %s, ircut %s\n", model[0] ? model : "unknown", dn.ircut_invert ? "inverted" : "normal");

    if (fshare_create(fshare_size) < 0) return 1;
    if (!cfg_power) {               /* before the encoders start */
        printf("avd: camera switched off (day mode, no detection, no video/audio)\n");
        fshare_pause(1);
    }

    memset(&sc, 0, sizeof(sc));
    sc.nAlignWidth = 32;
    AW_MPI_SYS_SetConf(&sc);
    if (AW_MPI_SYS_Init() != SUCCESS) {
        fprintf(stderr, "avd: AW_MPI_SYS_Init failed\n");
        goto out_fshare;
    }

    for (i = 0; i < 2; i++) {
        if (vipp_start(&vs[i]) < 0) {
            fprintf(stderr, "avd: vipp %d start failed\n", vs[i].vipp);
            goto out_sys;
        }
    }
    if (ai.person || ai.animal || ai.vehicle) {
        ai_vipp = vipp_start(&ai_vs) == 0;
        if (!ai_vipp) fprintf(stderr, "avd: AI vipp %d start failed, the AI uses the sub stream\n", ai_vs.vipp);
    }
    /* debug: AVD_NO_ISP=1 leaves the ISP without the 3A thread (default registers) */
    if (!getenv("AVD_NO_ISP")) AW_MPI_ISP_Run(ISP_DEV);
    /*
     * The Yi kernel (CONFIG_ENABLE_SENSOR_FLIP_OPTION) sends mirror/flip to the
     * sensor and then restarts CSI, ISP and VIPPs with the Bayer order of the
     * sensor (sensor_flip_option). It has to be done after the start: without
     * this restart the ISP receives only zeros (black image). The V4L2
     * control is applied only when its value changes, so toggle the mirror.
     */
    if (!getenv("AVD_NO_FLIP_RESET")) {
        AW_MPI_VI_SetVippMirror(vs[0].vipp, !mirror);
        AW_MPI_VI_SetVippMirror(vs[0].vipp, mirror);
        if (flip) AW_MPI_VI_SetVippFlip(vs[0].vipp, 1);
    }
    for (i = 0; i < 2; i++) {
        if (venc_start(&vs[i]) < 0) {
            fprintf(stderr, "avd: %s encoder start failed\n", vs[i].name);
            goto out_venc;
        }
    }
    /* OSD: date and time, text or logo */
    for (i = 0; i < 2; i++) {
        osd.venc[i] = vs[i].venc;
        osd.width[i] = vs[i].width;
        osd.height[i] = vs[i].height;
    }
    osd.debug = debug;
    logo_changed();                             /* state of the logo file, for the reloads */
    if (osd_start(&osd) < 0) fprintf(stderr, "avd: OSD start failed\n");
    /* day/night: IR-cut, IR LEDs, ISP tuning (Yi day/night tunings), encoder flag */
    dn.on_switch = venc_daynight;
    {
        struct daynight_cfg c = run_dn();
        if (daynight_start(&c) < 0) fprintf(stderr, "avd: day/night start failed\n");
    }
    /* motion detection on the sub stream */
    md.vipp = vs[1].vipp;
    md.venc = vs[1].venc;
    md.width = vs[1].width;
    md.height = vs[1].height;
    md.fps = vs[1].fps;
    md.debug = debug;
    /* the motors don't know about the image: mirror/flip invert the directions */
    md.track.invert_x = mirror;
    md.track.invert_y = flip;
    if (md.track.enable && !md.enable) fprintf(stderr, "avd: tracking needs detect.motion.enable\n");
    {
        struct motion_cfg c = run_md();
        if (motion_start(&c) < 0) fprintf(stderr, "avd: motion detection start failed\n");
    }
    ac.debug = debug;
    snd.debug = debug;
    ac.sound = ac.mic && sound_start(&snd) == 0;    /* with the configuration: ac.sound = feed the detection */
    if (ac.sound && !cfg_power) {
        struct sound_cfg c = run_snd();
        sound_start(&c);
    }
    if ((snd.abnormal || snd.babycry) && !ac.mic) fprintf(stderr, "avd: sound detection needs audio.enable\n");
    if (ac.mic && audio_start(&ac) < 0) {
        fprintf(stderr, "avd: audio start failed, going on without audio\n");
    }

    /* JPEG snapshots (requests on /ipc_rmm) */
    for (i = 0; i < 2; i++) {
        snap.vipp[i] = vs[i].vipp;
        snap.width[i] = vs[i].width;
        snap.height[i] = vs[i].height;
    }
    snap.chn[0] = 1;            /* main VIPP: 0 = encoder */
    snap.chn[1] = 3;            /* sub VIPP: 0 = encoder, 1 = motion, 2 = dump_yuv, and the AI without its VIPP */
    snap.venc = 2;
    snap.debug = debug;
    snap.idr = request_idr;
    snap.off = camera_off;
    if (snapshot_start(&snap) < 0) fprintf(stderr, "avd: snapshot start failed\n");

    printf("avd: running\n");
    if (yuv_file) {
        sleep(3);
        dump_yuv(yuv_file);
    }
    /* AI detection on the sub stream (after dump_yuv: same virtual channel) */
    ai.vipp = vs[1].vipp;
    ai.width = vs[1].width;
    ai.height = vs[1].height;
    if (ai_vipp) {                              /* its own VIPP: channel 0 */
        ai.vipp = ai_vs.vipp;
        ai.chn = 0;
        ai.width = ai_vs.width;
        ai.height = ai_vs.height;
    }
    ai.hold = md.hold;
    ai.debug = debug;
    ai_run_start();
    while (!quit) {
        pause();
        if (reload && !quit) {
            reload = 0;
            config_reload(config_file);
        }
    }
    printf("avd: exiting\n");
    ret = 0;

    ai_stop();
    ai_drain(0);
    snapshot_stop();
    audio_stop();
    if (ac.sound) sound_end();          /* stop of the sound events in progress */
    motion_stop();
    daynight_stop();
    osd_stop();
out_venc:
    quit = 1;
    for (i = 1; i >= 0; i--) venc_stop(&vs[i]);
    if (!getenv("AVD_NO_ISP")) AW_MPI_ISP_Stop(ISP_DEV);
out_sys:
    if (ai_vipp) {
        AW_MPI_VI_DisableVipp(ai_vs.vipp);
        AW_MPI_VI_DestoryVipp(ai_vs.vipp);
    }
    for (i = 1; i >= 0; i--) {
        AW_MPI_VI_DisableVipp(vs[i].vipp);
        AW_MPI_VI_DestoryVipp(vs[i].vipp);
    }
    AW_MPI_SYS_Exit();
out_fshare:
    fshare_destroy();
    return ret;
}
