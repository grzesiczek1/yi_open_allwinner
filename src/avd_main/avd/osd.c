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
 * @file osd.c
 * @brief OSD on the video streams.
 *
 * MPP overlay regions (RGN) attached to the encoder channels, the bitmap fonts of
 * the firmware (iso8859-1-24x48.bin for the main stream, -8x16.bin for the sub
 * stream), date and time "%Y/%m/%d %H:%M:%S" at (48, 48) on the main stream and
 * (16, 16) on the sub stream, updated every second.
 *
 * Here:
 *   - fonts compiled in (font_text.h: DejaVu Sans, mkfont.py; 256 Latin-1 glyphs,
 *     1 bit per pixel, rows MSB first, cap height 32 and 11 pixels);
 *   - date and time (osd.time_format) in the corner osd.time_position (default upper
 *     left), white with a black outline so it
 *     reads on any background; proportional spacing (the glyphs are left aligned
 *     in fixed cells); every glyph with its outline is rendered once and then copied;
 *   - ':' with room on both sides (digit width / 4), else it sticks to the digits;
 *   - watermark (osd.watermark) in the corner osd.position (upper-left, upper-right,
 *     lower-right, lower-left), at the same margin as the time; left out if it would
 *     cover the time (same corner, or too wide): "image" = osd.logo, PNG (inflated
 *     with the zlib of the firmware, loaded with dlopen) or BMP (32 bit with alpha,
 *     24 bit with magenta = transparent), scaled down for the sub stream; "text" =
 *     osd.text; "off" = nothing.
 *   - pixel format: the encoder takes ARGB1555 or ARGB8888 (mpi_venc.c; the ARGB4444
 *     named in mm_comm_region.h is not handled: tried, the overlay comes out as a grey
 *     plate). ARGB1555 (1 bit alpha, 5 bit colours), or ARGB8888 (8 bit
 *     alpha and colours) when the logo has semi-transparent pixels. One format per
 *     channel (argb_type of the encoder): drawing is always in ARGB8888, converted
 *     to ARGB1555 when that is the format.
 * Time zone: osd.timezone (POSIX TZ string, e.g. CET-1CEST,M3.5.0,M10.5.0/3), for
 * the OSD only, parsed here; empty = the process's ($TZ, exported at boot by
 * system.sh; started without it, system.timezone of system.json).
 */

#define _GNU_SOURCE
#include <dlfcn.h>
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/prctl.h>
#include <time.h>

#include <mm_common.h>
#include <mm_comm_region.h>
#include <mm_comm_video.h>
#include <mpi_region.h>

#include "osd.h"
#include "font_text.h"

/** @brief Region handles: 20 + 2 * stream + (0 time, 1 watermark). */
#define HANDLE_BASE     20
/** @brief Maximum number of characters of a text. */
#define MAX_TEXT        64
/** @brief Maximum width of the logo. */
#define LOGO_MAX_W      640
/** @brief Maximum height of the logo. */
#define LOGO_MAX_H      320

/**
 * @brief A bitmap font (1 bit per pixel, rows MSB first) with its spacing.
 *
 * Proportional spacing: the glyphs are left aligned in fixed cells, a narrow
 * one ('i', ':') would leave a hole. Each glyph advances by its inked width
 * plus gap; digits all by the widest one, so the time doesn't move.
 */
struct font {
    int w, h, bpr;                      /**< glyph size, bytes per row */
    uint8_t *data;                      /**< the 256 glyphs */
    int16_t left[256], width[256];      /**< inked columns */
    int gap, space, digit, pad;         /**< advance gap, width of space, width of the digits; pad: outline width */
    /** glyphs with their outline, rendered on first use: (w + 2 pad) x (h + 2 pad)
     * cells, 0 = nothing, 1 = outline, 2 = glyph */
    uint8_t *cache[256];
};

/** @brief Bitmap of a region. */
struct canvas {
    int w, h;                           /**< size (multiples of 16) */
    uint32_t *px;                       /**< ARGB8888 */
    uint16_t *px16;                     /**< ARGB1555 copy for the encoder */
};

/** @brief Configuration (copy). */
static struct osd_cfg cfg;
/** @brief font_text.h: 0 = big (main), 1 = small (sub). */
static struct font fonts[2];
/** @brief Canvases of the time and of the watermark, per stream. */
static struct canvas time_cv[2], wm_cv[2];
/** @brief Regions created, per stream. */
static int time_on[2], wm_on[2];
/** @brief Positions of the regions. */
static int time_x[2], time_y[2], wm_x[2], wm_y[2];
/** @brief Names of the corners (OSD_UPPER_LEFT...). */
static const char *const pos_name[] = { "upper-left", "upper-right", "lower-right", "lower-left" };
/** @brief The time is right aligned in its canvas (right corner). */
#define TIME_RIGHT (cfg.time_position == OSD_UPPER_RIGHT || cfg.time_position == OSD_LOWER_RIGHT)
/** @brief Regions vs snapshot. */
static pthread_mutex_t rgn_lock = PTHREAD_MUTEX_INITIALIZER;
/** @brief Thread that updates the time. */
static pthread_t th;
/** @brief The time thread runs. */
static volatile int running;
/** @brief Pixel format of the regions: ARGB1555, or ARGB8888 for a semi-transparent logo. */
static PIXEL_FORMAT_E pixfmt = MM_PIXEL_FORMAT_RGB_1555;
/** @brief Glyph colour. */
#define C_WHITE 0xffffffffu
/** @brief Outline colour. */
#define C_BLACK 0xff000000u

/**
 * @brief Round v up to a multiple of a.
 * @param v value
 * @param a alignment
 * @return v rounded up
 */
static int align(int v, int a)
{
    return (v + a - 1) / a * a;
}

/* ------------------------------------------------------------------------ */
/* Fonts                                                                    */

/**
 * @brief Inked columns of every glyph, spacing.
 * @param f font (data, w, h, bpr set)
 */
static void font_measure(struct font *f)
{
    int c, x, y, l, r;

    for (c = 0; c < 256; c++) {
        const uint8_t *g = f->data + (size_t) c * f->bpr * f->h;
        l = f->w;
        r = -1;
        for (y = 0; y < f->h; y++)
            for (x = 0; x < f->w; x++)
                if (g[y * f->bpr + x / 8] & (0x80 >> (x % 8))) {
                    if (x < l) l = x;
                    if (x > r) r = x;
                }
        f->left[c] = r < 0 ? 0 : l;
        f->width[c] = r < 0 ? 0 : r - l + 1;
    }
    f->gap = f->h >= 32 ? 3 : 1;
    f->space = f->h / 4;
    for (c = '0'; c <= '9'; c++)
        if (f->width[c] > f->digit) f->digit = f->width[c];
}

