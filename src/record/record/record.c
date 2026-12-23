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
 * @file record.c
 * @brief record - recorder of the video on the SD card.
 *
 * Three threads:
 * - reader: polls the shared frame buffer of avd (/fshare_frame_buf, see
 *   fsread.c) and copies the frames of the recorded stream and the audio into
 *   a buffer in RAM, the last record.pre seconds and more. It never waits for
 *   the SD card: a slow card delays only the writer.
 * - events: the messages of avd copied by dispatcher to a queue /ipc_dispatch_N
 *   (start and stop of motion, abnormal sound, baby crying, and of person,
 *   animal and vehicle of the NPU of avd).
 * - writer (main): MP4 files from the RAM buffer, and JPEGs asked to avd
 *   (/ipc_rmm 0x1007, like "avd -s"): one per event, taken when the event
 *   arrives and saved with the first file of the event; in "always" one per file.
 *
 * record.mode (system.json, also changed by dispatcher with ipc_cmd -v):
 * - "always": continuous, a file per minute (split at the first IDR of the minute);
 * - "motion": on events: from record.pre seconds before the event to
 *   record.post seconds after it. An event that comes before the end of the
 *   file plus record.pre seconds (with the defaults 5 + 25 s: within 30 s of
 *   the previous one) extends the same file: two separate files would overlap.
 *   While an event lasts (between its start and stop: motion, abnormal sound,
 *   baby crying, a person, animal or vehicle in view) the file goes on.
 *   At every new minute record asks avd for a key frame (AVD_IDR),
 *   so the next file starts at second 00 and not at the next IDR of the GOP;
 * - "off": nothing.
 *
 * Files: the layout of the Yi recordings, read by the web interface
 * (eventsdir.sh, eventsfile.sh), mqttv4, ftppush.sh, thumb.sh:
 *   PATH/2026Y12M06D10H/PD31M05S27.mp4 and .jpg (%04dY%02dM%02dD%02dH/%2s%02dM%02dS%02d:
 *                                                local time of the start, system.timezone;
 *                                                the last 2 digits = duration in seconds)
 *   The 2 letters: what started the recording, MD motion, PD person, AD animal,
 *   VD vehicle, SD abnormal sound, BD baby crying, CR mode "always". The files
 *   that go on a long event (split at the minutes) have C as second letter: MC,
 *   PC, AC, VC, SC, BC (the first file of the event has D).
 *   Every file has its JPEG: the first of an event taken at the moment of the
 *   event, the next ones when the file starts. On the JPEG avd draws the box of
 *   the motion or of the objects of the event (person, animal, vehicle).
 *   PATH/tmp.mp4.tmp                           file being written
 */

#define _GNU_SOURCE
#include <ctype.h>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <getopt.h>
#include <limits.h>
#include <mqueue.h>
#include <pthread.h>
#include <signal.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/prctl.h>
#include <sys/stat.h>
#include <sys/socket.h>
#include <sys/statvfs.h>
#include <sys/un.h>
#include <time.h>
#include <unistd.h>

#include "config.h"
#include "fshare.h"
#include "fsread.h"
#include "mp4mux.h"

#define VERSION         "0.1"                               /**< version of record */
#define DEFAULT_CONFIG  "/tmp/sd/yi-hack/etc/system.json"   /**< default configuration file */
#define AVD_QUEUE       "/ipc_rmm"                          /**< message queue of avd */
#define SD_FOLDER       "/tmp/sd"                           /**< folder of the SD mount */
#define RECORD_FOLDER   "/tmp/sd/record"                    /**< record folder */
#define IPC_QUEUE       "/ipc_dispatch_2"                   /**< ipc queue */
#define AVD_SNAPSHOT    0x1007                              /**< message to avd: JPEG snapshot */
#define AVD_IDR         0x1008                              /**< message to avd: key frame now (payload: stream) */
#define MIN_TAIL_MS     2000                                /**< no split at the minute when the event ends within this */
#define IDR_DELAY_MS    150                                 /**< key frame asked this long after second 00 (not a frame of the minute before) */
#define IDX_N           4096            /**< frames in the RAM buffer */
#define MAX_PS          512             /**< bytes of a parameter set */
#define POLL_MS         20                                  /**< ms between two polls of the shared frame buffer */
#define MOTION_MAX_MS   (10 * 60 * 1000)    /**< events "started" without "stop" for so long: ended */
#define EV_MOTION       1                   /**< motion_on: motion in progress */
#define EV_SOUND        2                   /**< motion_on: abnormal sound in progress */
#define EV_CRY          4                   /**< motion_on: baby crying in progress */
#define EV_PERSON       8                   /**< motion_on: a person in view (NPU of avd) */
#define EV_ANIMAL       16                  /**< motion_on: an animal in view (NPU of avd) */
#define EV_VEHICLE      32                  /**< motion_on: a vehicle in view (NPU of avd) */
#define SNAP_TIMEOUT_MS 3000                                /**< ms of waiting for the JPEG of avd */

/** @brief Recording mode (record.mode). */
enum { MODE_MOTION, MODE_ALWAYS, MODE_OFF };

/* ------------------------------------------------------------------------ */
/* Configuration                                                            */

/** @brief Names of the modes (record.mode), in the order of MODE_*. */
static const char *const mode_names[] = { "motion", "always", "off", NULL };
/** @brief Names of the streams (record.stream). */
static const char *const stream_names[] = { "main", "sub", NULL };

/** @brief Configuration (see items for the meaning of the values). */
static struct conf {
    int mode, pre, post, stream, audio, min_free, buffer;   /**< record.* values */
    char *path, *jpeg, *queue, *timezone;   /**< record.path, record.jpeg, record.queue, system.timezone */
    int main_kbps, sub_kbps, fps, gop;  /**< video.* values of avd (foreign) */
} c;

/** @brief Configuration items: the "record" section, and the values of the "video" (avd) and "system" sections that are used. */
static const struct cfg_item items[] = {
    { "record.mode", CFG_ENUM, &c.mode, 0, 0, mode_names, "motion (on events), always (continuous) or off" },
    { "record.path", CFG_STRING, &c.path, 0, 0, NULL, "folder of the recordings (the web interface reads " RECORD_FOLDER ")" },
    { "record.pre", CFG_INT, &c.pre, 0, 60, NULL, "events: seconds recorded before the event" },
    { "record.post", CFG_INT, &c.post, 1, 300, NULL, "events: seconds recorded after the event" },
    { "record.stream", CFG_ENUM, &c.stream, 0, 0, stream_names, "main or sub" },
    { "record.audio", CFG_BOOL, &c.audio, 0, 0, NULL, "audio track (AAC, or G.711 that browsers don't play)" },
    { "record.jpeg", CFG_STRING, &c.jpeg, 0, 0, NULL, "JPEG of every file: low, high or WxH, empty = none" },
    { "record.min_free", CFG_INT, &c.min_free, 0, 1000000, NULL, "MB: below this free space the oldest hour folders are deleted" },
    { "record.buffer", CFG_INT, &c.buffer, 0, 32768, NULL, "KB: maximum RAM for the frames kept before the events, 0 = from the target bitrate" },
    { "record.queue", CFG_STRING, &c.queue, 0, 0, NULL, "queue of the events (a copy of /ipc_dispatch made by dispatcher)" },
    { "video.main_kbps", CFG_INT, &c.main_kbps, 0, 100000, NULL, "", 1 },
    { "video.sub_kbps", CFG_INT, &c.sub_kbps, 0, 100000, NULL, "", 1 },
    { "video.fps", CFG_INT, &c.fps, 0, 1000, NULL, "", 1 },
    { "video.gop", CFG_INT, &c.gop, 0, 100000, NULL, "", 1 },
    { "system.timezone", CFG_STRING, &c.timezone, 0, 0, NULL, "", 1 },
};
/** @brief Number of configuration items. */
#define CFG_N ((int) (sizeof(items) / sizeof(items[0])))

