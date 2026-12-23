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
 * @file decode.c
 * @brief Input formats of talkd -> PCM s16 16 kHz mono.
 *
 * pcm   s16le, any rate, 1 or 2 channels (default 16 kHz mono)
 * alaw, ulaw  G.711 (default 8 kHz mono)
 * wav   RIFF header (PCM 16 bit, A-law, u-law), then as above
 * aac   ADTS frames, decoded with libaw_aacdec.so of the firmware
 *       Allwinner build of the Helix fixed point decoder;
 *       loaded with dlopen, so talkd works without it)
 * auto  wav if "RIFF", aac if the ADTS sync word, else pcm
 *
 * Stereo is mixed to mono, other rates are resampled to 16 kHz by linear
 * interpolation (enough for voice and prompts).
 */

#include <dlfcn.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

#include "decode.h"

#define TMP_SAMPLES 4096            /**< one AAC frame: 2048 samples x 2 channels (SBR) */

/** @brief Codec names, indexed by enum codec. */
static const char *const names[] = { "auto", "pcm", "alaw", "ulaw", "aac", "wav" };

/** @brief Codec name -> enum (linear search in names[]). */
int codec_parse(const char *name)
{
    size_t i;

    for (i = 0; i < sizeof(names) / sizeof(names[0]); i++)
        if (!strcasecmp(name, names[i])) return i;
    return -1;
}

/** @brief Enum -> codec name. */
const char *codec_name(int c)
{
    return (c >= 0 && c < (int) (sizeof(names) / sizeof(names[0]))) ? names[c] : "?";
}

/* ------------------------------------------------------------------------ */
/* AAC: Helix API of libaw_aacdec.so                                        */

/** @brief Information on the last decoded frame (AACGetLastFrameInfo() of the Helix API). */
typedef struct {
    int bitRate, nChans, sampRateCore, sampRateOut, bitsPerSample, outputSamps, profile, tnsUsed, pnsUsed;
} AACFrameInfo;

/** @brief Handle of libaw_aacdec.so, NULL if not loaded. */
static void *aac_lib;
/** @brief AACInitDecoder(): new decoder. */
static void *(*p_init)(void);
/** @brief AACFreeDecoder(). */
static void (*p_free)(void *);
/** @brief AACDecode(): one frame; 0 on success. */
static int (*p_decode)(void *, unsigned char **, int *, short *);
/** @brief AACGetLastFrameInfo(). */
static void (*p_info)(void *, AACFrameInfo *);

/** @brief libaw_aacdec paths */
static const char *const paths[] = { "/home/qigan/lib/libaw_aacdec.so", "libaw_aacdec.so" };

/** @brief Load libaw_aacdec.so with dlopen (once) and resolve the Helix functions. */
int aac_available(void)
{
    size_t i;

    if (aac_lib) return 0;
    for (i = 0; i < 2 && !aac_lib; i++) aac_lib = dlopen(paths[i], RTLD_NOW);
    if (!aac_lib) return -1;
    p_init = (void *(*)(void)) dlsym(aac_lib, "AACInitDecoder");
    p_free = (void (*)(void *)) dlsym(aac_lib, "AACFreeDecoder");
    p_decode = (int (*)(void *, unsigned char **, int *, short *)) dlsym(aac_lib, "AACDecode");
    p_info = (void (*)(void *, AACFrameInfo *)) dlsym(aac_lib, "AACGetLastFrameInfo");
    if (!p_init || !p_free || !p_decode || !p_info) {
        dlclose(aac_lib);
        aac_lib = NULL;
        return -1;
    }
    return 0;
}

/* ------------------------------------------------------------------------ */
/* G.711                                                                    */

/**
 * @brief G.711 A-law sample -> linear.
 * @param a A-law byte
 * @return the linear sample
 */
static int16_t alaw2lin(uint8_t a)
{
    int t, seg;

    a ^= 0x55;
    t = (a & 0x0f) << 4;
    seg = (a & 0x70) >> 4;
    if (seg == 0) t += 8;
    else if (seg == 1) t += 0x108;
    else t = (t + 0x108) << (seg - 1);
    return (a & 0x80) ? t : -t;
}

/**
 * @brief G.711 u-law sample -> linear.
 * @param u u-law byte
 * @return the linear sample
 */
static int16_t ulaw2lin(uint8_t u)
{
    int t;

    u = ~u;
    t = ((u & 0x0f) << 3) + 0x84;
    t <<= (u & 0x70) >> 4;
    return (u & 0x80) ? (0x84 - t) : (t - 0x84);
}

/* ------------------------------------------------------------------------ */