/**
 * @brief Font compiled in (font_text.h).
 * @param f    font to set up
 * @param data the 256 glyphs
 * @param w    glyph width
 * @param h    glyph height
 * @param pad  outline width
 * @return 0, or -1 if out of memory
 */
static int font_mem(struct font *f, const uint8_t *data, int w, int h, int pad)
{
    size_t size;

    memset(f, 0, sizeof(*f));
    f->w = w;
    f->h = h;
    f->bpr = (w + 7) / 8;
    f->pad = pad;
    size = 256 * (size_t) f->bpr * h;
    if (!(f->data = malloc(size))) return -1;
    memcpy(f->data, data, size);
    font_measure(f);
    return 0;
}

/**
 * @brief Free the data and the glyph cache of a font.
 * @param f font
 */
static void font_free(struct font *f)
{
    int c;

    for (c = 0; c < 256; c++) free(f->cache[c]);
    free(f->data);
    memset(f, 0, sizeof(*f));
}

/**
 * @brief The glyph with its outline (rendered once per glyph).
 * @param f font
 * @param c character (Latin-1)
 * @return (w + 2 pad) x (h + 2 pad) cells, 0 = nothing, 1 = outline, 2 = glyph; NULL if out of memory
 */
static const uint8_t *glyph(struct font *f, unsigned char c)
{
    int cw = f->w + 2 * f->pad, ch = f->h + 2 * f->pad, x, y, dx, dy;
    const uint8_t *g = f->data + (size_t) c * f->bpr * f->h;
    uint8_t *m;

    if (f->cache[c]) return f->cache[c];
    m = calloc((size_t) cw * ch, 1);
    if (!m) return NULL;
    for (y = 0; y < f->h; y++)
        for (x = 0; x < f->w; x++) {
            if (!(g[y * f->bpr + x / 8] & (0x80 >> (x % 8)))) continue;
            for (dy = -f->pad; dy <= f->pad; dy++)
                for (dx = -f->pad; dx <= f->pad; dx++) {
                    uint8_t *q = &m[(y + f->pad + dy) * cw + x + f->pad + dx];
                    if (!*q) *q = 1;
                }
        }
    for (y = 0; y < f->h; y++)
        for (x = 0; x < f->w; x++)
            if (g[y * f->bpr + x / 8] & (0x80 >> (x % 8))) m[(y + f->pad) * cw + x + f->pad] = 2;
    f->cache[c] = m;
    return m;
}

/**
 * @brief Advance of a glyph and its x offset inside the advance.
 * @param f   font
 * @param c   character (Latin-1)
 * @param ofs receives the x offset of the glyph cell inside the advance
 * @return the advance in pixels
 */
static int glyph_adv(const struct font *f, unsigned char c, int *ofs)
{
    if (c >= '0' && c <= '9') {
        *ofs = (f->digit - f->width[c]) / 2 - f->left[c];   /* centred in the digit width */
        return f->digit + f->gap;
    }
    if (f->width[c] == 0) {             /* space and empty glyphs */
        *ofs = 0;
        return f->space;
    }
    if (c == ':') {                     /* room on both sides: the gap alone sticks it to the digits */
        int extra = f->digit / 4;
        *ofs = extra - f->left[c];
        return f->width[c] + f->gap + 2 * extra;
    }
    *ofs = -f->left[c];
    return f->width[c] + f->gap;
}

/**
 * @brief UTF-8 to Latin-1 (the characters of the fonts); others become '?'.
 * @param s   UTF-8 text
 * @param out Latin-1 text (not terminated)
 * @param max size of out
 * @return number of characters in out
 */
static int latin1(const char *s, unsigned char *out, int max)
{
    const unsigned char *p = (const unsigned char *) s;
    int n = 0;

    while (*p && n < max) {
        if (*p < 0x80) {
            out[n++] = *p++;
        } else if ((*p & 0xe0) == 0xc0 && (p[1] & 0xc0) == 0x80) {
            unsigned c = ((p[0] & 0x1f) << 6) | (p[1] & 0x3f);
            out[n++] = c < 256 ? c : '?';
            p += 2;
        } else {
            out[n++] = '?';
            p++;
            while ((*p & 0xc0) == 0x80) p++;
        }
    }
    return n;
}

/**
 * @brief Allocate a canvas (cleared), size rounded up to multiples of 16.
 * @param c canvas
 * @param w width
 * @param h height
 * @return 0, or -1 if out of memory
 */
static int canvas_alloc(struct canvas *c, int w, int h)
{
    c->w = align(w, 16);
    c->h = align(h, 16);
    c->px = calloc((size_t) c->w * c->h, 4);
    c->px16 = calloc((size_t) c->w * c->h, 2);
    return c->px && c->px16 ? 0 : -1;
}

/**
 * @brief Width in pixels of a text (with the outline).
 * @param f font
 * @param s UTF-8 text
 * @return width in pixels
 */
static int text_width(const struct font *f, const char *s)
{
    unsigned char t[MAX_TEXT];
    int n = latin1(s, t, MAX_TEXT), i, w = 0, ofs;

    for (i = 0; i < n; i++) w += glyph_adv(f, t[i], &ofs);
    return w + 2 * f->pad;
}

/**
 * @brief Text left or right aligned in the canvas (cleared first).
 *
 * The outline doesn't cover the glyphs next to it.
 *
 * @param c     canvas
 * @param f     font
 * @param s     UTF-8 text
 * @param right right aligned (the time in a right corner: the canvas has room for more glyphs)
 */