/**
 * @brief Set the default configuration.
 * @param k configuration to fill
 */
static void conf_defaults(struct conf *k)
{
    memset(k, 0, sizeof(*k));
    k->mode = MODE_MOTION;
    k->pre = 5;
    k->post = 25;
    k->stream = 0;
    k->audio = 1;
    k->min_free = 300;
    k->buffer = 0;
    k->path = RECORD_FOLDER;
    k->jpeg = "low";
    k->queue = IPC_QUEUE;
    k->timezone = "";
    k->main_kbps = 1000;
    k->sub_kbps = 300;
    k->fps = 20;
    k->gop = 40;
}

/* ------------------------------------------------------------------------ */
/* Common                                                                   */

static const char *config_file = DEFAULT_CONFIG;   /**< configuration file (-c) */
static int debug;                       /**< debug messages (-d) */
static volatile sig_atomic_t quit, hup; /**< set by the signals: stop, reload the configuration */

/**
 * @brief Print a message on stdout, with date and time.
 * @param fmt printf format
 */
static void logm(const char *fmt, ...)
{
    char ts[32];
    time_t t = time(NULL);
    struct tm tm;
    va_list ap;

    localtime_r(&t, &tm);
    strftime(ts, sizeof(ts), "%m-%d %H:%M:%S", &tm);
    printf("%s record: ", ts);
    va_start(ap, fmt);
    vprintf(fmt, ap);
    va_end(ap);
    putchar('\n');
}

/** @brief Print a message with logm() only with -d. */
#define DBG(...) do { if (debug) logm(__VA_ARGS__); } while (0)

/**
 * @brief Monotonic time.
 * @return ms of CLOCK_MONOTONIC
 */
static int64_t mono_ms(void)
{
    struct timespec ts;

    clock_gettime(CLOCK_MONOTONIC, &ts);
    return ts.tv_sec * 1000LL + ts.tv_nsec / 1000000;
}

/**
 * @brief Sleep.
 * @param ms milliseconds
 */
static void sleep_ms(int ms)
{
    struct timespec ts = { ms / 1000, (ms % 1000) * 1000000L };

    nanosleep(&ts, NULL);
}

/**
 * @brief Capture time of a frame.
 *
 * time_ms is truncated to 32 bit, time_sec gives the rest.
 *
 * @param fh header of the frame
 * @return capture time in UTC ms
 */
static int64_t frame_wall(const struct fshare_frame_header *fh)
{
    int64_t base = (int64_t) fh->time_sec * 1000;

    return base + (int32_t) (fh->time_ms - (uint32_t) base);
}

/* ------------------------------------------------------------------------ */
/* RAM buffer of the frames (shared by reader and writer, under mu)         */
/**
 * @brief Size of a block of the RAM buffer of the frames.
 *
 * The frames are kept in blocks of BLOCK bytes (larger frames in a block of
 * their own), allocated as needed and freed when their last frame is dropped:
 * the memory used follows the real bitrate (VBR, often half of the target),
 * not the maximum. Frames are dropped when older than the time to keep
 * (record.pre + a GOP + a margin) and not yet written, or when the buffer
 * reaches its maximum size (record.buffer, else computed from the target bitrate).
 */
#define BLOCK   (256 * 1024)

/** @brief Block of the RAM buffer: the data of consecutive frames. */
struct blk {
    struct blk *next;                   /**< next (newer) block */
    uint32_t size, used;                /**< bytes: allocated, used */
    uint8_t data[];                     /**< the frames */
};

/** @brief A frame in the RAM buffer. */
struct frame {
    uint64_t seq;                       /**< sequence number */
    struct blk *b;                      /**< block of the data */
    uint32_t off, len;                  /**< data: offset in the block, bytes */
    uint16_t type;                      /**< FT_* */
    uint8_t gap;                        /**< frames lost before this one */
    int64_t wall, mono;                 /**< capture time (UTC ms), arrival time (monotonic ms) */
};

static pthread_mutex_t mu = PTHREAD_MUTEX_INITIALIZER;  /**< lock of the data shared by the threads */
static pthread_cond_t cv = PTHREAD_COND_INITIALIZER;    /**< signaled on new frames and events */
static struct frame idx[IDX_N];         /**< frames of the buffer, frame seq at seq % IDX_N */
static uint64_t first_seq, next_seq;    /**< frames in the buffer: [first_seq, next_seq) */
static struct blk *blk_head, *blk_tail; /**< oldest and newest block */
static uint32_t buf_max, buf_used;      /**< bytes: maximum, allocated */
static int64_t keep_ms;                 /**< frames older than this can be dropped... */
static uint64_t keep_seq;               /**< ...if before this one (the writer needs the next ones) */
static uint16_t want_mask;              /**< frame types to copy, 0 = reader idle */
static int pending_gap;                 /**< the next frame gets the gap flag (frames lost) */
static int64_t accept_from;             /**< UTC ms: older frames are ignored (captured before a change of mode) */

/** @brief Video parameters seen in the stream (under mu). */
static struct {
    uint8_t vps[MAX_PS], sps[MAX_PS], pps[MAX_PS];  /**< parameter sets without start code */
    int vps_len, sps_len, pps_len, hevc, width, height, fps;    /**< lengths, codec, info of the SPS frame */
    unsigned version;                   /**< incremented at every change */
} ps;
/** @brief Audio format seen in the stream (under mu). */
static struct mp4_audio_cfg audio_seen;

/* Events (under mu) */
static unsigned ev_count;               /**< events received */
static int64_t ev_mono;                 /**< monotonic ms of the last event */
static int motion_on;                   /**< events in progress (between start and stop): EV_MOTION... */
static int ev_kind;                     /**< kind of the last start (EV_MOTION...), 0 = none yet */
static int64_t motion_since;            /**< monotonic ms of the start of the first of them */

/**
 * @brief Video frame (main or sub stream, not a parameter set).
 * @param t frame type (FT_*)
 * @return 1 if video
 */
static int is_video(uint16_t t) { return (t & (FT_MAIN | FT_SUB)) && !(t & (FT_SPS | FT_PPS | FT_VPS)); }
/**
 * @brief Key frame (IDR) of the video.
 * @param t frame type (FT_*)
 * @return 1 if key frame
 */
static int is_key(uint16_t t) { return is_video(t) && (t & FT_IDR); }

/** @brief Drop the oldest frame of the buffer, and its block if it was the last frame of it (under mu). */
static void drop_oldest(void)
{
    struct blk *b;

    if (first_seq == next_seq) return;
    b = idx[first_seq % IDX_N].b;
    first_seq++;
    /* last frame of its block (always the oldest block): free it */
    if (first_seq == next_seq || idx[first_seq % IDX_N].b != b) {
        blk_head = b->next;
        if (!blk_head) blk_tail = NULL;
        buf_used -= b->size;
        free(b);
    }
}

/**
 * @brief Empty the buffer and set its maximum size (under mu).
 *
 * The next frame gets the gap flag.
 *
 * @param max  maximum size in bytes, 0 = no frames are kept
 * @param from UTC ms: frames captured before are ignored
 */