/** @brief Initialize a decoder. */
void dec_init(struct decoder *d, enum codec c, int rate, int ch)
{
    memset(d, 0, sizeof(*d));
    d->codec = c;
    d->rate = rate > 0 ? rate : ((c == C_ALAW || c == C_ULAW) ? 8000 : OUT_RATE);
    d->ch = ch == 2 ? 2 : 1;
}

/** @brief Free the AAC decoder of a decoder. */
void dec_free(struct decoder *d)
{
    if (d->aac) p_free(d->aac);
    d->aac = NULL;
}

/** @brief Bytes the decoder can still take. */
size_t dec_space(const struct decoder *d)
{
    return sizeof(d->in) - d->in_len;
}

/** @brief Format guessed from the first bytes of a file and from its extension. */
enum codec codec_guess(const uint8_t *b, size_t n, const char *path)
{
    const char *ext = path ? strrchr(path, '.') : NULL;

    if (n >= 4 && !memcmp(b, "RIFF", 4)) return C_WAV;
    if (n >= 2 && b[0] == 0xff && (b[1] & 0xf6) == 0xf0) return C_AAC;
    if (ext && (!strcasecmp(ext, ".alaw") || !strcasecmp(ext, ".al"))) return C_ALAW;
    if (ext && (!strcasecmp(ext, ".ulaw") || !strcasecmp(ext, ".ul"))) return C_ULAW;
    return C_PCM;
}

/**
 * @brief Linear resampling of n mono samples at d->rate to OUT_RATE.
 *
 * The state (position, last sample of the previous block) is kept in d, so
 * consecutive blocks join without gaps. At OUT_RATE the samples are copied.
 *
 * @param d   decoder (rate and resampler state)
 * @param x   input samples
 * @param n   number of input samples
 * @param out output (room for the output of n samples)
 * @return the number of output samples
 */
static size_t resample(struct decoder *d, const int16_t *x, size_t n, int16_t *out)
{
    uint32_t step;
    size_t k = 0, i;
    int a, b;

    if (n == 0) return 0;
    if (d->rate == OUT_RATE) {
        memcpy(out, x, n * 2);
        return n;
    }
    if (!d->have_last) {            /* virtual sample 0 = previous block's last */
        d->last = x[0];
        d->have_last = 1;
        d->pos = 0;
    }
    step = (uint32_t) (((uint64_t) d->rate << 16) / OUT_RATE);
    while ((d->pos >> 16) + 1 <= n) {
        i = d->pos >> 16;
        a = i == 0 ? d->last : x[i - 1];
        b = x[i];
        out[k++] = a + (((b - a) * (int) (d->pos & 0xffff)) >> 16);
        d->pos += step;
    }
    d->pos -= (uint32_t) n << 16;
    d->last = x[n - 1];
    return k;
}

/**
 * @brief Parse the WAV header in d->in.
 *
 * Accepts PCM 16 bit, A-law and u-law, 4000-96000 Hz; sets codec, rate and
 * channels of d.
 *
 * @param d decoder
 * @return 1 = done (codec set, header removed), 0 = need more, -1 = bad
 */
static int wav_header(struct decoder *d)
{
    size_t p = 12, sz;
    int fmt_ok = 0, fmt = 0, bits = 16;

    if (d->in_len < 12) return 0;
    if (memcmp(d->in, "RIFF", 4) || memcmp(d->in + 8, "WAVE", 4)) return -1;
    while (p + 8 <= d->in_len) {
        sz = d->in[p + 4] | d->in[p + 5] << 8 | d->in[p + 6] << 16 | (size_t) d->in[p + 7] << 24;
        if (!memcmp(d->in + p, "fmt ", 4)) {
            if (p + 8 + 16 > d->in_len) return 0;
            fmt = d->in[p + 8] | d->in[p + 9] << 8;
            d->ch = d->in[p + 10] == 2 ? 2 : 1;
            d->rate = d->in[p + 12] | d->in[p + 13] << 8 | d->in[p + 14] << 16 | d->in[p + 15] << 24;
            bits = d->in[p + 22] | d->in[p + 23] << 8;
            fmt_ok = 1;
        } else if (!memcmp(d->in + p, "data", 4)) {
            if (!fmt_ok) return -1;
            if (fmt == 1 || fmt == 0xfffe) {
                if (bits != 16) return -1;
                d->codec = C_PCM;
            } else if (fmt == 6) {
                d->codec = C_ALAW;
            } else if (fmt == 7) {
                d->codec = C_ULAW;
            } else {
                return -1;
            }
            if (d->rate < 4000 || d->rate > 96000) return -1;
            p += 8;
            memmove(d->in, d->in + p, d->in_len - p);
            d->in_len -= p;
            return 1;
        }
        p += 8 + sz + (sz & 1);
    }
    return d->in_len >= sizeof(d->in) ? -1 : 0;
}

