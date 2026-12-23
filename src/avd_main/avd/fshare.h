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
 * @file fshare.h
 * @brief Writer of the shared frame buffer.
 *
 * Example layout (h52ga):
 *
 *   0    struct fshare_header (28 bytes)
 *   28   17 reader slots, 20 bytes each
 *   368  data area (ring buffer, 1 MiB on h52ga, 0x1B4000 on y291ga): frames, each one a
 *        28 bytes header + data
 */

#ifndef FSHARE_H
#define FSHARE_H

#include <stdint.h>

/** @brief Name of the shared memory of the buffer. */
#define FSHARE_SHM          "/fshare_frame_buf"
/** @brief Semaphore: write lock (the writer, and the readers as a group). */
#define FSHARE_WRITE_LOCK   "/fshare_write_lock"
/** @brief Semaphore: protects the readers counter. */
#define FSHARE_READ_LOCK    "/fshare_read_lock"
/** @brief Semaphore of slot N (format), posted when the slot has new frames. */
#define FSHARE_READ_NOTIFY  "/fshare_read_notify_%d"

/** @brief Offset of the data area (after the header and the slots). */
#define FSHARE_DATA_OFFSET  368
/**
 * @brief Size of the buffer, the same for every model (fshare.size changes it).
 *
 * The stock firmware had one per model (1 MiB + 368 on the h52ga, 0x1B4000 +
 * 368 on the y291ga), hard-coded in its readers, as its mp4record. The readers
 * now (record, rRTSPServer, h264grabber) take the size of the
 * buffer they map: one size for all since 18/12.
 */
#define FSHARE_DEFAULT_SIZE (FSHARE_DATA_OFFSET + 1024 * 1024)
/** @brief Number of reader slots. */
#define FSHARE_SLOTS        17
/** @brief Bits of the frame type matched with the slot mask (bits 8-15). */
#define FSHARE_TYPE_MASK    0xFF00

/**
 * @name Frame type bits
 * @{
 */
#define FT_IDR      0x0001      /**< H.264/H.265 IDR */
#define FT_SPS      0x0002      /**< SPS */
#define FT_PPS      0x0004      /**< PPS */
#define FT_VPS      0x0008      /**< VPS (H.265) */
#define FT_INFO     0x0020      /**< data starts with {1, fps, width (le16), height (le16)} */
#define FT_HEVC     0x0040      /**< H.265 stream */
#define FT_AAC      0x0100      /**< AAC (ADTS) */
#define FT_MAIN     0x0400      /**< main video stream */
#define FT_SUB      0x0800      /**< sub video stream */
/* 0x1000: not used */
#define FT_PCMA     0x2000      /**< G.711 A-law 8 kHz mono */
#define FT_PCMU     0x4000      /**< G.711 u-law 8 kHz mono */
/** @} */

/** @brief Header of the buffer, at offset 0 (28 bytes). */
struct fshare_header {
    int32_t  readers;           /**< readers inside the buffer (protected by the read lock) */
    int32_t  used;              /**< bytes of valid data in the ring */
    uint32_t size_max;          /**< largest frame written so far */
    uint32_t write_pos;         /**< offset of the next frame */
    uint32_t read_pos;          /**< offset of the oldest frame */
    uint32_t last_time;         /**< time_ms of the newest frame */
    uint32_t last_counter;      /**< counter of the newest frame */
} __attribute__((packed));

/** @brief Reader slot (20 bytes), #FSHARE_SLOTS of them after the header. */
struct fshare_slot {
    int32_t  has_data;          /**< set by the writer, cleared by the reader */
    int32_t  waiting;           /**< the reader waits on its notify semaphore */
    uint32_t last_counter;      /**< last frame read */
    uint16_t mask;              /**< bits 8-15: frame types wanted, bits 0-3: NAL filter (0 = all) */
    uint16_t u1;                /**< unknown */
    uint32_t u2;                /**< unknown */
} __attribute__((packed));

/** @brief Header of a frame in the ring (28 bytes), followed by its data. */
struct fshare_frame_header {
    uint32_t len;               /**< bytes of data after the header */
    uint32_t counter;           /**< sequence number in the buffer, never 0 */
    uint32_t time_sec;          /**< time() */
    uint32_t time_min;          /**< time_sec / 60 on SPS/PPS/IDR, else 0 */
    uint32_t time_ms;           /**< UTC ms truncated to 32 bit */
    uint16_t type;              /**< FT_* */
    uint16_t stream_counter;    /**< sequence number in the stream */
    uint16_t cfg;               /**< 0 */
    uint16_t ref_lost;          /**< 0 when written; the dump shows 1 on older video frames (set by a reader?) */
} __attribute__((packed));

/**
 * @brief Create or open the shared frame buffer and its semaphores.
 *
 * An existing buffer of the same size (previous run) is continued, not
 * cleared: the readers already running keep their slots, and the frame
 * counter goes on from the last frame written. If its positions are
 * inconsistent the ring is emptied, the slots kept.
 *
 * @param size total size of the buffer, 0 = keep the size of an existing
 *             buffer, else the default (#FSHARE_DEFAULT_SIZE)
 * @return 0, or -1 on errors
 */
int  fshare_create(uint32_t size);
/** @brief Close the semaphores and unmap the buffer (the shared memory stays). */
void fshare_destroy(void);
/**
 * @brief Write one frame: data1 and data2 are concatenated (data2 may be NULL).
 *
 * Thread safe. The oldest frames are dropped to make room, then the readers
 * whose slot mask wants this type are notified.
 *
 * @param type           FT_* bits
 * @param stream_counter sequence number in the stream
 * @param ref_lost       value of the ref_lost field of the frame header
 * @param data1          first part of the data
 * @param len1           its length
 * @param data2          second part of the data, or NULL
 * @param len2           its length (0 if none)
 * @return 0, or -1 if there is no buffer or the frame is larger than half the ring
 */
int  fshare_write(uint16_t type, uint16_t stream_counter, uint16_t ref_lost,
                  const uint8_t *data1, uint32_t len1, const uint8_t *data2, uint32_t len2);

/**
 * @brief Write one frame with the time of its capture, as fshare_write().
 *
 * The time of the frame header (time_ms, used by the readers as presentation
 * time) is the wall clock time of pts_us, not of the write. The video threads
 * take the frames from the encoder 15-50 ms after the capture, with jitter
 * (gaps of 35-80 ms at 20 fps, y291ga 18/12): with the time of the write the
 * RTSP timestamps were irregular (ffmpeg: "non monotonically increasing dts").
 *
 * @param pts_us CLOCK_MONOTONIC time of the capture in us (the PTS of the MPP
 *               encoder), 0 = now
 */
int  fshare_write_at(uint16_t type, uint16_t stream_counter, uint16_t ref_lost,
                     const uint8_t *data1, uint32_t len1, const uint8_t *data2, uint32_t len2,
                     uint64_t pts_us);

/**
 * @brief Stop or resume the writes (camera switched off: camera.power false).
 *
 * While paused fshare_write() and fshare_write_at() write nothing and return
 * 0: the readers (record, RTSP servers) get no frames. The buffer stays.
 *
 * @param on 1 = pause, 0 = resume
 */
void fshare_pause(int on);

#endif