static void draw_text(struct canvas *c, struct font *f, const char *s, int right)
{
    unsigned char t[MAX_TEXT];
    int n = latin1(s, t, MAX_TEXT), i, x, y, cx, ofs, adv, cw = f->w + 2 * f->pad, ch = f->h + 2 * f->pad;

    memset(c->px, 0, (size_t) c->w * c->h * 4);
    cx = right ? c->w - text_width(f, s) : 0;
    for (i = 0; i < n; i++, cx += adv) {
        const uint8_t *m = glyph(f, t[i]);
        adv = glyph_adv(f, t[i], &ofs);
        if (!m) continue;
        for (y = 0; y < ch && y < c->h; y++) {
            uint32_t *row = c->px + y * c->w;
            for (x = 0; x < cw; x++) {
                int px = cx + ofs + x;
                if (px < 0 || px >= c->w || !m[y * cw + x]) continue;
                if (m[y * cw + x] == 2) row[px] = C_WHITE;
                else if (!row[px]) row[px] = C_BLACK;
            }
        }
    }
}

/* ------------------------------------------------------------------------ */
/* Logo: PNG or BMP -> 8 bit ARGB                                           */

/** @brief A decoded image. */
struct image {
    int w, h;                           /**< size */
    uint32_t *argb;                     /**< pixels, 8 bit ARGB */
};

/** @brief Read a 32 bit little endian value. @param p data @return the value */
static uint32_t rd32(const uint8_t *p) { return p[0] | p[1] << 8 | p[2] << 16 | (uint32_t) p[3] << 24; }
/** @brief Read a 32 bit big endian value. @param p data @return the value */
static uint32_t rd32be(const uint8_t *p) { return (uint32_t) p[0] << 24 | p[1] << 16 | p[2] << 8 | p[3]; }
/** @brief Read a 16 bit little endian value. @param p data @return the value */
static uint16_t rd16(const uint8_t *p) { return p[0] | p[1] << 8; }

/**
 * @brief Read a whole file (less than 16 MB) into memory.
 * @param path file
 * @param len  receives the size
 * @return the data (to free), NULL on errors
 */
static uint8_t *file_read(const char *path, size_t *len)
{
    FILE *fp = fopen(path, "rb");
    uint8_t *d = NULL;
    long n;

    if (!fp) return NULL;
    if (fseek(fp, 0, SEEK_END) == 0 && (n = ftell(fp)) > 0 && n < 16 * 1024 * 1024 &&
        fseek(fp, 0, SEEK_SET) == 0 && (d = malloc(n)) && fread(d, 1, n, fp) == (size_t) n) {
        *len = n;
    } else {
        free(d);
        d = NULL;
    }
    fclose(fp);
    return d;
}

/**
 * @brief Check the size of the logo (at most LOGO_MAX_W x LOGO_MAX_H), with an error message.
 * @param path file, for the message
 * @param w    width
 * @param h    height
 * @return 1 if valid, else 0
 */
static int size_ok(const char *path, int w, int h)
{
    if (w > 0 && h > 0 && w <= LOGO_MAX_W && h <= LOGO_MAX_H) return 1;
    fprintf(stderr, "osd: %s: %dx%d, at most %dx%d\n", path, w, h, LOGO_MAX_W, LOGO_MAX_H);
    return 0;
}

/**
 * @brief One channel through a BMP bit mask, to 8 bit.
 * @param v    pixel
 * @param mask bit mask of the channel
 * @return the channel, 0..255 (0 if the mask is 0)
 */
static unsigned mask_get(uint32_t v, uint32_t mask)
{
    unsigned shift = 0, bits = 0;

    if (!mask) return 0;
    while (!(mask & 1)) {
        mask >>= 1;
        shift++;
    }
    while (mask & 1) {
        mask >>= 1;
        bits++;
    }
    v = (v >> shift) & ((1u << bits) - 1);
    return bits >= 8 ? v >> (bits - 8) : v * 255 / ((1u << bits) - 1);
}

/**
 * @brief Decode a BMP: 24 bit (magenta = transparent) or 32 bit (BI_RGB or BI_BITFIELDS, with alpha).
 * @param path file, for the messages
 * @param d    file data
 * @param len  size of the data
 * @param im   receives the image
 * @return 0, or -1 if not supported or invalid
 */
static int bmp_decode(const char *path, const uint8_t *d, size_t len, struct image *im)
{
    uint32_t off, comp, hs, rm = 0xff0000, gm = 0xff00, bm = 0xff, am = 0;
    int32_t w, h;
    int bpp, top_down, stride, x, y, any_alpha = 0;

    if (len < 54) return -1;
    off = rd32(d + 10);
    hs = rd32(d + 14);
    w = (int32_t) rd32(d + 18);
    h = (int32_t) rd32(d + 22);
    bpp = rd16(d + 28);
    comp = rd32(d + 30);
    top_down = h < 0;
    if (top_down) h = -h;
    if (!size_ok(path, w, h)) return -1;
    if (!((bpp == 24 && comp == 0) || (bpp == 32 && (comp == 0 || comp == 3)))) return -1;
    if (comp == 3) {                    /* BI_BITFIELDS: masks after the 40 byte header */
        if (len < 66) return -1;
        rm = rd32(d + 54);
        gm = rd32(d + 58);
        bm = rd32(d + 62);
        if (hs >= 56 && len >= 70) am = rd32(d + 66);
    } else if (bpp == 32) {
        am = 0xff000000;                /* BI_RGB: the 4th byte is the alpha if it is used */
    }
    stride = (w * (bpp / 8) + 3) & ~3;
    if (off + (size_t) stride * h > len) return -1;
    im->argb = malloc((size_t) w * h * 4);
    if (!im->argb) return -1;
    im->w = w;
    im->h = h;
    for (y = 0; y < h; y++) {
        const uint8_t *row = d + off + (size_t) (top_down ? y : h - 1 - y) * stride;
        for (x = 0; x < w; x++) {
            uint32_t a, r, g, b;
            if (bpp == 32) {
                uint32_t v = rd32(row + x * 4);
                r = mask_get(v, rm);
                g = mask_get(v, gm);
                b = mask_get(v, bm);
                a = am ? mask_get(v, am) : 255;
                if (a) any_alpha = 1;
            } else {
                b = row[x * 3];
                g = row[x * 3 + 1];
                r = row[x * 3 + 2];
                a = (r == 255 && g == 0 && b == 255) ? 0 : 255;    /* magenta = transparent */
            }
            im->argb[y * w + x] = a << 24 | r << 16 | g << 8 | b;
        }
    }
    if (bpp == 32 && comp == 0 && !any_alpha)       /* 32 bit without alpha: all opaque */
        for (x = 0; x < w * h; x++) im->argb[x] |= 0xff000000;
    return 0;
}

