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
 * @file mp4mux.c
 * @brief Minimal MP4 writer (see mp4mux.h).
 *
 * Boxes: ftyp, mdat, moov { mvhd, trak (video), trak (audio) }. One sample per
 * chunk for video and AAC; for G.711 one chunk per frame received, with
 * samples of one byte. Video timestamps from the capture times (90 kHz),
 * AAC 1024 samples per frame, G.711 one sample per byte. An audio track that
 * starts after the video gets an edit list with the delay.
 */

#define _GNU_SOURCE
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "mp4mux.h"

#define VIDEO_TS    90000               /**< time scale of the video track (Hz) */
#define MOVIE_TS    1000                /**< time scale of the movie (ms) */
#define MAC_EPOCH   2082844800U         /**< 1904-01-01 -> 1970-01-01 */

/** @brief Sample tables of a track. */
struct track {
    uint32_t *size, *off, *dur;         /**< per sample (G.711: per chunk, dur unused) */
    uint32_t n, cap;                    /**< entries used, allocated */
    uint32_t *sync;                     /**< video: 1-based numbers of the key samples */
    uint32_t nsync, capsync;            /**< entries of sync used, allocated */
    uint64_t total;                     /**< duration in the track time scale (G.711: bytes) */
    int64_t first_wall, last_wall;      /**< capture times (ms) of the first and last frame */
    uint32_t timescale;                 /**< time scale of the track (Hz) */
};

/** @brief An MP4 file being written. */
struct mp4mux {
    FILE *f;                            /**< the file */
    uint64_t pos;                       /**< current file offset */
    int err;                            /**< a write or memory error occurred */
    struct mp4_video_cfg v;             /**< video format (parameter sets: copies below) */
    uint8_t *vps, *sps, *pps;           /**< copies of the parameter sets */
    struct mp4_audio_cfg a;             /**< audio format (codec MP4_AUDIO_NONE: no audio track) */
    struct track vt, at;                /**< video and audio track */
    uint32_t creation;                  /**< UTC seconds of the first sample */
    uint32_t nominal;                   /**< video frame duration, 90 kHz */
};

/* ------------------------------------------------------------------------ */
/* Memory buffer for the boxes                                              */

/** @brief Growing memory buffer. */
struct buf {
    uint8_t *p;                         /**< data */
    size_t len, cap;                    /**< bytes used, allocated */
    int err;                            /**< allocation failed: the writes are ignored */
};

/**
 * @brief Make room for n more bytes (the capacity doubles, from 4 KB).
 * @param b buffer (err set if the allocation fails)
 * @param n bytes needed
 */
static void need(struct buf *b, size_t n)
{
    uint8_t *p;
    size_t c;

    if (b->err || b->len + n <= b->cap) return;
    c = b->cap ? b->cap : 4096;
    while (c < b->len + n) c *= 2;
    p = realloc(b->p, c);
    if (!p) {
        b->err = 1;
        return;
    }
    b->p = p;
    b->cap = c;
}

/**
 * @brief Append bytes.
 * @param b buffer
 * @param d data
 * @param n bytes
 */
static void put(struct buf *b, const void *d, size_t n)
{
    need(b, n);
    if (b->err) return;
    memcpy(b->p + b->len, d, n);
    b->len += n;
}

/** @brief Append an 8 bit value. @param b buffer @param v value */
static void put8(struct buf *b, uint32_t v) { uint8_t c = v; put(b, &c, 1); }
/** @brief Append a 16 bit big endian value. @param b buffer @param v value */
static void put16(struct buf *b, uint32_t v) { uint8_t c[2] = { v >> 8, v }; put(b, c, 2); }
/** @brief Append a 24 bit big endian value. @param b buffer @param v value */
static void put24(struct buf *b, uint32_t v) { uint8_t c[3] = { v >> 16, v >> 8, v }; put(b, c, 3); }
/** @brief Append a 32 bit big endian value. @param b buffer @param v value */
static void put32(struct buf *b, uint32_t v) { uint8_t c[4] = { v >> 24, v >> 16, v >> 8, v }; put(b, c, 4); }
/** @brief Append n zero bytes. @param b buffer @param n bytes */
static void zeros(struct buf *b, size_t n) { while (n--) put8(b, 0); }

