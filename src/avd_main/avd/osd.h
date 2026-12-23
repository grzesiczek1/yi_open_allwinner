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
 * @file osd.h
 * @brief OSD on the video streams.
 *
 * Date and time (osd.time_position) and watermark, text or image (osd.position),
 * each in its own corner.
 */

#ifndef OSD_H
#define OSD_H

/** @brief Kind of watermark (osd.watermark). */
enum { WM_OFF, WM_TEXT, WM_IMAGE };
/** @brief Corner of the date and time (osd.time_position) and of the watermark (osd.position). */
enum { OSD_UPPER_LEFT, OSD_UPPER_RIGHT, OSD_LOWER_RIGHT, OSD_LOWER_LEFT };

/** @brief OSD configuration. */
struct osd_cfg {
    int enable;                 /**< OSD on the video */
    int time;                   /**< date and time */
    int time_position;          /**< corner of the date and time: OSD_UPPER_LEFT... */
    const char *time_format;    /**< strftime, default "%Y/%m/%d %H:%M:%S" */
    int watermark;              /**< WM_OFF, WM_TEXT (text), WM_IMAGE (logo) */
    int position;               /**< corner of the watermark: OSD_UPPER_RIGHT... */
    const char *text;           /**< watermark text, UTF-8 (Latin-1 characters) */
    const char *logo;           /**< watermark image: PNG, BMP 32 bit (alpha) or 24 bit */
    const char *tz;             /**< POSIX TZ of the OSD only, "" = the process's */
    int venc[2];                /**< encoder channels: main, sub */
    int width[2], height[2];    /**< size of the main and sub stream */
    int debug;                  /**< debug messages */
};

/**
 * @brief Start the OSD: regions on the encoders and the thread that updates the time.
 *
 * Call after the encoders are started. Loads the fonts and the logo, creates
 * the time and watermark regions of both streams and starts the thread that
 * redraws the time every second.
 *
 * @param c   configuration (copied)
 * @return 0 (also when the OSD is disabled), -1 if the fonts can't be allocated
 */
int  osd_start(const struct osd_cfg *c);
/** @brief Stop the time thread, detach and destroy the regions, free the canvases and the fonts. */
void osd_stop(void);
/**
 * @brief Snapshot: the regions of stream s also on the encoder venc.
 *
 * The encoder venc takes the frames of the same VIPP. The JPEG encoder draws
 * the regions after the scaling, in the coordinates of the output picture
 * (w x h, verified on the y291ga): same size as on the stream, the watermark
 * at the same margins from the edges of its corner; a region that doesn't fit
 * or would cover the time is left out. With a non zero return value the
 * regions stay locked until osd_detach().
 *
 * @warning Call after AW_MPI_VENC_StartRecvPic (before it avd crashes).
 *
 * @param s    stream: 0 main, 1 sub
 * @param venc encoder channel of the snapshot
 * @param w    width of the output picture
 * @param h    height of the output picture
 * @return mask of the attached regions (1 time, 2 watermark); pass it to osd_detach()
 */
int  osd_attach(int s, int venc, int w, int h);
/**
 * @brief Detach the regions attached by osd_attach() and release the lock.
 * @param s    stream: 0 main, 1 sub
 * @param venc encoder channel of the snapshot
 * @param n    value returned by osd_attach() (0: nothing to do)
 */
void osd_detach(int s, int venc, int n);

#endif