/**
 * @brief PNG Paeth predictor.
 * @param a left
 * @param b above
 * @param c upper left
 * @return the predictor
 */
static int paeth(int a, int b, int c)
{
    int p = a + b - c, pa = abs(p - a), pb = abs(p - b), pc = abs(p - c);

    return (pa <= pb && pa <= pc) ? a : (pb <= pc ? b : c);
}

/**
 * @brief Decode a PNG: 8 bit grey, grey+alpha, RGB, RGBA; palette 1/2/4/8 bit with tRNS; no interlace.
 *
 * Inflated with uncompress() of the zlib of the firmware (libz.so.1, loaded
 * with dlopen on first use).
 *
 * @param path file, for the messages
 * @param d    file data
 * @param len  size of the data
 * @param im   receives the image
 * @return 0, or -1 if not supported or invalid
 */
static int png_decode(const char *path, const uint8_t *d, size_t len, struct image *im)
{
    static int (*p_uncompress)(uint8_t *, unsigned long *, const uint8_t *, unsigned long);
    uint8_t *idat = NULL, *raw = NULL, pal[256][4];
    size_t idat_len = 0, p = 8;
    unsigned long raw_len;
    int w = 0, h = 0, depth = 0, type = -1, interlace = 0, ch, bpp, stride, x, y, ret = -1, npal = 0;

    if (!p_uncompress) {
        void *z = dlopen("libz.so.1", RTLD_NOW);
        if (z) p_uncompress = (int (*)(uint8_t *, unsigned long *, const uint8_t *, unsigned long)) dlsym(z, "uncompress");
        if (!p_uncompress) {
            fprintf(stderr, "osd: %s: no zlib (libz.so.1) for PNG\n", path);
            return -1;
        }
    }
    memset(pal, 255, sizeof(pal));
    while (p + 12 <= len) {
        uint32_t n = rd32be(d + p);
        const uint8_t *t = d + p + 4, *c = d + p + 8;
        if (p + 12 + n > len) break;
        if (!memcmp(t, "IHDR", 4) && n >= 13) {
            w = rd32be(c);
            h = rd32be(c + 4);
            depth = c[8];
            type = c[9];
            interlace = c[12];
        } else if (!memcmp(t, "PLTE", 4)) {
            for (npal = 0; npal < 256 && npal * 3 + 2 < (int) n; npal++) {
                pal[npal][0] = c[npal * 3];
                pal[npal][1] = c[npal * 3 + 1];
                pal[npal][2] = c[npal * 3 + 2];
            }
        } else if (!memcmp(t, "tRNS", 4) && type == 3) {
            for (x = 0; x < (int) n && x < 256; x++) pal[x][3] = c[x];
        } else if (!memcmp(t, "IDAT", 4)) {
            uint8_t *q = realloc(idat, idat_len + n);
            if (!q) goto out;
            idat = q;
            memcpy(idat + idat_len, c, n);
            idat_len += n;
        } else if (!memcmp(t, "IEND", 4)) {
            break;
        }
        p += 12 + n;
    }
    if (!size_ok(path, w, h)) goto out;
    if (interlace || !idat ||
        !((type == 3 && (depth == 1 || depth == 2 || depth == 4 || depth == 8)) ||
          ((type == 0 || type == 2 || type == 4 || type == 6) && depth == 8))) {
        fprintf(stderr, "osd: %s: PNG not supported (8 bit grey/RGB/RGBA or palette, not interlaced)\n", path);
        goto out;
    }
    ch = type == 2 ? 3 : type == 4 ? 2 : type == 6 ? 4 : 1;
    bpp = type == 3 ? 1 : ch;                       /* bytes per pixel for the filters */
    stride = type == 3 ? (w * depth + 7) / 8 : w * ch;
    raw_len = (unsigned long) (stride + 1) * h;
    raw = malloc(raw_len);
    if (!raw || p_uncompress(raw, &raw_len, idat, idat_len) != 0 || raw_len != (unsigned long) (stride + 1) * h) {
        fprintf(stderr, "osd: %s: bad PNG data\n", path);
        goto out;
    }
    for (y = 0; y < h; y++) {                       /* filters, in place */
        uint8_t *r = raw + (size_t) y * (stride + 1), f = r[0], *cur = r + 1;
        const uint8_t *prev = y ? raw + (size_t) (y - 1) * (stride + 1) + 1 : NULL;
        for (x = 0; x < stride; x++) {
            int a = x >= bpp ? cur[x - bpp] : 0, b = prev ? prev[x] : 0, c = (prev && x >= bpp) ? prev[x - bpp] : 0;
            switch (f) {
            case 1: cur[x] += a; break;
            case 2: cur[x] += b; break;
            case 3: cur[x] += (a + b) / 2; break;
            case 4: cur[x] += paeth(a, b, c); break;
            }
        }
    }
    im->argb = malloc((size_t) w * h * 4);
    if (!im->argb) goto out;
    im->w = w;
    im->h = h;
    for (y = 0; y < h; y++) {
        const uint8_t *s = raw + (size_t) y * (stride + 1) + 1;
        for (x = 0; x < w; x++) {
            unsigned a = 255, r, g, b, i;
            switch (type) {
            case 0: r = g = b = s[x]; break;
            case 4: r = g = b = s[x * 2]; a = s[x * 2 + 1]; break;
            case 2: r = s[x * 3]; g = s[x * 3 + 1]; b = s[x * 3 + 2]; break;
            case 6: r = s[x * 4]; g = s[x * 4 + 1]; b = s[x * 4 + 2]; a = s[x * 4 + 3]; break;
            default:                                /* palette */
                i = (s[x * depth / 8] >> (8 - depth - (x * depth) % 8)) & ((1 << depth) - 1);
                r = pal[i][0];
                g = pal[i][1];
                b = pal[i][2];
                a = pal[i][3];
                break;
            }
            im->argb[y * w + x] = a << 24 | r << 16 | g << 8 | b;
        }
    }
    ret = 0;
out:
    free(idat);
    free(raw);
    return ret;
}

/**
 * @brief Load the logo: PNG or BMP.
 * @param path file
 * @param im   receives the image (argb NULL on errors)
 * @return 0, or -1 on errors
 */