/**
 * @brief Start a box: size (filled in by end()) and type.
 * @param b    buffer
 * @param type 4 character type
 * @return offset of the box, for end()
 */
static size_t box(struct buf *b, const char *type)
{
    size_t at = b->len;

    put32(b, 0);
    put(b, type, 4);
    return at;
}

/**
 * @brief Start a full box: box() plus version and flags.
 * @param b       buffer
 * @param type    4 character type
 * @param version version of the box
 * @param flags   24 bit flags
 * @return offset of the box, for end()
 */
static size_t fullbox(struct buf *b, const char *type, int version, uint32_t flags)
{
    size_t at = box(b, type);

    put8(b, version);
    put24(b, flags);
    return at;
}

/**
 * @brief End a box: write its size.
 * @param b  buffer
 * @param at offset returned by box() or fullbox()
 */
static void end(struct buf *b, size_t at)
{
    uint32_t n = b->len - at;

    if (b->err) return;
    b->p[at] = n >> 24;
    b->p[at + 1] = n >> 16;
    b->p[at + 2] = n >> 8;
    b->p[at + 3] = n;
}

/** @brief Append the identity transformation matrix. @param b buffer */
static void matrix(struct buf *b)
{
    static const uint32_t m[9] = { 0x00010000, 0, 0, 0, 0x00010000, 0, 0, 0, 0x40000000 };
    int i;

    for (i = 0; i < 9; i++) put32(b, m[i]);
}

/* ------------------------------------------------------------------------ */
/* Sample tables                                                            */

/**
 * @brief Append a sample (duration 0, set later) to the tables of a track.
 * @param t    track
 * @param size bytes of the sample
 * @param off  offset of the sample in the file
 * @return 0, -1 if out of memory
 */
static int track_add(struct track *t, uint32_t size, uint32_t off)
{
    if (t->n == t->cap) {
        uint32_t c = t->cap ? t->cap * 2 : 1024;
        uint32_t *s = realloc(t->size, c * sizeof(uint32_t));
        if (!s) return -1;
        t->size = s;
        s = realloc(t->off, c * sizeof(uint32_t));
        if (!s) return -1;
        t->off = s;
        s = realloc(t->dur, c * sizeof(uint32_t));
        if (!s) return -1;
        t->dur = s;
        t->cap = c;
    }
    t->size[t->n] = size;
    t->off[t->n] = off;
    t->dur[t->n] = 0;
    t->n++;
    return 0;
}

/**
 * @brief Append a key sample to the sync table of a track.
 * @param t   track
 * @param num 1-based number of the sample
 * @return 0, -1 if out of memory
 */
static int track_sync(struct track *t, uint32_t num)
{
    if (t->nsync == t->capsync) {
        uint32_t c = t->capsync ? t->capsync * 2 : 64;
        uint32_t *s = realloc(t->sync, c * sizeof(uint32_t));
        if (!s) return -1;
        t->sync = s;
        t->capsync = c;
    }
    t->sync[t->nsync++] = num;
    return 0;
}

/** @brief Free the tables of a track and clear it. @param t track */
static void track_free(struct track *t)
{
    free(t->size);
    free(t->off);
    free(t->dur);
    free(t->sync);
    memset(t, 0, sizeof(*t));
}

/* ------------------------------------------------------------------------ */
/* File output                                                              */

/**
 * @brief Write to the file and advance the offset (nothing after an error).
 * @param m writer (err set on write errors)
 * @param d data
 * @param n bytes
 */
static void out(struct mp4mux *m, const void *d, size_t n)
{
    if (m->err) return;
    if (fwrite(d, 1, n, m->f) != n) m->err = 1;
    m->pos += n;
}

/**
 * @brief Copy of a memory block (at least 1 byte allocated, also when n <= 0).
 * @param p data
 * @param n bytes
 * @return the copy, NULL if out of memory
 */
static uint8_t *memdup_(const uint8_t *p, int n)
{
    uint8_t *d = malloc(n > 0 ? n : 1);

    if (d && n > 0) memcpy(d, p, n);
    return d;
}