static void ring_reset(uint32_t max, int64_t from)
{
    while (first_seq < next_seq) drop_oldest();
    buf_max = max;
    pending_gap = 1;
    accept_from = from;
}

/**
 * @brief Copy a frame into the buffer (under mu).
 *
 * First the old frames the writer doesn't need are dropped, then the oldest
 * ones as needed for room (frames and bytes). Frames are ignored without a
 * buffer, when empty, larger than half the buffer or captured before
 * accept_from; when a block can't be allocated the frame is lost and the next
 * one gets the gap flag.
 *
 * @param type frame type (FT_*)
 * @param wall capture time (UTC ms)
 * @param d1   first part of the data
 * @param n1   bytes of the first part
 * @param d2   second part of the data
 * @param n2   bytes of the second part (0: none)
 * @param gap  frames lost before this one
 */
static void ring_add(uint16_t type, int64_t wall, const uint8_t *d1, uint32_t n1, const uint8_t *d2, uint32_t n2,
                     int gap)
{
    uint32_t len = n1 + n2;
    int64_t now = mono_ms();
    struct frame *f;
    struct blk *b;

    if (!buf_max || len == 0 || len > buf_max / 2 || wall < accept_from) return;
    /* old frames the writer doesn't need */
    while (first_seq < next_seq && first_seq < keep_seq && idx[first_seq % IDX_N].mono < now - keep_ms)
        drop_oldest();
    if (next_seq - first_seq >= IDX_N) drop_oldest();
    /* the tail block after the drops: they free it when it had only old frames
     * (no frames for longer than keep_ms, camera switched off: crash on 18/12) */
    b = blk_tail;
    if (!b || b->used + len > b->size) {
        uint32_t size = len > BLOCK ? len : BLOCK;

        while (first_seq < next_seq && buf_used + size > buf_max) drop_oldest();
        b = malloc(sizeof(*b) + size);
        if (!b) {
            pending_gap = 1;
            return;
        }
        b->next = NULL;
        b->size = size;
        b->used = 0;
        if (blk_tail) blk_tail->next = b;
        else blk_head = b;
        blk_tail = b;
        buf_used += size;
    }
    memcpy(b->data + b->used, d1, n1);
    if (n2) memcpy(b->data + b->used + n1, d2, n2);
    f = &idx[next_seq % IDX_N];
    f->seq = next_seq;
    f->b = b;
    f->off = b->used;
    f->len = len;
    f->type = type;
    f->gap = gap || pending_gap;
    f->wall = wall;
    f->mono = now;
    pending_gap = 0;
    b->used += len;
    next_seq++;
}

/**
 * @brief Copy frame seq out of the buffer (takes mu).
 * @param seq  sequence number of the frame
 * @param f    receives the frame
 * @param data receives the data: buffer grown with realloc as needed
 * @param cap  size of *data
 * @return 0, -1 if it's no longer there (or the data buffer can't grow)
 */
static int frame_get(uint64_t seq, struct frame *f, uint8_t **data, uint32_t *cap)
{
    int ret = -1;

    pthread_mutex_lock(&mu);
    if (seq >= first_seq && seq < next_seq) {
        *f = idx[seq % IDX_N];
        if (f->len > *cap) {
            uint8_t *p = realloc(*data, f->len);
            if (p) {
                *data = p;
                *cap = f->len;
            }
        }
        if (f->len <= *cap) {
            memcpy(*data, f->b->data + f->off, f->len);
            ret = 0;
        }
    }
    pthread_mutex_unlock(&mu);
    return ret;
}

/* ------------------------------------------------------------------------ */
/* Reader thread                                                            */

/**
 * @brief Parse an ADTS header.
 * @param d    data
 * @param len  bytes of the data
 * @param hlen receives the length of the header
 * @param flen receives the length of the frame (header included)
 * @param a    if not NULL, receives the audio format (AAC)
 * @return 0 and the lengths, -1 if not ADTS
 */
static int adts_parse(const uint8_t *d, uint32_t len, uint32_t *hlen, uint32_t *flen, struct mp4_audio_cfg *a)
{
    static const int rates[13] = { 96000, 88200, 64000, 48000, 44100, 32000, 24000, 22050, 16000, 12000,
                                   11025, 8000, 7350 };
    int obj, sfi, ch;

    if (len < 7 || d[0] != 0xFF || (d[1] & 0xF6) != 0xF0) return -1;
    obj = (d[2] >> 6) + 1;
    sfi = (d[2] >> 2) & 0x0F;
    ch = ((d[2] & 1) << 2) | (d[3] >> 6);
    *hlen = (d[1] & 1) ? 7 : 9;
    *flen = ((d[3] & 3) << 11) | (d[4] << 3) | (d[5] >> 5);
    if (sfi > 12 || *flen <= *hlen) return -1;
    if (a) {
        a->codec = MP4_AUDIO_AAC;
        a->rate = rates[sfi];
        a->channels = ch ? ch : 1;
        a->asc[0] = (obj << 3) | (sfi >> 1);
        a->asc[1] = ((sfi & 1) << 7) | (ch << 3);
    }
    return 0;
}

/**
 * @brief Store a parameter set frame in ps (under mu).
 *
 * The NAL unit is after the start code; the SPS has the info prefix
 * {1, fps, w, h}. ps.version is incremented when the parameter set (or the
 * codec) changes.
 *
 * @param type frame type (FT_VPS, FT_SPS or FT_PPS, FT_INFO, FT_HEVC)
 * @param d    data of the frame
 * @param len  bytes of the frame
 */
static void ps_update(uint16_t type, const uint8_t *d, uint32_t len)
{
    uint8_t *dst;
    int *dlen, p = 0;

    if (type & FT_INFO) {
        if (len < 6) return;
        ps.fps = d[1];
        ps.width = d[2] | (d[3] << 8);
        ps.height = d[4] | (d[5] << 8);
        p = 6;
    }
    while (p + 3 < (int) len && !(d[p] == 0 && d[p + 1] == 0 && d[p + 2] == 1)) p++;
    p += 3;
    if (p >= (int) len || len - p > MAX_PS) return;
    if (type & FT_VPS) { dst = ps.vps; dlen = &ps.vps_len; }
    else if (type & FT_SPS) { dst = ps.sps; dlen = &ps.sps_len; }
    else { dst = ps.pps; dlen = &ps.pps_len; }
    if (*dlen == (int) (len - p) && !memcmp(dst, d + p, len - p) && ps.hevc == !!(type & FT_HEVC)) return;
    memcpy(dst, d + p, len - p);
    *dlen = len - p;
    ps.hevc = !!(type & FT_HEVC);
    ps.version++;
}

/**
 * @brief Callback of fsread_poll() (see fsread_cb).
 *
 * Parameter sets go to ps; the other frames update the audio format seen and
 * are copied into the buffer, and the writer is woken up.
 */