static int image_load(const char *path, struct image *im)
{
    size_t len = 0;
    uint8_t *d = file_read(path, &len);
    int ret = -1;

    memset(im, 0, sizeof(*im));
    if (!d) {
        fprintf(stderr, "osd: %s: can't read\n", path);
        return -1;
    }
    if (len >= 8 && !memcmp(d, "\x89PNG\r\n\x1a\n", 8)) {
        ret = png_decode(path, d, len, im);
    } else if (len >= 2 && d[0] == 'B' && d[1] == 'M') {
        ret = bmp_decode(path, d, len, im);
        if (ret < 0 && !im->argb)
            fprintf(stderr, "osd: %s: BMP not supported (24 bit, or 32 bit with alpha, not compressed)\n", path);
    } else {
        fprintf(stderr, "osd: %s: not a PNG or BMP\n", path);
    }
    free(d);
    if (ret < 0) {
        free(im->argb);
        im->argb = NULL;
    }
    return ret;
}

/**
 * @brief Semi-transparent pixels: they need ARGB8888.
 * @param im image
 * @return 1 if the image has semi-transparent pixels, else 0
 */
static int has_partial_alpha(const struct image *im)
{
    int i;

    for (i = 0; i < im->w * im->h; i++) {
        unsigned a = im->argb[i] >> 24;
        if (a > 8 && a < 247) return 1;
    }
    return 0;
}

/**
 * @brief Image to the canvas, scaled by num/den (box filter, colours weighted by alpha).
 * @param c   canvas, allocated here
 * @param im  image
 * @param num scale numerator
 * @param den scale denominator
 * @return 0, or -1 if the result is too small or out of memory
 */
static int draw_image(struct canvas *c, const struct image *im, int num, int den)
{
    int w = im->w * num / den, h = im->h * num / den, x, y, sx, sy;

    if (w < 2 || h < 2 || canvas_alloc(c, w, h) < 0) return -1;
    for (y = 0; y < h; y++) {
        for (x = 0; x < w; x++) {
            int x0 = x * den / num, x1 = (x + 1) * den / num, y0 = y * den / num, y1 = (y + 1) * den / num;
            unsigned long r = 0, g = 0, b = 0, a = 0, n = 0;
            if (x1 <= x0) x1 = x0 + 1;
            if (y1 <= y0) y1 = y0 + 1;
            for (sy = y0; sy < y1 && sy < im->h; sy++)
                for (sx = x0; sx < x1 && sx < im->w; sx++) {
                    uint32_t p = im->argb[sy * im->w + sx], pa = p >> 24;
                    a += pa;
                    r += ((p >> 16) & 0xff) * pa;
                    g += ((p >> 8) & 0xff) * pa;
                    b += (p & 0xff) * pa;
                    n++;
                }
            if (!n || !a) continue;
            c->px[y * c->w + x] = (uint32_t) (a / n) << 24 | (r / a) << 16 | (g / a) << 8 | (b / a);
        }
    }
    return 0;
}

/* ------------------------------------------------------------------------ */
/* Regions                                                                  */

/**
 * @brief Set the bitmap of a region from the canvas (converted to ARGB1555 when that is the format).
 * @param handle region
 * @param c      canvas
 */
static void set_bitmap(int handle, const struct canvas *c)
{
    BITMAP_S bm;
    int i;

    bm.mPixelFormat = pixfmt;
    bm.mWidth = c->w;
    bm.mHeight = c->h;
    bm.mpData = c->px;
    if (pixfmt == MM_PIXEL_FORMAT_RGB_1555) {
        for (i = 0; i < c->w * c->h; i++) {
            uint32_t p = c->px[i];
            c->px16[i] = (p >> 24) < 128 ? 0 :
                         0x8000 | ((p >> 19) & 0x1f) << 10 | ((p >> 11) & 0x1f) << 5 | ((p >> 3) & 0x1f);
        }
        bm.mpData = c->px16;
    }
    AW_MPI_RGN_SetBitMap(handle, &bm);
}

/**
 * @brief Attach a region to an encoder channel, at (x, y) rounded down to 16 pixel steps.
 * @param handle region
 * @param venc   encoder channel
 * @param x      position
 * @param y      position
 * @return 0, or -1 on errors
 */
static int chn_attach(int handle, int venc, int x, int y)
{
    RGN_CHN_ATTR_S ca;
    MPP_CHN_S chn = { MOD_ID_VENC, 0, venc };

    memset(&ca, 0, sizeof(ca));
    ca.bShow = TRUE;
    ca.enType = OVERLAY_RGN;
    ca.unChnAttr.stOverlayChn.stPoint.X = x & ~15;   /* 16 pixel steps: the encoder refuses the others (tried) */
    ca.unChnAttr.stOverlayChn.stPoint.Y = y & ~15;
    ca.unChnAttr.stOverlayChn.mFgAlpha = 0;     /* the alpha of every pixel decides */
    ca.unChnAttr.stOverlayChn.mBgAlpha = 0;
    ca.unChnAttr.stOverlayChn.mLayer = 0;
    return AW_MPI_RGN_AttachToChn(handle, &chn, &ca) == SUCCESS ? 0 : -1;
}

/**
 * @brief Create a region with the canvas and attach it to an encoder channel.
 * @param handle region
 * @param c      canvas
 * @param venc   encoder channel
 * @param x      position
 * @param y      position
 * @return 0, or -1 on errors (the region is destroyed)
 */
static int region_attach(int handle, const struct canvas *c, int venc, int x, int y)
{
    RGN_ATTR_S a;

    memset(&a, 0, sizeof(a));
    a.enType = OVERLAY_RGN;
    a.unAttr.stOverlay.mPixelFmt = pixfmt;
    a.unAttr.stOverlay.mBgColor = 0;
    a.unAttr.stOverlay.mSize.Width = c->w;
    a.unAttr.stOverlay.mSize.Height = c->h;
    if (AW_MPI_RGN_Create(handle, &a) != SUCCESS) {
        fprintf(stderr, "osd: region %d: create failed\n", handle);
        return -1;
    }
    set_bitmap(handle, c);
    if (chn_attach(handle, venc, x, y) < 0) {
        fprintf(stderr, "osd: region %d: attach to encoder %d failed\n", handle, venc);
        AW_MPI_RGN_Destroy(handle);
        return -1;
    }
    return 0;
}

/**
 * @brief Detach a region from an encoder channel and destroy it.
 * @param handle region
 * @param venc   encoder channel
 */