/** @brief Create an MP4 file and write its header (ftyp and the start of mdat). */
struct mp4mux *mp4_open(const char *path, const struct mp4_video_cfg *v, const struct mp4_audio_cfg *a,
                        uint32_t creation)
{
    static const uint8_t ftyp[32] = {
        0, 0, 0, 32, 'f', 't', 'y', 'p', 'i', 's', 'o', 'm', 0, 0, 2, 0,
        'i', 's', 'o', 'm', 'i', 's', 'o', '2', 'a', 'v', 'c', '1', 'm', 'p', '4', '1'
    };
    static const uint8_t mdat[8] = { 0, 0, 0, 0, 'm', 'd', 'a', 't' };
    struct mp4mux *m = calloc(1, sizeof(*m));

    if (!m) return NULL;
    m->v = *v;
    m->vps = memdup_(v->vps, v->vps_len);
    m->sps = memdup_(v->sps, v->sps_len);
    m->pps = memdup_(v->pps, v->pps_len);
    if (a) m->a = *a;
    if (!m->a.codec || m->a.rate <= 0) m->a.codec = MP4_AUDIO_NONE;
    m->creation = creation;
    m->nominal = VIDEO_TS / (v->fps > 0 ? v->fps : 20);
    m->vt.timescale = VIDEO_TS;
    m->at.timescale = m->a.rate;
    m->f = fopen(path, "wb");
    if (!m->f || !m->vps || !m->sps || !m->pps) {
        mp4_abort(m);
        return NULL;
    }
    setvbuf(m->f, NULL, _IOFBF, 64 * 1024);
    out(m, ftyp, sizeof(ftyp));
    out(m, mdat, sizeof(mdat));
    if (m->err) {
        mp4_abort(m);
        return NULL;
    }
    return m;
}

/**
 * @brief Next start code (00 00 01) at or after p.
 * @param d   buffer
 * @param p   start offset
 * @param len bytes of the buffer
 * @return offset of the start code, len if none
 */
static uint32_t next_sc(const uint8_t *d, uint32_t p, uint32_t len)
{
    for (; p + 3 <= len; p++)
        if (d[p] == 0 && d[p + 1] == 0 && d[p + 2] == 1) return p;
    return len;
}

/**
 * @brief Run body for each NAL unit of an Annex B buffer (without start codes and trailing zeros).
 *
 * Empty NAL units are skipped.
 *
 * @param d    buffer
 * @param len  bytes of the buffer
 * @param nal  variable that receives the start of the NAL unit
 * @param nlen variable that receives its length
 * @param body statement run for each NAL unit
 */
#define FOR_EACH_NAL(d, len, nal, nlen, body) do {                              \
        uint32_t p_ = next_sc(d, 0, len), e_;                                   \
        while (p_ < len) {                                                      \
            p_ += 3;                                                            \
            e_ = next_sc(d, p_, len);                                           \
            nlen = e_ - p_;                                                     \
            while (nlen > 0 && d[p_ + nlen - 1] == 0 && e_ < len) nlen--;       \
            nal = d + p_;                                                       \
            if (nlen > 0) { body; }                                             \
            p_ = e_;                                                            \
        }                                                                       \
    } while (0)

/**
 * @brief NAL units not written to the samples.
 * @param m   writer (codec)
 * @param nal NAL unit
 * @return 1 for VPS, SPS, PPS (in the sample entry) and AUD, else 0
 */
static int skip_nal(const struct mp4mux *m, const uint8_t *nal)
{
    int t;

    if (m->v.hevc) {
        t = (nal[0] >> 1) & 0x3F;
        return t == 32 || t == 33 || t == 34 || t == 35;    /* VPS, SPS, PPS (in the sample entry), AUD */
    }
    t = nal[0] & 0x1F;
    return t == 7 || t == 8 || t == 9;
}