static void on_frame(const struct fshare_frame_header *fh, const uint8_t *d1, uint32_t n1,
                     const uint8_t *d2, uint32_t n2, int reset, void *arg)
{
    uint8_t tmp[MAX_PS + 16];
    uint32_t len = n1 + n2, hl, fl;

    (void) arg;
    pthread_mutex_lock(&mu);
    if (fh->type & (FT_SPS | FT_PPS | FT_VPS)) {
        if (len <= sizeof(tmp)) {
            memcpy(tmp, d1, n1);
            memcpy(tmp + n1, d2, n2);
            ps_update(fh->type, tmp, len);
        }
    } else {
        if (fh->type & FT_AAC) {
            memcpy(tmp, d1, n1 < 9 ? n1 : 9);
            if (n1 < 9) memcpy(tmp + n1, d2, (len < 9 ? len : 9) - n1);
            adts_parse(tmp, len, &hl, &fl, &audio_seen);
        } else if (fh->type & FT_PCMA) {
            audio_seen.codec = MP4_AUDIO_ALAW;
            audio_seen.rate = 8000;
            audio_seen.channels = 1;
        } else if (fh->type & FT_PCMU) {
            audio_seen.codec = MP4_AUDIO_ULAW;
            audio_seen.rate = 8000;
            audio_seen.channels = 1;
        }
        ring_add(fh->type, frame_wall(fh), d1, n1, d2, n2, reset);
        pthread_cond_signal(&cv);
    }
    pthread_mutex_unlock(&mu);
}

/**
 * @brief Reader thread: polls the shared frame buffer while want_mask is not 0.
 * @param arg unused
 * @return NULL
 */
static void *reader_thread(void *arg)
{
    int open = 0, r;
    uint16_t mask;

    (void) arg;
    prctl(PR_SET_NAME, "rec_reader");
    while (!quit) {
        pthread_mutex_lock(&mu);
        mask = want_mask;
        pthread_mutex_unlock(&mu);
        if (!mask) {
            if (open) fsread_close();
            open = 0;
            sleep_ms(200);
            continue;
        }
        if (!open) {
            if (fsread_open() < 0) {
                sleep_ms(1000);
                continue;
            }
            open = 1;
            DBG("reading %s", FSHARE_SHM);
        }
        r = fsread_poll(mask, on_frame, NULL);
        if (r < 0) {
            DBG("%s changed, opened again", FSHARE_SHM);
            fsread_close();
            open = 0;
            pthread_mutex_lock(&mu);
            pending_gap = 1;
            pthread_mutex_unlock(&mu);
            continue;
        }
        sleep_ms(POLL_MS);
    }
    fsread_close();
    return NULL;
}

/* ------------------------------------------------------------------------ */
/* Events thread                                                            */

/**
 * @brief Record an event and wake up the writer.
 * @param name name for the debug message
 * @param ev   kind: EV_MOTION, EV_SOUND, EV_CRY, EV_PERSON, EV_ANIMAL, EV_VEHICLE
 * @param on   1 = start, 0 = stop
 */
static void event(const char *name, int ev, int on)
{
    pthread_mutex_lock(&mu);
    if (!on && !(motion_on & ev)) {             /* the end of an event not seen starting (record restarted) */
        pthread_mutex_unlock(&mu);
        DBG("event: %s ignored (no start seen)", name);
        return;
    }
    ev_count++;
    ev_mono = mono_ms();
    if (on && !motion_on) motion_since = ev_mono;
    if (on) {
        motion_on |= ev;
        ev_kind = ev;
    }
    else motion_on &= ~ev;
    pthread_cond_signal(&cv);
    pthread_mutex_unlock(&mu);
    DBG("event: %s", name);
}

/**
 * @brief The 2 letters of the names of the files of an event.
 * @param ev kind: EV_MOTION... (0: none, as motion)
 * @return "MD", "SD", "BD", "PD", "AD" or "VD"
 */
static const char *ev_tag(int ev)
{
    switch (ev) {
    case EV_SOUND:   return "SD";
    case EV_CRY:     return "BD";
    case EV_PERSON:  return "PD";
    case EV_ANIMAL:  return "AD";
    case EV_VEHICLE: return "VD";
    default:         return "MD";
    }
}

/**
 * @brief Events thread: reads the events from the queue record.queue (reopened when it changes).
 *
 * The messages already in the queue when it is opened are discarded.
 *
 * @param arg unused
 * @return NULL
 */
static void *event_thread(void *arg)
{
    char name[64] = "", m[1024];
    mqd_t q = (mqd_t) -1;
    struct timespec ts;
    ssize_t n;

    (void) arg;
    prctl(PR_SET_NAME, "rec_events");
    while (!quit) {
        pthread_mutex_lock(&mu);
        if (strcmp(name, c.queue)) {
            if (q != (mqd_t) -1) mq_close(q);
            q = (mqd_t) -1;
            snprintf(name, sizeof(name), "%s", c.queue);
        }
        pthread_mutex_unlock(&mu);
        if (q == (mqd_t) -1) {
            q = mq_open(name, O_RDONLY | O_NONBLOCK);
            if (q == (mqd_t) -1) {
                sleep_ms(2000);
                continue;
            }
            while (mq_receive(q, m, sizeof(m), NULL) >= 0);     /* old messages */
            mq_close(q);
            q = mq_open(name, O_RDONLY);
            if (q == (mqd_t) -1) continue;
            DBG("events from %s", name);
        }
        clock_gettime(CLOCK_REALTIME, &ts);
        ts.tv_nsec += 500000000L;
        if (ts.tv_nsec >= 1000000000L) {
            ts.tv_sec++;
            ts.tv_nsec -= 1000000000L;
        }
        n = mq_timedreceive(q, m, sizeof(m), NULL, &ts);
        if (n < 12) continue;
        switch ((uint8_t) m[8] | ((uint8_t) m[9] << 8)) {
        case 0x007c: event("motion start", EV_MOTION, 1); break;
        case 0x007d: event("motion stop", EV_MOTION, 0); break;
        case 0x6002: event("baby crying", EV_CRY, 1); break;
        case 0x6003: event("baby crying stop", EV_CRY, 0); break;
        case 0x6004: event("abnormal sound", EV_SOUND, 1); break;
        case 0x6005: event("abnormal sound stop", EV_SOUND, 0); break;
        /* NPU of avd: start, and stop with the id + 0x100 */
        case 0x7006: event("person", EV_PERSON, 1); break;
        case 0x7106: event("person gone", EV_PERSON, 0); break;
        case 0x7008: event("animal", EV_ANIMAL, 1); break;
        case 0x7108: event("animal gone", EV_ANIMAL, 0); break;
        case 0x7007: event("vehicle", EV_VEHICLE, 1); break;
        case 0x7107: event("vehicle gone", EV_VEHICLE, 0); break;
        }
    }
    if (q != (mqd_t) -1) mq_close(q);
    return NULL;
}

/* ------------------------------------------------------------------------ */
/* Files                                                                    */

static struct mp4mux *mx;               /**< file being written, NULL = none */
static char tmp_mp4[PATH_MAX], tmp_jpg[PATH_MAX];   /**< temporary names of the MP4 and the JPEG */
static uint32_t f_start;                /**< UTC seconds of the first frame */
static unsigned f_version;              /**< ps.version used by the file */
static int f_jpeg, need_idr;            /**< the file has a JPEG; video frames skipped until an IDR */
static const char *f_tag = "CR";        /**< 2 letters of the name: what started the recording (ev_tag(), CR) */
static int f_cont;                      /**< the file goes on an event (split at the minute): 2nd letter C */
static int64_t retry_at;                /**< after an error: no new file before this time */

/**
 * @brief JPEG from avd, like "avd -s PATH -r RES" (snapshot.c of avd).
 * @param path file to write (deleted first)
 * @param res  resolution: low, high or WxH
 * @return 0 when the file appears within SNAP_TIMEOUT_MS, -1 on errors
 */