static void region_detach(int handle, int venc)
{
    MPP_CHN_S chn = { MOD_ID_VENC, 0, venc };

    AW_MPI_RGN_DetachFromChn(handle, &chn);
    AW_MPI_RGN_Destroy(handle);
}

/**
 * @brief A DST rule of osd.timezone.
 *
 * osd.timezone: a POSIX TZ string applied to the OSD only, without touching $TZ of
 * the process ("std offset [dst [offset] [,start[/time],end[/time]]]", dates Jn, n or
 * Mm.w.d). Without a rule the DST dates are the US ones, as in glibc.
 */
struct tz_rule {
    char kind;                          /**< 'J', 'D' (n), 'M' */
    int m, w, d, n;                     /**< Mm.w.d: month, week, day of the week; Jn, n: day */
    long time;                          /**< seconds after local midnight */
};

/** @brief The parsed osd.timezone. */
static struct {
    int on, dst;                        /**< osd.timezone in use; it has DST */
    long off[2];                        /**< seconds east of UTC: 0 std, 1 dst */
    char name[2][16];                   /**< names: 0 std, 1 dst */
    struct tz_rule r[2];                /**< 0 start, 1 end */
} tz;

/**
 * @brief Parse a time zone name: letters, or "<...>".
 * @param p   string
 * @param out receives the name (16 bytes)
 * @return the position after the name, NULL if invalid (less than 3 characters)
 */
static const char *tz_name(const char *p, char *out)
{
    size_t n = 0;

    if (*p == '<') {
        for (p++; *p && *p != '>'; p++)
            if (n < 15) out[n++] = *p;
        if (*p++ != '>') return NULL;
    } else {
        for (; (*p >= 'a' && *p <= 'z') || (*p >= 'A' && *p <= 'Z'); p++)
            if (n < 15) out[n++] = *p;
    }
    out[n] = 0;
    return n >= 3 ? p : NULL;
}

/**
 * @brief Parse [+-]hh[:mm[:ss]] -> seconds.
 * @param p   string
 * @param out receives the seconds
 * @return the position after the value, NULL if invalid
 */
static const char *tz_hms(const char *p, long *out)
{
    long sign = 1, v[3] = { 0, 0, 0 };
    int i;

    if (*p == '+' || *p == '-') sign = *p++ == '-' ? -1 : 1;
    if (*p < '0' || *p > '9') return NULL;
    for (i = 0; i < 3; i++) {
        while (*p >= '0' && *p <= '9') v[i] = v[i] * 10 + *p++ - '0';
        if (i == 2 || *p != ':') break;
        p++;
    }
    *out = sign * (v[0] * 3600 + v[1] * 60 + v[2]);
    return p;
}

/**
 * @brief Parse a decimal number.
 * @param p   string
 * @param out receives the number
 * @return the position after the number, NULL if there is no digit
 */
static const char *tz_num(const char *p, int *out)
{
    if (*p < '0' || *p > '9') return NULL;
    for (*out = 0; *p >= '0' && *p <= '9'; p++) *out = *out * 10 + *p - '0';
    return p;
}

/**
 * @brief Parse a date Jn, n or Mm.w.d with an optional /time (default 02:00).
 * @param p string
 * @param r receives the rule
 * @return the position after the date, NULL if invalid
 */
static const char *tz_date(const char *p, struct tz_rule *r)
{
    r->time = 7200;
    if (*p == 'M') {
        r->kind = 'M';
        if (!(p = tz_num(p + 1, &r->m)) || *p++ != '.' || !(p = tz_num(p, &r->w)) || *p++ != '.' ||
            !(p = tz_num(p, &r->d)) || r->m < 1 || r->m > 12 || r->w < 1 || r->w > 5 || r->d > 6)
            return NULL;
    } else if (*p == 'J') {
        r->kind = 'J';
        if (!(p = tz_num(p + 1, &r->n)) || r->n < 1 || r->n > 365) return NULL;
    } else {
        r->kind = 'D';
        if (!(p = tz_num(p, &r->n)) || r->n > 365) return NULL;
    }
    if (*p == '/' && !(p = tz_hms(p + 1, &r->time))) return NULL;
    return p;
}

/**
 * @brief Parse osd.timezone into tz.
 * @param s POSIX TZ string
 * @return 0, or -1 if invalid
 */
static int tz_parse(const char *s)
{
    const char *p;
    long off;

    memset(&tz, 0, sizeof(tz));
    if (!(p = tz_name(s, tz.name[0])) || !(p = tz_hms(p, &off))) return -1;
    tz.off[0] = -off;
    if (*p) {
        if (!(p = tz_name(p, tz.name[1]))) return -1;
        tz.dst = 1;
        tz.off[1] = tz.off[0] + 3600;
        if (*p && *p != ',') {
            if (!(p = tz_hms(p, &off))) return -1;
            tz.off[1] = -off;
        }
        if (*p == ',') {
            if (!(p = tz_date(p + 1, &tz.r[0])) || *p++ != ',' || !(p = tz_date(p, &tz.r[1]))) return -1;
        } else {
            tz.r[0] = (struct tz_rule) { 'M', 3, 2, 0, 0, 7200 };
            tz.r[1] = (struct tz_rule) { 'M', 11, 1, 0, 0, 7200 };
        }
        if (*p) return -1;
    }
    tz.on = 1;
    return 0;
}

/**
 * @brief Leap year.
 * @param y year
 * @return 1 if y is a leap year, else 0
 */
static int leap(int y)
{
    return (y % 4 == 0 && y % 100 != 0) || y % 400 == 0;
}

/**
 * @brief Days since 1970-01-01 of y-m-d (proleptic Gregorian).
 * @param y year
 * @param m month 1..12
 * @param d day 1..31
 * @return days since the epoch
 */
static long days_from_civil(int y, int m, int d)
{
    long era, yoe, doy;

    y -= m <= 2;
    era = (y >= 0 ? y : y - 399) / 400;
    yoe = y - era * 400;
    doy = (153 * (m + (m > 2 ? -3 : 9)) + 2) / 5 + d - 1;
    return era * 146097 + yoe * 365 + yoe / 4 - yoe / 100 + doy - 719468;
}

/**
 * @brief Local midnight of the rule's day in year y, as days since the epoch.
 * @param r rule
 * @param y year
 * @return days since the epoch
 */