/** @brief Add one video frame in Annex B format (start codes). */
int mp4_video(struct mp4mux *m, const uint8_t *data, uint32_t len, int key, int64_t wall_ms)
{
    const uint8_t *nal;
    uint32_t nlen, size = 0, start = m->pos;
    uint8_t hdr[4];

    FOR_EACH_NAL(data, len, nal, nlen, if (!skip_nal(m, nal)) size += 4 + nlen);
    if (!size) return 0;

    if (m->vt.n) {
        /*
         * The times are those of the writes to fshare, ±10 ms from the capture:
         * nominal durations, corrected when the timeline is more than half a
         * frame away from the times (real frame rate, frames dropped by the encoder).
         */
        int64_t elapsed = (wall_ms - m->vt.first_wall) * (VIDEO_TS / 1000);
        int64_t d = elapsed - (int64_t) m->vt.total, n = m->nominal;

        if (d > n + n / 2 || d < n / 2) {
            if (d < n / 4) d = n / 4;
            if (d > 10 * n) d = 10 * n;             /* a jump of the clock */
        } else {
            d = n;
        }
        m->vt.dur[m->vt.n - 1] = d;
        m->vt.total += d;
    } else {
        m->vt.first_wall = wall_ms;
    }
    m->vt.last_wall = wall_ms;

    FOR_EACH_NAL(data, len, nal, nlen,
        if (!skip_nal(m, nal)) {
            hdr[0] = nlen >> 24; hdr[1] = nlen >> 16; hdr[2] = nlen >> 8; hdr[3] = nlen;
            out(m, hdr, 4);
            out(m, nal, nlen);
        });
    if (track_add(&m->vt, size, start) < 0) m->err = 1;
    if (key && track_sync(&m->vt, m->vt.n) < 0) m->err = 1;
    return m->err ? -1 : 0;
}

/** @brief Add one audio frame: raw AAC (no ADTS header) or G.711 bytes. */
int mp4_audio(struct mp4mux *m, const uint8_t *data, uint32_t len, int64_t wall_ms)
{
    uint32_t start = m->pos;

    if (m->a.codec == MP4_AUDIO_NONE || !len || !m->vt.n) return 0;     /* audio only after the first video */
    if (!m->at.n) m->at.first_wall = wall_ms;
    m->at.last_wall = wall_ms;
    out(m, data, len);
    if (track_add(&m->at, len, start) < 0) m->err = 1;
    if (m->a.codec == MP4_AUDIO_AAC) {
        m->at.dur[m->at.n - 1] = 1024;
        m->at.total += 1024;
    } else {
        m->at.total += len;
    }
    return m->err ? -1 : 0;
}

/** @brief Duration so far in ms (video track). */
int64_t mp4_duration(const struct mp4mux *m)
{
    return m->vt.n ? (int64_t) (m->vt.total + m->nominal) * 1000 / VIDEO_TS : 0;
}

/* ------------------------------------------------------------------------ */
/* moov                                                                     */

/**
 * @brief Remove the emulation prevention bytes (00 00 03) of the first n bytes of a NAL.
 * @param s   NAL unit
 * @param len bytes of s
 * @param d   destination
 * @param n   size of d
 * @return bytes written to d
 */
static int unescape(const uint8_t *s, int len, uint8_t *d, int n)
{
    int i, o = 0, zeros = 0;

    for (i = 0; i < len && o < n; i++) {
        if (zeros >= 2 && s[i] == 3) {
            zeros = 0;
            continue;
        }
        zeros = s[i] ? 0 : zeros + 1;
        d[o++] = s[i];
    }
    return o;
}

/**
 * @brief Write the avcC box (H.264 decoder configuration: profile and level from the SPS, SPS, PPS).
 * @param m writer
 * @param b buffer
 */
static void avcc(struct mp4mux *m, struct buf *b)
{
    size_t at = box(b, "avcC");

    put8(b, 1);
    put8(b, m->v.sps_len > 3 ? m->sps[1] : 0x42);       /* profile */
    put8(b, m->v.sps_len > 3 ? m->sps[2] : 0);          /* compatibility */
    put8(b, m->v.sps_len > 3 ? m->sps[3] : 0x1f);       /* level */
    put8(b, 0xFF);                                      /* 4 bytes NAL lengths */
    put8(b, 0xE1);                                      /* 1 SPS */
    put16(b, m->v.sps_len);
    put(b, m->sps, m->v.sps_len);
    put8(b, 1);                                         /* 1 PPS */
    put16(b, m->v.pps_len);
    put(b, m->pps, m->v.pps_len);
    end(b, at);
}

/**
 * @brief Write an array of the hvcC box with one NAL unit.
 * @param b    buffer
 * @param type NAL unit type
 * @param nal  NAL unit
 * @param len  bytes of the NAL unit
 */