/**
 * @brief Decode one AAC frame from d->in into tmp (mono).
 *
 * Skips to the ADTS sync word, decodes the frame and removes it from d->in;
 * sets d->rate to the output rate of the stream, mixes stereo to mono. If the
 * decoder can't be created d->error is set and 0 returned.
 *
 * @param d   decoder
 * @param tmp output, TMP_SAMPLES samples
 * @return the number of samples, 0 = need more input, -1 = error (bad frame, skipped)
 */
static int aac_frame(struct decoder *d, int16_t *tmp)
{
    static short pcm[TMP_SAMPLES];
    AACFrameInfo fi;
    unsigned char *p;
    size_t i, len;
    int left, n;

    for (i = 0; i + 1 < d->in_len; i++)                    /* ADTS sync word */
        if (d->in[i] == 0xff && (d->in[i + 1] & 0xf6) == 0xf0) break;
    if (i) {
        memmove(d->in, d->in + i, d->in_len - i);
        d->in_len -= i;
    }
    if (d->in_len < 7) return 0;
    len = (d->in[3] & 3) << 11 | d->in[4] << 3 | d->in[5] >> 5;
    if (len < 7) {                                          /* not a header: skip the byte */
        memmove(d->in, d->in + 1, --d->in_len);
        return -1;
    }
    if (d->in_len < len) return 0;
    if (!d->aac && !(d->aac = p_init())) {
        d->error = 1;
        return 0;
    }
    p = d->in;
    left = len;
    n = p_decode(d->aac, &p, &left, pcm);
    memmove(d->in, d->in + len, d->in_len - len);
    d->in_len -= len;
    if (n != 0) return -1;
    p_info(d->aac, &fi);
    if (fi.nChans < 1 || fi.nChans > 2 || fi.outputSamps <= 0 || fi.outputSamps > TMP_SAMPLES) return -1;
    d->rate = fi.sampRateOut;
    n = fi.outputSamps / fi.nChans;
    for (i = 0; i < (size_t) n; i++)
        tmp[i] = fi.nChans == 2 ? (pcm[2 * i] + pcm[2 * i + 1]) / 2 : pcm[i];
    return n;
}

/** @brief Feed input bytes and decode as many output samples as fit in out. */
size_t dec_feed(struct decoder *d, const uint8_t *data, size_t n, int16_t *out, size_t max)
{
    static int16_t tmp[TMP_SAMPLES];
    size_t done = 0, i, frames, bps;
    int r;

    if (n > dec_space(d)) n = dec_space(d);
    if (n) memcpy(d->in + d->in_len, data, n);
    d->in_len += n;

    if (d->codec == C_AUTO) {
        if (d->in_len < 4) return 0;
        d->codec = codec_guess(d->in, d->in_len, NULL);
    }
    if (d->codec == C_WAV) {
        r = wav_header(d);
        if (r <= 0) {
            if (r < 0) d->error = 1;
            return 0;
        }
    }
    if (d->codec == C_AAC && aac_available() != 0) {
        d->error = 1;
        return 0;
    }
    for (;;) {
        /* room for the worst case of the next block (8 kHz -> 16 kHz doubles it) */
        if (max - done < 2 * TMP_SAMPLES + 2) break;
        if (d->codec == C_AAC) {
            r = aac_frame(d, tmp);
            if (r == 0) break;
            if (r < 0) continue;
            frames = r;
        } else {
            bps = (d->codec == C_PCM ? 2 : 1) * d->ch;      /* bytes per input frame */
            frames = d->in_len / bps;
            if (frames > TMP_SAMPLES) frames = TMP_SAMPLES;
            if (frames == 0) break;
            for (i = 0; i < frames; i++) {
                const uint8_t *s = d->in + i * bps;
                int v0, v1;
                if (d->codec == C_PCM) {
                    v0 = (int16_t) (s[0] | s[1] << 8);
                    v1 = d->ch == 2 ? (int16_t) (s[2] | s[3] << 8) : v0;
                } else if (d->codec == C_ALAW) {
                    v0 = alaw2lin(s[0]);
                    v1 = d->ch == 2 ? alaw2lin(s[1]) : v0;
                } else {
                    v0 = ulaw2lin(s[0]);
                    v1 = d->ch == 2 ? ulaw2lin(s[1]) : v0;
                }
                tmp[i] = (v0 + v1) / 2;
            }
            memmove(d->in, d->in + frames * bps, d->in_len - frames * bps);
            d->in_len -= frames * bps;
        }
        done += resample(d, tmp, frames, out + done);
    }
    return done;
}