static long tz_day(const struct tz_rule *r, int y)
{
    static const int mdays[12] = { 31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31 };
    long first;
    int wd, day, len;

    if (r->kind == 'J') return days_from_civil(y, 1, 1) + r->n - 1 + (leap(y) && r->n >= 60);
    if (r->kind == 'D') return days_from_civil(y, 1, 1) + r->n;
    first = days_from_civil(y, r->m, 1);
    wd = (int) ((first % 7 + 11) % 7);  /* 1970-01-01 was a Thursday (4) */
    day = 1 + (r->d - wd + 7) % 7 + (r->w - 1) * 7;
    len = mdays[r->m - 1] + (r->m == 2 && leap(y));
    while (day > len) day -= 7;
    return first + day - 1;
}

/**
 * @brief Broken-down OSD time of t; tz.on = 0: the process's time zone.
 * @param t  time
 * @param tm receives the broken-down time
 */
static void osd_localtime(time_t t, struct tm *tm)
{
    time_t start, end;
    int dst = 0;

    if (!tz.on) {
        localtime_r(&t, tm);
        return;
    }
    if (tz.dst) {
        time_t ls = t + tz.off[0];

        gmtime_r(&ls, tm);
        start = (time_t) tz_day(&tz.r[0], tm->tm_year + 1900) * 86400 + tz.r[0].time - tz.off[0];
        end = (time_t) tz_day(&tz.r[1], tm->tm_year + 1900) * 86400 + tz.r[1].time - tz.off[1];
        dst = start < end ? (t >= start && t < end) : !(t >= end && t < start);
    }
    t += tz.off[dst];
    gmtime_r(&t, tm);
    tm->tm_isdst = dst;
    tm->tm_gmtoff = tz.off[dst];
    tm->tm_zone = tz.name[dst];
}

/**
 * @brief The current date and time in osd.time_format ("" if it doesn't fit).
 * @param buf  receives the text
 * @param size size of buf
 */
static void time_text(char *buf, size_t size)
{
    time_t t = time(NULL);
    struct tm tm;

    osd_localtime(t, &tm);
    if (!strftime(buf, size, cfg.time_format, &tm)) buf[0] = 0;
}

/**
 * @brief Thread: redraws the time just after every second, when the text changes.
 * @param arg unused
 * @return NULL
 */
static void *osd_thread(void *arg)
{
    char text[MAX_TEXT + 1], last[MAX_TEXT + 1] = "";
    struct timespec ts;
    int s;

    (void) arg;
    prctl(PR_SET_NAME, "osd");
    while (running) {
        /* wake just after the next second */
        clock_gettime(CLOCK_REALTIME, &ts);
        ts.tv_sec += 1;
        ts.tv_nsec = 20000000;
        clock_nanosleep(CLOCK_REALTIME, TIMER_ABSTIME, &ts, NULL);
        time_text(text, sizeof(text));
        if (!strcmp(text, last)) continue;
        strcpy(last, text);
        for (s = 0; s < 2; s++) {
            if (!time_on[s]) continue;
            draw_text(&time_cv[s], &fonts[s], text, TIME_RIGHT);
            set_bitmap(HANDLE_BASE + 2 * s, &time_cv[s]);
        }
    }
    return NULL;
}

/** @brief Time zone: osd.timezone for the OSD only; the process's is set by avd.c (config_tz). */
static void set_timezone(void)
{
    tz.on = 0;
    if (cfg.tz && *cfg.tz && tz_parse(cfg.tz) < 0)
        printf("osd: osd.timezone \"%s\" is not a valid POSIX TZ: the process's time zone is used\n", cfg.tz);
    tzset();
}

/**
 * @brief Position of a w x h region in the corner pos of a W x H picture.
 *
 * @param m  margin from the edges of the corner
 * @param x  x, multiple of 16 (as chn_attach())
 * @param y  y, multiple of 16
 */
static void corner_xy(int pos, int W, int H, int w, int h, int m, int *x, int *y)
{
    *x = (pos == OSD_UPPER_LEFT || pos == OSD_LOWER_LEFT ? m : W - m - w) & ~15;
    *y = (pos == OSD_UPPER_LEFT || pos == OSD_UPPER_RIGHT ? m : H - m - h) & ~15;
}

/**
 * @brief Position (x, y) of a region of stream s moved to a w x h picture: the same
 * distances from the edges of its corner pos.
 */
static void snap_xy(int pos, int s, int x, int y, int w, int h, int *sx, int *sy)
{
    *sx = pos == OSD_UPPER_LEFT || pos == OSD_LOWER_LEFT ? x : w - (cfg.width[s] - x);
    *sy = pos == OSD_UPPER_LEFT || pos == OSD_UPPER_RIGHT ? y : h - (cfg.height[s] - y);
}

/** @brief Rectangles (x, y, w, h) a and b overlap. */
static int overlap(int ax, int ay, int aw, int ah, int bx, int by, int bw, int bh)
{
    return ax < bx + bw && bx < ax + aw && ay < by + bh && by < ay + ah;
}