static int snapshot(const char *path, const char *res)
{
    uint8_t m[512];
    size_t pl = strlen(path) + 1, rl = strlen(res) + 1;
    struct stat st;
    int64_t t0;
    mqd_t q;

    if (16 + pl + rl > sizeof(m)) return -1;
    memset(m, 0, 16);
    m[0] = 2;                                   /* to avd */
    m[4] = 8;                                   /* from an app */
    m[8] = m[10] = AVD_SNAPSHOT & 0xFF;
    m[9] = m[11] = AVD_SNAPSHOT >> 8;
    m[12] = (pl + rl) & 0xFF;
    m[13] = (pl + rl) >> 8;
    memcpy(m + 16, path, pl);
    memcpy(m + 16 + pl, res, rl);
    unlink(path);
    q = mq_open(AVD_QUEUE, O_WRONLY | O_NONBLOCK);
    if (q == (mqd_t) -1) return -1;
    if (mq_send(q, (const char *) m, 16 + pl + rl, 0) != 0) {
        mq_close(q);
        return -1;
    }
    mq_close(q);
    for (t0 = mono_ms(); mono_ms() - t0 < SNAP_TIMEOUT_MS; sleep_ms(20))
        if (stat(path, &st) == 0) return 0;
    return -1;
}

/**
 * @brief Ask avd for a key frame now on the recorded stream (AVD_IDR), without waiting.
 */
static void request_idr(void)
{
    uint8_t m[17];
    mqd_t q;

    memset(m, 0, sizeof(m));
    m[0] = 2;                                   /* to avd */
    m[4] = 8;                                   /* from an app */
    m[8] = m[10] = AVD_IDR & 0xFF;
    m[9] = m[11] = AVD_IDR >> 8;
    m[12] = 1;
    m[16] = c.stream ? 1 : 0;
    q = mq_open(AVD_QUEUE, O_WRONLY | O_NONBLOCK);
    if (q == (mqd_t) -1) return;
    if (mq_send(q, (const char *) m, sizeof(m), 0) != 0) DBG("key frame request not sent: %s", strerror(errno));
    mq_close(q);
}

/**
 * @brief Check the folder of the recordings, creating it if its parent exists.
 *
 * The folder of the recordings must be on the SD card: when the card is
 * missing SD_FOLDER is a folder of the RAM disk (/tmp).
 *
 * @return 1 if the folder can be used, else 0
 */
static int path_ok(void)
{
    struct stat st, sd, tmp;
    char parent[PATH_MAX], *p;

    if (strncmp(c.path, SD_FOLDER "/", sizeof(SD_FOLDER)) == 0 &&
        (stat(SD_FOLDER, &sd) < 0 || stat("/tmp", &tmp) < 0 || sd.st_dev == tmp.st_dev))
        return 0;
    if (stat(c.path, &st) == 0) return S_ISDIR(st.st_mode);
    snprintf(parent, sizeof(parent), "%s", c.path);
    if ((p = strrchr(parent, '/')) && p != parent) *p = 0;
    if (stat(parent, &st) < 0 || !S_ISDIR(st.st_mode)) return 0;
    return mkdir(c.path, 0755) == 0;
}

/**
 * @brief Name of an hour folder ("2026Y12M06D10H").
 * @param n name
 * @return 1 if it is
 */
static int is_hour_dir(const char *n)
{
    return strlen(n) == 14 && n[4] == 'Y' && n[7] == 'M' && n[10] == 'D' && n[13] == 'H';
}

/**
 * @brief Delete a folder and its files (no subfolders).
 * @param dir folder
 */
static void remove_dir(const char *dir)
{
    char p[PATH_MAX];
    struct dirent *e;
    DIR *d = opendir(dir);

    if (!d) return;
    while ((e = readdir(d))) {
        if (!strcmp(e->d_name, ".") || !strcmp(e->d_name, "..")) continue;
        snprintf(p, sizeof(p), "%s/%s", dir, e->d_name);
        unlink(p);
    }
    closedir(d);
    rmdir(dir);
}

/**
 * @brief Free space: delete the oldest hour folders (never keep).
 *
 * Until the free space reaches record.min_free MB, at most 24 folders per call.
 *
 * @param keep hour folder never deleted (the one of the new file)
 */
static void make_space(const char *keep)
{
    char oldest[32], p[PATH_MAX];
    struct statvfs sv;
    struct dirent *e;
    int i;

    for (i = 0; i < 24; i++) {
        DIR *d;

        if (statvfs(c.path, &sv) < 0) return;
        if ((uint64_t) sv.f_bavail * sv.f_frsize / (1024 * 1024) >= (uint64_t) c.min_free) return;
        oldest[0] = 0;
        if (!(d = opendir(c.path))) return;
        while ((e = readdir(d)))
            if (is_hour_dir(e->d_name) && strcmp(e->d_name, keep) && (!oldest[0] || strcmp(e->d_name, oldest) < 0))
                snprintf(oldest, sizeof(oldest), "%s", e->d_name);
        closedir(d);
        if (!oldest[0]) {
            logm("SD card almost full, nothing to delete");
            return;
        }
        snprintf(p, sizeof(p), "%s/%s", c.path, oldest);
        logm("free space below %d MB: %s deleted", c.min_free, oldest);
        remove_dir(p);
    }
}

/**
 * @brief Hour folder of time t, local time (TZ, see apply_tz()).
 * @param t    UTC seconds
 * @param out  receives the name
 * @param size size of out
 */
static void hour_dir(uint32_t t, char *out, size_t size)
{
    time_t tt = t;
    struct tm tm;

    localtime_r(&tt, &tm);
    snprintf(out, size, "%04dY%02dM%02dD%02dH", tm.tm_year + 1900, tm.tm_mon + 1, tm.tm_mday, tm.tm_hour);
}

/**
 * @brief A recording of dir already starts at min:sec ("MMMSSS*.mp4", any duration).
 * @param dir hour folder
 * @param min minute
 * @param sec second
 * @return 1 if taken, else 0
 */
static int start_taken(const char *dir, int min, int sec)
{
    char pre[8];
    struct dirent *e;
    DIR *d = opendir(dir);
    int found = 0;

    if (!d) return 0;
    snprintf(pre, sizeof(pre), "%02dM%02dS", min, sec);
    while (!found && (e = readdir(d))) {
        const char *n = e->d_name;

        if (isupper((unsigned char) n[0]) && isupper((unsigned char) n[1])) n += 2;   /* the 2 letters */
        found = !strncmp(n, pre, 6) && strstr(n, ".mp4") != NULL;
    }
    closedir(d);
    return found;
}

/**
 * @brief Set the time zone of the names.
 *
 * system.timezone of system.json (POSIX TZ string, the one
 * of the web interface), else the TZ inherited from system.sh. Applied at every
 * load: a change in the web interface renames the next files without a restart.
 */
static void apply_tz(void)
{
    const char *cur = getenv("TZ");

    if (!c.timezone[0] || (cur && !strcmp(cur, c.timezone))) return;
    setenv("TZ", c.timezone, 1);
    tzset();
    logm("time zone %s (folder and file names in local time)", c.timezone);
}

/**
 * @brief JPEG now, for the file about to be opened (events: at the moment of the event).
 *
 * Saved as tmp_jpg; nothing if record.jpeg is empty or the folder is not available.
 * With the event of the file (MD, PD, AD, VD) avd draws the box of what it saw
 * (option "box=", snapshot.c of avd), if it saw it in the last 1.5 s.
 *
 * @param tag 2 letters of the file (ev_tag(), "CR")
 * @return 1 if taken, else 0
 */