static void hvcc_array(struct buf *b, int type, const uint8_t *nal, int len)
{
    put8(b, 0x80 | type);                               /* array_completeness */
    put16(b, 1);
    put16(b, len);
    put(b, nal, len);
}

/**
 * @brief Write the hvcC box (H.265 decoder configuration: profile_tier_level from the SPS, VPS, SPS, PPS).
 * @param m writer
 * @param b buffer
 */
static void hvcc(struct mp4mux *m, struct buf *b)
{
    uint8_t s[16] = { 0 };
    size_t at = box(b, "hvcC");

    /* SPS: 2 bytes NAL header, 1 byte (vps id, max sub layers, nesting), then 12 bytes general profile_tier_level */
    unescape(m->sps, m->v.sps_len, s, sizeof(s));
    put8(b, 1);
    put(b, s + 3, 12);                                  /* profile space/tier/idc, compat flags, constraints, level */
    put16(b, 0xF000);                                   /* min_spatial_segmentation_idc 0 */
    put8(b, 0xFC);                                      /* parallelismType 0 */
    put8(b, 0xFD);                                      /* chroma 4:2:0 */
    put8(b, 0xF8);                                      /* 8 bit luma */
    put8(b, 0xF8);                                      /* 8 bit chroma */
    put16(b, 0);                                        /* avgFrameRate */
    put8(b, 0x0F);                                      /* 1 temporal layer, nested, 4 bytes lengths */
    put8(b, 3);
    hvcc_array(b, 32, m->vps, m->v.vps_len);
    hvcc_array(b, 33, m->sps, m->v.sps_len);
    hvcc_array(b, 34, m->pps, m->v.pps_len);
    end(b, at);
}

/**
 * @brief Write the header of an MPEG-4 descriptor (one byte length).
 * @param b   buffer
 * @param tag descriptor tag
 * @param len bytes of the descriptor body
 */
static void descr(struct buf *b, int tag, int len)
{
    put8(b, tag);
    put8(b, len);
}

/**
 * @brief Write the esds box (AAC decoder configuration).
 * @param m writer
 * @param b buffer
 */
static void esds(struct mp4mux *m, struct buf *b)
{
    size_t at = fullbox(b, "esds", 0, 0);

    descr(b, 3, 3 + 2 + 13 + 2 + 2 + 3);                /* ES_Descriptor */
    put16(b, 1);                                        /* ES_ID */
    put8(b, 0);
    descr(b, 4, 13 + 2 + 2);                            /* DecoderConfigDescriptor */
    put8(b, 0x40);                                      /* MPEG-4 audio */
    put8(b, 0x15);                                      /* audio stream */
    put24(b, 0);                                        /* buffer size */
    put32(b, 0);                                        /* max bitrate */
    put32(b, 0);                                        /* average bitrate */
    descr(b, 5, 2);                                     /* DecoderSpecificInfo */
    put(b, m->a.asc, 2);
    descr(b, 6, 1);                                     /* SLConfigDescriptor */
    put8(b, 2);
    end(b, at);
}

/**
 * @brief Write the stsd box (sample entry: avc1/hvc1, mp4a, alaw or ulaw).
 * @param m     writer
 * @param b     buffer
 * @param video 1 = video track, 0 = audio track
 */
static void stsd(struct mp4mux *m, struct buf *b, int video)
{
    size_t at = fullbox(b, "stsd", 0, 0), e;

    put32(b, 1);
    if (video) {
        e = box(b, m->v.hevc ? "hvc1" : "avc1");
        zeros(b, 6);
        put16(b, 1);                                    /* data reference */
        zeros(b, 16);
        put16(b, m->v.width);
        put16(b, m->v.height);
        put32(b, 0x00480000);                           /* 72 dpi */
        put32(b, 0x00480000);
        put32(b, 0);
        put16(b, 1);                                    /* frames per sample */
        zeros(b, 32);                                   /* compressor name */
        put16(b, 0x18);                                 /* depth */
        put16(b, 0xFFFF);
        if (m->v.hevc) hvcc(m, b); else avcc(m, b);
        end(b, e);
    } else {
        e = box(b, m->a.codec == MP4_AUDIO_AAC ? "mp4a" : m->a.codec == MP4_AUDIO_ALAW ? "alaw" : "ulaw");
        zeros(b, 6);
        put16(b, 1);
        zeros(b, 8);
        put16(b, m->a.channels > 0 ? m->a.channels : 1);
        put16(b, 16);
        put16(b, 0);
        put16(b, 0);
        put32(b, (uint32_t) m->a.rate << 16);
        if (m->a.codec == MP4_AUDIO_AAC) esds(m, b);
        end(b, e);
    }
    end(b, at);
}