/** @brief Start the OSD (see osd.h). */
int osd_start(const struct osd_cfg *c)
{
    static const int margin[2] = { 48, 16 };
    struct image logo = { 0, 0, NULL };
    char text[MAX_TEXT + 1];
    int s;

    cfg = *c;
    if (!cfg.enable) return 0;
    if (!cfg.time_format || !*cfg.time_format) cfg.time_format = "%Y/%m/%d %H:%M:%S";
    set_timezone();
    if (font_mem(&fonts[0], font_big, FONT_BIG_W, FONT_BIG_H, 2) < 0 ||
        font_mem(&fonts[1], font_small, FONT_SMALL_W, FONT_SMALL_H, 1) < 0)
        return -1;
    if (cfg.watermark == WM_IMAGE && cfg.logo && *cfg.logo) image_load(cfg.logo, &logo);
    pixfmt = (logo.argb && has_partial_alpha(&logo)) ? MM_PIXEL_FORMAT_RGB_8888 : MM_PIXEL_FORMAT_RGB_1555;

    time_text(text, sizeof(text));             /* the time canvas has room for 2 more glyphs */
    for (s = 0; s < 2; s++) {
        /* date and time in the corner osd.time_position */
        if (cfg.time && canvas_alloc(&time_cv[s], text_width(&fonts[s], text) + 2 * (fonts[s].digit + fonts[s].gap),
                                     fonts[s].h + 2 * fonts[s].pad) == 0) {
            draw_text(&time_cv[s], &fonts[s], text, TIME_RIGHT);
            corner_xy(cfg.time_position, cfg.width[s], cfg.height[s], time_cv[s].w, time_cv[s].h, margin[s],
                      &time_x[s], &time_y[s]);
            time_on[s] = region_attach(HANDLE_BASE + 2 * s, &time_cv[s], cfg.venc[s], time_x[s], time_y[s]) == 0;
        }
        /* watermark: image (osd.logo) or text (osd.text) in the corner osd.position */
        if (logo.argb) {
            if (draw_image(&wm_cv[s], &logo, s == 0 ? 1 : cfg.height[1], s == 0 ? 1 : cfg.height[0]) < 0)
                continue;
        } else if (cfg.watermark == WM_TEXT && cfg.text && *cfg.text) {
            if (canvas_alloc(&wm_cv[s], text_width(&fonts[s], cfg.text), fonts[s].h + 2 * fonts[s].pad) < 0)
                continue;
            draw_text(&wm_cv[s], &fonts[s], cfg.text, 0);
        } else {
            continue;
        }
        if (wm_cv[s].w > cfg.width[s] - 2 * margin[s] || wm_cv[s].h > cfg.height[s] / 2) {
            fprintf(stderr, "osd: watermark %dx%d too big for the %dx%d stream\n", wm_cv[s].w, wm_cv[s].h,
                    cfg.width[s], cfg.height[s]);
            continue;
        }
        corner_xy(cfg.position, cfg.width[s], cfg.height[s], wm_cv[s].w, wm_cv[s].h, margin[s], &wm_x[s], &wm_y[s]);
        if (time_on[s] && overlap(wm_x[s], wm_y[s], wm_cv[s].w, wm_cv[s].h, time_x[s], time_y[s], time_cv[s].w, time_cv[s].h)) {
            fprintf(stderr, "osd: watermark %s would cover the time %s on the %dx%d stream: left out\n",
                    pos_name[cfg.position], pos_name[cfg.time_position], cfg.width[s], cfg.height[s]);
            continue;
        }
        wm_on[s] = region_attach(HANDLE_BASE + 2 * s + 1, &wm_cv[s], cfg.venc[s], wm_x[s], wm_y[s]) == 0;
    }
    if (logo.argb)
        printf("osd: logo %s %dx%d, %s\n", cfg.logo, logo.w, logo.h,
               pixfmt == MM_PIXEL_FORMAT_RGB_8888 ? "semi-transparent: ARGB8888" : "ARGB1555");
    free(logo.argb);
    running = 1;
    if ((time_on[0] || time_on[1]) && pthread_create(&th, NULL, osd_thread, NULL) != 0) running = 0;
    printf("osd: time %s %s (%s %s), watermark %s %s\n", time_on[0] ? "on" : "off", pos_name[cfg.time_position],
           tz.on ? "osd.timezone" : "TZ",
           tz.on ? cfg.tz : getenv("TZ") ? getenv("TZ") : "UTC",
           wm_on[0] ? (cfg.watermark == WM_IMAGE ? "image" : "text") : "off",
           pos_name[cfg.position]);
    return 0;
}

/**
 * @brief Snapshot: the regions of stream s (time, watermark) also on the encoder venc (see osd.h).
 *
 * The encoder venc takes the frames of the same VIPP. The JPEG encoder draws
 * the regions after the scaling, in the coordinates of the output picture
 * (w x h, verified on the y291ga): same size as on the stream, the watermark
 * (time and watermark) at the same margins from the edges of its corner; a region that doesn't fit
 * or would cover the time is left out. Returns a mask of the attached ones;
 * with a non zero value the regions stay locked until osd_detach().
 *
 * @warning Call after AW_MPI_VENC_StartRecvPic (before it avd crashes).
 */
int osd_attach(int s, int venc, int w, int h)
{
    int n = 0, tx, ty, x, y;

    pthread_mutex_lock(&rgn_lock);
    snap_xy(cfg.time_position, s, time_x[s], time_y[s], w, h, &tx, &ty);
    if (time_on[s] && tx >= 0 && ty >= 0 && tx + time_cv[s].w <= w && ty + time_cv[s].h <= h &&
        chn_attach(HANDLE_BASE + 2 * s, venc, tx, ty) == 0)
        n |= 1;
    snap_xy(cfg.position, s, wm_x[s], wm_y[s], w, h, &x, &y);
    if (wm_on[s] && x >= 0 && y >= 0 && x + wm_cv[s].w <= w && y + wm_cv[s].h <= h &&
        (!(n & 1) || !overlap(x, y, wm_cv[s].w, wm_cv[s].h, tx, ty, time_cv[s].w, time_cv[s].h)) &&
        chn_attach(HANDLE_BASE + 2 * s + 1, venc, x, y) == 0)
        n |= 2;
    if (!n) pthread_mutex_unlock(&rgn_lock);
    return n;
}

/** @brief Detach the regions of a snapshot and release the lock (see osd.h). */
void osd_detach(int s, int venc, int n)
{
    MPP_CHN_S chn = { MOD_ID_VENC, 0, venc };

    if (!n) return;
    if (n & 1) AW_MPI_RGN_DetachFromChn(HANDLE_BASE + 2 * s, &chn);
    if (n & 2) AW_MPI_RGN_DetachFromChn(HANDLE_BASE + 2 * s + 1, &chn);
    pthread_mutex_unlock(&rgn_lock);
}

/** @brief Stop the OSD (see osd.h). */
void osd_stop(void)
{
    int s;

    if (running) {
        running = 0;
        pthread_join(th, NULL);
    }
    pthread_mutex_lock(&rgn_lock);
    for (s = 0; s < 2; s++) {
        if (time_on[s]) region_detach(HANDLE_BASE + 2 * s, cfg.venc[s]);
        if (wm_on[s]) region_detach(HANDLE_BASE + 2 * s + 1, cfg.venc[s]);
        time_on[s] = wm_on[s] = 0;
        free(time_cv[s].px);
        free(wm_cv[s].px);
        free(time_cv[s].px16);
        free(wm_cv[s].px16);
        time_cv[s].px = wm_cv[s].px = NULL;
        time_cv[s].px16 = wm_cv[s].px16 = NULL;
    }
    pthread_mutex_unlock(&rgn_lock);
    font_free(&fonts[0]);
    font_free(&fonts[1]);
}