static int take_jpeg(const char *tag)
{
    static const char *const kinds[][2] = { { "MD", "motion" }, { "PD", "person" }, { "AD", "animal" },
                                            { "VD", "vehicle" } };
    char res[96];
    size_t i;
    int ok;

    if (!c.jpeg[0] || !path_ok()) return 0;
    snprintf(tmp_jpg, sizeof(tmp_jpg), "%s/tmp.jpg.tmp", c.path);
    snprintf(res, sizeof(res), "%s", c.jpeg);
    for (i = 0; i < sizeof(kinds) / sizeof(kinds[0]); i++)
        if (!strcmp(tag, kinds[i][0]))
            snprintf(res + strlen(res), sizeof(res) - strlen(res), ",box=%s", kinds[i][1]);
    ok = snapshot(tmp_jpg, res) == 0;
    if (!ok) logm("no JPEG from avd");
    return ok;
}

/**
 * @brief Open a new file (tmp_mp4) with the video parameters and audio format seen.
 *
 * Fails before retry_at, without the folder of the recordings (retry in 10 s),
 * when the parameter sets have not been seen yet, or if the file can't be
 * created (retry in 10 s). Frees space first (make_space()).
 *
 * @param f    first frame of the file (its capture time is the start of the file)
 * @param jpeg 1 = take the JPEG of the file now, 0 = none (or already taken by the caller)
 * @return 0, -1 on errors
 */
static int file_open(const struct frame *f, int jpeg)
{
    struct mp4_video_cfg v;
    struct mp4_audio_cfg a;
    char dir[32];
    static uint8_t vps[MAX_PS], sps[MAX_PS], pps[MAX_PS];

    if (mono_ms() < retry_at) return -1;
    if (!path_ok()) {
        logm("%s not available (SD card missing?), retry in 10 s", c.path);
        retry_at = mono_ms() + 10000;
        return -1;
    }
    pthread_mutex_lock(&mu);
    memset(&v, 0, sizeof(v));
    memcpy(vps, ps.vps, ps.vps_len);
    memcpy(sps, ps.sps, ps.sps_len);
    memcpy(pps, ps.pps, ps.pps_len);
    v.vps = vps; v.vps_len = ps.vps_len;
    v.sps = sps; v.sps_len = ps.sps_len;
    v.pps = pps; v.pps_len = ps.pps_len;
    v.hevc = ps.hevc;
    v.width = ps.width;
    v.height = ps.height;
    v.fps = ps.fps ? ps.fps : c.fps;
    f_version = ps.version;
    a = audio_seen;
    pthread_mutex_unlock(&mu);
    if (!v.sps_len || !v.pps_len || (v.hevc && !v.vps_len)) return -1;    /* not seen yet */
    if (!c.audio) a.codec = MP4_AUDIO_NONE;

    f_start = f->wall / 1000;
    hour_dir(f_start, dir, sizeof(dir));
    make_space(dir);
    snprintf(tmp_mp4, sizeof(tmp_mp4), "%s/tmp.mp4.tmp", c.path);
    mx = mp4_open(tmp_mp4, &v, &a, f_start);
    if (!mx) {
        logm("%s: %s, retry in 10 s", tmp_mp4, strerror(errno));
        retry_at = mono_ms() + 10000;
        return -1;
    }
    need_idr = 1;
    f_jpeg = jpeg ? take_jpeg(f_tag) : 0;
    DBG("file started: %dx%d %s, audio %d", v.width, v.height, v.hevc ? "h265" : "h264", a.codec);
    return 0;
}

/**
 * @brief Close the file being written and give it its final name (and to its JPEG).
 *
 * On a write error the file is discarded and no new file is opened for 10 s.
 */
static void file_close(void)
{
    char dir[PATH_MAX], name[PATH_MAX], hd[32];
    int64_t ms;
    struct stat st;
    int sec;

    if (!mx) return;
    ms = mp4_duration(mx);
    if (mp4_close(mx) < 0) {
        logm("%s: write error, file discarded", tmp_mp4);
        mx = NULL;
        unlink(tmp_mp4);
        unlink(tmp_jpg);
        retry_at = mono_ms() + 10000;
        return;
    }
    mx = NULL;
    sec = (ms + 500) / 1000;
    if (sec > 99) sec = 99;
    if (sec < 1) sec = 1;
    hour_dir(f_start, hd, sizeof(hd));
    snprintf(dir, sizeof(dir), "%s/%s", c.path, hd);
    mkdir(dir, 0755);
    /*
     * name: minute and second of the start (local time, like the folder) and
     * duration, 2 digits each (the format of the Yi recordings). When the clocks
     * go back the same local hour comes twice: if a file of the first one already
     * starts at that minute and second, the second is moved on (max 59).
     */
    {
        time_t tt = f_start;
        struct tm tm;
        int s;

        localtime_r(&tt, &tm);
        for (s = tm.tm_sec; s < 59 && start_taken(dir, tm.tm_min, s); s++) ;
        snprintf(name, sizeof(name), "%s/%c%c%02dM%02dS%02d", dir, f_tag[0],
                 f_cont && strcmp(f_tag, "CR") ? 'C' : f_tag[1], tm.tm_min, s, sec);
    }
    {
        char p[PATH_MAX + 8];

        if (f_jpeg) {
            snprintf(p, sizeof(p), "%s.jpg", name);
            rename(tmp_jpg, p);
        }
        snprintf(p, sizeof(p), "%s.mp4", name);
        if (rename(tmp_mp4, p) < 0) {
            logm("%s: %s", p, strerror(errno));
            return;
        }
        stat(p, &st);
        logm("%s/%s (%.1f s, %lld KB)", hd, strrchr(p, '/') + 1, ms / 1000.0, (long long) st.st_size / 1024);
    }
}

/**
 * @brief Write one frame to the open file.
 *
 * Video waits for an IDR when need_idr is set, audio for the first video
 * frame; ADTS frames are split and written without their headers. On a write
 * error the file is discarded and no new file is opened for 10 s.
 *
 * @param f frame
 * @param d data of the frame
 */
static void file_write(const struct frame *f, const uint8_t *d)
{
    uint32_t p, hl, fl;
    int r = 0;

    if (is_video(f->type)) {
        if (need_idr && !is_key(f->type)) return;
        need_idr = 0;
        r = mp4_video(mx, d, f->len, is_key(f->type), f->wall);
    } else if (need_idr) {
        return;                                 /* audio only after the first video frame */
    } else if (f->type & FT_AAC) {
        for (p = 0; p < f->len && adts_parse(d + p, f->len - p, &hl, &fl, NULL) == 0 && fl <= f->len - p; p += fl)
            if ((r = mp4_audio(mx, d + p + hl, fl - hl, f->wall)) < 0) break;
    } else {
        r = mp4_audio(mx, d, f->len, f->wall);
    }
    if (r < 0) {
        logm("%s: write error", tmp_mp4);
        mp4_abort(mx);
        mx = NULL;
        unlink(tmp_mp4);
        unlink(tmp_jpg);
        retry_at = mono_ms() + 10000;
    }
}

/* ------------------------------------------------------------------------ */
/* Writer                                                                   */

static uint64_t wpos;                   /**< next frame to write */
static uint64_t wmin;                   /**< events: frames already used by the previous file */
static unsigned ev_seen;                /**< ev_count already handled */
static int64_t f_end;                   /**< events: arrival time of the last frame of the file */
static uint8_t *fdata;                  /**< data of the frame being written (see frame_get()) */
static uint32_t fcap;                   /**< size of fdata */