/**
 * @brief Write the stbl box (sample tables: stsd, stts, stss, stsc, stsz, stco).
 * @param m     writer
 * @param b     buffer
 * @param video 1 = video track, 0 = audio track
 */
static void stbl(struct mp4mux *m, struct buf *b, int video)
{
    struct track *t = video ? &m->vt : &m->at;
    int g711 = !video && m->a.codec != MP4_AUDIO_AAC;
    size_t at = box(b, "stbl"), x, cnt;
    uint32_t i, runs;

    stsd(m, b, video);

    /* stts: runs of equal durations */
    x = fullbox(b, "stts", 0, 0);
    if (g711) {
        put32(b, 1);
        put32(b, (uint32_t) t->total);
        put32(b, 1);
    } else {
        cnt = b->len;
        put32(b, 0);
        for (i = 0, runs = 0; i < t->n;) {
            uint32_t j = i;
            while (j < t->n && t->dur[j] == t->dur[i]) j++;
            put32(b, j - i);
            put32(b, t->dur[i]);
            runs++;
            i = j;
        }
        if (!b->err) {
            b->p[cnt] = runs >> 24; b->p[cnt + 1] = runs >> 16; b->p[cnt + 2] = runs >> 8; b->p[cnt + 3] = runs;
        }
    }
    end(b, x);

    if (video) {
        x = fullbox(b, "stss", 0, 0);
        put32(b, t->nsync);
        for (i = 0; i < t->nsync; i++) put32(b, t->sync[i]);
        end(b, x);
    }

    /* stsc: samples per chunk */
    x = fullbox(b, "stsc", 0, 0);
    if (g711) {
        cnt = b->len;
        put32(b, 0);
        for (i = 0, runs = 0; i < t->n; i++) {
            if (i && t->size[i] == t->size[i - 1]) continue;
            put32(b, i + 1);
            put32(b, t->size[i]);
            put32(b, 1);
            runs++;
        }
        if (!b->err) {
            b->p[cnt] = runs >> 24; b->p[cnt + 1] = runs >> 16; b->p[cnt + 2] = runs >> 8; b->p[cnt + 3] = runs;
        }
    } else {
        put32(b, 1);
        put32(b, 1);
        put32(b, 1);
        put32(b, 1);
    }
    end(b, x);

    x = fullbox(b, "stsz", 0, 0);
    if (g711) {
        put32(b, 1);
        put32(b, (uint32_t) t->total);
    } else {
        put32(b, 0);
        put32(b, t->n);
        for (i = 0; i < t->n; i++) put32(b, t->size[i]);
    }
    end(b, x);

    x = fullbox(b, "stco", 0, 0);
    put32(b, t->n);
    for (i = 0; i < t->n; i++) put32(b, t->off[i]);
    end(b, x);
    end(b, at);
}

/**
 * @brief Write the trak box of a track (with an edit list for an audio track that starts after the video).
 * @param m     writer
 * @param b     buffer
 * @param video 1 = video track, 0 = audio track
 */
