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
 * @file mp4mux.h
 * @brief Minimal MP4 writer: one video track (H.264 or H.265) and an
 * optional audio track (AAC, G.711 A-law or u-law).
 *
 * The samples go to the "mdat" box as they arrive; the sample tables stay in
 * memory and the "moov" box is written by mp4_close() at the end of the file
 * (ftyp, mdat, moov: the same order of the Yi recordings).
 */

#ifndef MP4MUX_H
#define MP4MUX_H

#include <stdint.h>

/** @brief Codec of the audio track. */
enum { MP4_AUDIO_NONE, MP4_AUDIO_AAC, MP4_AUDIO_ALAW, MP4_AUDIO_ULAW };

/** @brief Format of the video track. */
struct mp4_video_cfg {
    int hevc;                           /**< 1 = H.265, 0 = H.264 */
    const uint8_t *vps, *sps, *pps;     /**< NAL units without start code (vps: H.265 only) */
    int vps_len, sps_len, pps_len;      /**< bytes of vps, sps, pps */
    int width, height, fps;             /**< picture size; frame rate (nominal frame duration, 20 if <= 0) */
};

/** @brief Format of the audio track. */
struct mp4_audio_cfg {
    int codec;                          /**< MP4_AUDIO_* */
    int rate, channels;                 /**< sample rate (Hz), channels */
    uint8_t asc[2];                     /**< AAC AudioSpecificConfig */
};

/** @brief An MP4 file being written (opaque). */
struct mp4mux;

/**
 * @brief Create an MP4 file and write its header (ftyp and the start of mdat).
 *
 * The parameter sets of v are copied. Without audio (a NULL, codec
 * MP4_AUDIO_NONE or rate <= 0) the file has only the video track.
 *
 * @param path     file to create (overwritten)
 * @param v        format of the video track
 * @param a        format of the audio track, or NULL
 * @param creation UTC seconds of the first sample
 * @return the new writer, NULL on errors
 */
struct mp4mux *mp4_open(const char *path, const struct mp4_video_cfg *v, const struct mp4_audio_cfg *a,
                        uint32_t creation);
/**
 * @brief Add one video frame in Annex B format (start codes).
 *
 * The parameter sets and the access unit delimiters of the frame are not
 * written (they are in the sample entry); a frame with nothing else is ignored.
 *
 * @param m       writer
 * @param data    frame
 * @param len     bytes of the frame
 * @param key     1 for a key frame (IDR)
 * @param wall_ms capture time (ms)
 * @return 0, -1 on errors
 */
int  mp4_video(struct mp4mux *m, const uint8_t *data, uint32_t len, int key, int64_t wall_ms);
/**
 * @brief Add one audio frame: raw AAC (no ADTS header) or G.711 bytes.
 *
 * Ignored without an audio track and before the first video frame.
 *
 * @param m       writer
 * @param data    frame
 * @param len     bytes of the frame
 * @param wall_ms capture time (ms)
 * @return 0, -1 on errors
 */
int  mp4_audio(struct mp4mux *m, const uint8_t *data, uint32_t len, int64_t wall_ms);
/**
 * @brief Duration so far (video track).
 * @param m writer
 * @return the duration in ms, 0 without video frames
 */
int64_t mp4_duration(const struct mp4mux *m);
/**
 * @brief Write moov and close.
 *
 * m is freed in any case.
 *
 * @param m writer
 * @return 0, -1 on write errors, without video frames or with more than 4 GB
 *         of data (the file is not valid)
 */
int  mp4_close(struct mp4mux *m);
/**
 * @brief Close without moov (write error, nothing to save) and free m.
 * @param m writer (NULL: nothing)
 */
void mp4_abort(struct mp4mux *m);

#endif