/**
 * @brief The video parameters changed since the file was opened.
 * @return 1 if changed
 */
static int ps_changed(void)
{
    int r;

    pthread_mutex_lock(&mu);
    r = ps.version != f_version;
    pthread_mutex_unlock(&mu);
    return r;
}

/**
 * @brief Mode "always": write the frames up to head.
 *
 * A new file starts at the first IDR of every minute, when the video
 * parameters change or after 99 s.
 *
 * @param head first frame not in the buffer yet
 */
static void always_step(uint64_t head)
{
    struct frame f;

    for (; wpos < head && !quit; wpos++) {
        if (frame_get(wpos, &f, &fdata, &fcap) < 0) {
            if (mx) need_idr = 1;           /* overwritten before it was written: the writer is too slow */
            continue;
        }
        if (f.gap && mx) need_idr = 1;
        f_tag = "CR";
        f_cont = 0;
        if (!mx) {
            if (!is_key(f.type) || file_open(&f, 1) < 0) continue;
        } else if (is_key(f.type) && (f.wall / 60000 != (int64_t) f_start / 60 || ps_changed() ||
                                       mp4_duration(mx) >= 99000)) {
            file_close();
            if (file_open(&f, 1) < 0) continue;
        }
        if (mx) file_write(&f, fdata);
    }
}

/**
 * @brief Start of a file for an event: the last IDR at least pre seconds before.
 *
 * The caller passes t = event time - pre seconds; the frames already used by
 * the previous file (wmin) are not considered. Without an IDR before t the
 * first IDR after it is taken.
 *
 * @param t   monotonic ms
 * @param seq receives the sequence number of the IDR
 * @return 1 if found, 0 if no IDR
 */
static int find_start(int64_t t, uint64_t *seq)
{
    uint64_t s, from;
    int found = 0;

    pthread_mutex_lock(&mu);
    from = wmin > first_seq ? wmin : first_seq;
    for (s = from; s < next_seq; s++) {
        const struct frame *f = &idx[s % IDX_N];

        if (!is_key(f->type)) continue;
        if (f->mono <= t || !found) {
            *seq = s;
            found = 1;
        }
        if (f->mono > t) break;
    }
    pthread_mutex_unlock(&mu);
    return found;
}

/**
 * @brief Events: write the frames up to the end of the file (f_end).
 *
 * Files are split at the first IDR of a new minute (it ends at second 00, the
 * next one starts there), unless the end comes within #MIN_TAIL_MS (no files of
 * a fraction of a second: the file goes on a little past the minute), or when
 * the video parameters change. The next file
 * has its JPEG too, taken when the split is reached (the writer follows the
 * live frames: around second 00).
 *
 * @param head first frame not in the buffer yet
 */
static void write_until_end(uint64_t head)
{
    struct frame f;

    for (; mx && wpos < head && !quit; wpos++) {
        if (frame_get(wpos, &f, &fdata, &fcap) < 0) {
            need_idr = 1;
            continue;
        }
        if (f.mono > f_end) break;              /* after the end: kept in RAM, a new event may extend the file */
        if (f.gap) need_idr = 1;
        if (is_key(f.type) && (ps_changed() ||
                               (f.wall / 60000 != (int64_t) f_start / 60 && f_end - f.mono >= MIN_TAIL_MS))) {
            file_close();                       /* new minute: next file, without gaps, with its JPEG */
            f_cont = 1;                         /* named XC: not the first file of the event */
            if (file_open(&f, 1) < 0) break;
        }
        file_write(&f, fdata);
    }
}

/**
 * @brief Mode "motion": start, extend and end the files of the events.
 * @param head first frame not in the buffer yet
 * @param now  monotonic ms
 */
static void motion_step(uint64_t head, int64_t now)
{
    struct frame f;
    int64_t ev = 0, pre = c.pre * 1000LL, post = c.post * 1000LL;
    int newev = 0, jpeg, kind;
    uint64_t start = 0;

    pthread_mutex_lock(&mu);
    if (motion_on && now - motion_since > MOTION_MAX_MS) {
        logm("event started %d minutes ago without a stop: ended", MOTION_MAX_MS / 60000);
        motion_on = 0;
    }
    if (ev_count != ev_seen) {
        ev = ev_mono;
        newev = 1;
    }
    if (motion_on) {
        ev = now;                               /* the motion goes on */
        newev = 1;
    }
    ev_seen = ev_count;
    kind = ev_kind;
    pthread_mutex_unlock(&mu);

    /* an event later than the end + pre seconds: the current file ends, the event gets a new one */
    if (mx && newev && ev > f_end + pre) {
        write_until_end(head);
        file_close();
        wmin = wpos;
    }
    if (!mx) {
        if (!newev) {
            wpos = head;
            return;
        }
        if (!find_start(ev - pre, &start)) {
            ev_seen--;                          /* no IDR yet: try again */
            return;
        }
        /* the JPEG first: the picture of the moment of the event (one per event, in its first file) */
        f_cont = 0;
        jpeg = take_jpeg(ev_tag(kind));
        DBG("JPEG %s %.2f s after the event", jpeg ? "saved" : "failed", (mono_ms() - ev) / 1000.0);
        if (frame_get(start, &f, &fdata, &fcap) < 0 || file_open(&f, 0) < 0) {
            if (jpeg) unlink(tmp_jpg);
            return;
        }
        f_jpeg = jpeg;
        f_tag = ev_tag(kind);                   /* the event that starts the file, also for its next files */
        wpos = start;
        f_end = ev + post;
        DBG("event file from %.1f s before the event", (ev - f.mono) / 1000.0);
    } else if (newev && ev + post > f_end) {
        f_end = ev + post;                      /* within pre seconds of the end: the same file goes on */
    }
    write_until_end(head);
    /* no event within pre seconds after the end: a later one gets a file of its own */
    if (mx && now > f_end + pre) {
        file_close();
        wmin = wpos;
    }
}

/* ------------------------------------------------------------------------ */
/* Main                                                                     */

/**
 * @brief Maximum size of the RAM buffer.
 *
 * record.buffer, else the target bitrate of the stream + 130 kbps of audio for
 * record.pre + a GOP + 6 seconds, + 25 %, at least 1 MB.
 *
 * @return bytes
 */
static uint32_t buffer_size(void)
{
    uint64_t kbps = (c.stream ? c.sub_kbps : c.main_kbps) + 130;    /* + audio */
    uint64_t secs = c.pre + (c.fps > 0 ? c.gop / c.fps : 2) + 6;

    if (c.buffer) return c.buffer * 1024U;
    kbps = kbps * 1000 / 8 * secs * 5 / 4;
    return kbps < 1024 * 1024 ? 1024 * 1024 : kbps;
}

/**
 * @brief Load the configuration file (defaults for the missing values) and apply the time zone.
 * @param report 1 = log the main values when they changed since the last report
 * @return 0 if the file is missing, 1 if loaded, -1 on errors (previous configuration kept)
 */