static void trak(struct mp4mux *m, struct buf *b, int video)
{
    struct track *t = video ? &m->vt : &m->at;
    uint32_t ts = t->timescale, ctime = m->creation + MAC_EPOCH;
    uint64_t dur = video ? t->total + m->nominal : t->total;
    uint32_t mdur = (uint32_t) (dur * MOVIE_TS / ts), delay = 0;
    size_t at = box(b, "trak"), x, y, z;

    if (!video && t->first_wall > m->vt.first_wall) delay = t->first_wall - m->vt.first_wall;

    x = fullbox(b, "tkhd", 0, 3);                       /* enabled, in movie */
    put32(b, ctime);
    put32(b, ctime);
    put32(b, video ? 1 : 2);
    put32(b, 0);
    put32(b, mdur + delay);
    zeros(b, 8);
    put16(b, 0);                                        /* layer */
    put16(b, video ? 0 : 1);                            /* alternate group */
    put16(b, video ? 0 : 0x0100);                       /* volume */
    put16(b, 0);
    matrix(b);
    put32(b, video ? (uint32_t) m->v.width << 16 : 0);
    put32(b, video ? (uint32_t) m->v.height << 16 : 0);
    end(b, x);

    if (delay) {
        x = box(b, "edts");
        y = fullbox(b, "elst", 0, 0);
        put32(b, 2);
        put32(b, delay);                                /* empty edit: the audio starts later */
        put32(b, 0xFFFFFFFF);
        put32(b, 0x00010000);
        put32(b, mdur);
        put32(b, 0);
        put32(b, 0x00010000);
        end(b, y);
        end(b, x);
    }

    x = box(b, "mdia");
    y = fullbox(b, "mdhd", 0, 0);
    put32(b, ctime);
    put32(b, ctime);
    put32(b, ts);
    put32(b, (uint32_t) dur);
    put16(b, 0x55C4);                                   /* "und" */
    put16(b, 0);
    end(b, y);

    y = fullbox(b, "hdlr", 0, 0);
    put32(b, 0);
    put(b, video ? "vide" : "soun", 4);
    zeros(b, 12);
    put(b, video ? "VideoHandler" : "SoundHandler", 13);
    end(b, y);

    y = box(b, "minf");
    if (video) {
        z = fullbox(b, "vmhd", 0, 1);
        zeros(b, 8);
    } else {
        z = fullbox(b, "smhd", 0, 0);
        zeros(b, 4);
    }
    end(b, z);
    z = box(b, "dinf");
    {
        size_t r = fullbox(b, "dref", 0, 0), u;
        put32(b, 1);
        u = fullbox(b, "url ", 0, 1);                   /* data in this file */
        end(b, u);
        end(b, r);
    }
    end(b, z);
    stbl(m, b, video);
    end(b, y);
    end(b, x);
    end(b, at);
}

/** @brief Write moov and close. */
int mp4_close(struct mp4mux *m)
{
    struct buf b = { 0 };
    uint64_t mdat_size = m->pos - 32;
    uint8_t sz[4];
    uint32_t ctime = m->creation + MAC_EPOCH, dur;
    int audio = m->a.codec != MP4_AUDIO_NONE && m->at.n > 0, ret;
    size_t at, x;

    if (!m->vt.n || m->err || mdat_size > 0xFFFFFFFFULL) {
        mp4_abort(m);
        return -1;
    }
    m->vt.dur[m->vt.n - 1] = m->nominal;
    dur = (uint32_t) ((m->vt.total + m->nominal) * MOVIE_TS / VIDEO_TS);

    at = box(&b, "moov");
    x = fullbox(&b, "mvhd", 0, 0);
    put32(&b, ctime);
    put32(&b, ctime);
    put32(&b, MOVIE_TS);
    put32(&b, dur);
    put32(&b, 0x00010000);                              /* rate */
    put16(&b, 0x0100);                                  /* volume */
    zeros(&b, 10);
    matrix(&b);
    zeros(&b, 24);
    put32(&b, audio ? 3 : 2);                           /* next track id */
    end(&b, x);
    trak(m, &b, 1);
    if (audio) trak(m, &b, 0);
    end(&b, at);

    if (b.err) m->err = 1;
    out(m, b.p, b.len);
    free(b.p);
    sz[0] = mdat_size >> 24; sz[1] = mdat_size >> 16; sz[2] = mdat_size >> 8; sz[3] = mdat_size;
    if (!m->err && (fflush(m->f) != 0 || fseek(m->f, 32, SEEK_SET) != 0 || fwrite(sz, 1, 4, m->f) != 4 ||
                    fflush(m->f) != 0 || fsync(fileno(m->f)) != 0))
        m->err = 1;
    ret = m->err ? -1 : 0;
    if (fclose(m->f) != 0) ret = -1;
    m->f = NULL;
    mp4_abort(m);
    return ret;
}

/** @brief Close without moov and free the writer. */
void mp4_abort(struct mp4mux *m)
{
    if (!m) return;
    if (m->f) fclose(m->f);
    track_free(&m->vt);
    track_free(&m->at);
    free(m->vps);
    free(m->sps);
    free(m->pps);
    free(m);
}