static int load(int report)
{
    struct conf old = c;
    int r;

    conf_defaults(&c);
    r = config_load(config_file, items, CFG_N);
    if (r < 0) {
        logm("%s: errors, previous configuration kept", config_file);
        c = old;
        return -1;
    }
    apply_tz();
    if (report) {
        static char last[512];
        char now[512];

        snprintf(now, sizeof(now), "mode %s, stream %s, pre %d s, post %d s, audio %s, jpeg \"%s\", path %s, "
                 "buffer max %u KB", mode_names[c.mode], stream_names[c.stream], c.pre, c.post,
                 c.audio ? "on" : "off", c.jpeg, c.path, buffer_size() / 1024);
        if (strcmp(now, last)) logm("%s", now);         /* the file is often saved without changes here */
        snprintf(last, sizeof(last), "%s", now);
    }
    return r;
}

/**
 * @brief Modification time of the configuration file.
 * @return the time, 0 if missing
 */
static time_t config_mtime(void)
{
    struct stat st;

    return stat(config_file, &st) == 0 ? st.st_mtime : 0;
}

/**
 * @brief Make sure only one instance runs.
 *
 * One instance only (system.sh and "service.sh start record" both start it):
 * a unix socket in the abstract namespace, released by the kernel when the
 * process ends (the camera kernel has no file locking).
 *
 * @return 1 if this is the only instance, 0 if record is already running
 */
static int single_instance(void)
{
    static const char name[] = "record";
    struct sockaddr_un a;
    int fd = socket(AF_UNIX, SOCK_DGRAM, 0);

    memset(&a, 0, sizeof(a));
    a.sun_family = AF_UNIX;
    /* abstract name: a NUL, then the name without its NUL (same length as sizeof(name)) */
    memcpy(a.sun_path + 1, name, sizeof(name) - 1);
    return fd >= 0 && bind(fd, (struct sockaddr *) &a, sizeof(sa_family_t) + sizeof(name)) == 0;
}

/**
 * @brief Signal handler: SIGHUP reloads the configuration, the others stop the program.
 * @param sig signal
 */
static void on_signal(int sig)
{
    if (sig == SIGHUP) hup = 1;
    else quit = 1;
}

/**
 * @brief Print the usage on stderr.
 * @param p program name
 */
static void usage(const char *p)
{
    fprintf(stderr,
        "record " VERSION " - recorder of the video of avd (MP4 + JPEG on the SD card)\n\n"
        "usage: %s [-c FILE] [-d] [-p]\n"
        "  -c FILE  configuration (default " DEFAULT_CONFIG ", section \"record\")\n"
        "  -d       debug messages\n"
        "  -p       print the configuration and exit\n", p);
}

/**
 * @brief Start the reader and events threads, then write the files (writer).
 * @param argc number of arguments
 * @param argv arguments
 * @return 0, 1 on errors
 */
int main(int argc, char **argv)
{
    struct sigaction sa;
    pthread_t tr, te;
    time_t mtime;
    int64_t last_check = 0;
    int64_t idr_min = -1;                       /* minute (UTC s / 60) of the last key frame request, -1 = none */
    int o, print = 0, mode, stream, audio;
    uint32_t bsize;

    while ((o = getopt(argc, argv, "c:dph")) != -1) {
        switch (o) {
        case 'c': config_file = optarg; break;
        case 'd': debug = 1; break;
        case 'p': print = 1; break;
        default: usage(argv[0]); return o == 'h' ? 0 : 1;
        }
    }
    setvbuf(stdout, NULL, _IOLBF, 0);
    conf_defaults(&c);
    if (load(0) < 0 && print) return 1;
    if (print) {
        config_print(items, CFG_N);
        return 0;
    }
    if (!single_instance()) {
        fprintf(stderr, "record: already running\n");
        return 1;
    }
    memset(&sa, 0, sizeof(sa));
    sa.sa_handler = on_signal;
    sigaction(SIGINT, &sa, NULL);
    sigaction(SIGTERM, &sa, NULL);
    sigaction(SIGHUP, &sa, NULL);
    signal(SIGPIPE, SIG_IGN);

    logm("version " VERSION ", configuration %s", config_file);
    load(1);
    mtime = config_mtime();
    if (path_ok()) {
        char p[PATH_MAX];
        snprintf(p, sizeof(p), "%s/tmp.mp4.tmp", c.path);
        unlink(p);                              /* left by a previous run */
        snprintf(p, sizeof(p), "%s/tmp.jpg.tmp", c.path);
        unlink(p);
    }

    mode = c.mode;
    stream = c.stream;
    audio = c.audio;
    bsize = c.mode == MODE_OFF ? 0 : buffer_size();
    pthread_mutex_lock(&mu);
    ring_reset(bsize, 0);                       /* at start the frames already in fshare are used */
    pthread_mutex_unlock(&mu);

    pthread_create(&tr, NULL, reader_thread, NULL);
    pthread_create(&te, NULL, event_thread, NULL);

    while (!quit) {
        struct timespec ts;
        uint64_t head;
        int64_t now = mono_ms();

        /* configuration: SIGHUP, or system.json changed (dispatcher saves record.mode without signals) */
        if (hup || now - last_check >= 2000) {
            last_check = now;
            if (hup || config_mtime() != mtime) {
                hup = 0;
                mtime = config_mtime();
                pthread_mutex_lock(&mu);
                o = load(1);
                pthread_mutex_unlock(&mu);
                if (o >= 0 && (c.mode != mode || c.stream != stream || c.audio != audio ||
                               (c.mode != MODE_OFF ? buffer_size() : 0) != bsize)) {
                    file_close();
                    mode = c.mode;
                    stream = c.stream;
                    audio = c.audio;
                    bsize = c.mode == MODE_OFF ? 0 : buffer_size();
                    pthread_mutex_lock(&mu);
                    ring_reset(bsize, time(NULL) * 1000LL);
                    pthread_mutex_unlock(&mu);
                    wpos = wmin = next_seq;
                    ev_seen = ev_count;
                }
            }
        }

        pthread_mutex_lock(&mu);
        keep_ms = c.mode == MODE_ALWAYS ? 3000 : (c.pre + (c.fps > 0 ? c.gop / c.fps : 2) + 3) * 1000LL;
        keep_seq = mx ? wpos : next_seq;
        want_mask = (c.mode == MODE_OFF || !buf_max) ? 0 :
                    (c.stream ? FT_SUB : FT_MAIN) | (c.audio ? FT_AAC | FT_PCMA | FT_PCMU : 0);
        clock_gettime(CLOCK_REALTIME, &ts);
        ts.tv_nsec += 100000000L;
        if (ts.tv_nsec >= 1000000000L) {
            ts.tv_sec++;
            ts.tv_nsec -= 1000000000L;
        }
        if (ev_count == ev_seen) pthread_cond_timedwait(&cv, &mu, &ts);
        head = next_seq;
        if (wpos < first_seq && !mx) wpos = first_seq;
        pthread_mutex_unlock(&mu);

        if (c.mode == MODE_OFF) {
            file_close();
            ev_seen = ev_count;
            continue;
        }
        now = mono_ms();
        /* a file is open and a new minute began: key frame, the next file starts at second 00 */
        if (mx) {
            clock_gettime(CLOCK_REALTIME, &ts);
            if (ts.tv_sec / 60 != idr_min && (ts.tv_sec % 60) * 1000 + ts.tv_nsec / 1000000 >= IDR_DELAY_MS) {
                if (idr_min >= 0) request_idr();
                idr_min = ts.tv_sec / 60;
            }
        } else {
            idr_min = -1;
        }
        if (c.mode == MODE_ALWAYS) always_step(head);
        else motion_step(head, now);
    }

    file_close();
    pthread_join(tr, NULL);
    pthread_join(te, NULL);
    logm("stopped");
    return 0;
}
