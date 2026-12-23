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
 * @file snapshot.h
 * @brief JPEG snapshots on request (message 0x1007 on /ipc_rmm), and key frames
 *        on request (0x1008, record: files that start at second 00).
 *
 * A frame of a VIPP (virtual channel opened on demand) goes to a JPEG encoder
 * channel created on demand; the video engine scales it to the requested size.
 * The file is written as PATH.tmp and then renamed.
 *
 * Boxes: motion.c and ai.c pass here where they see motion and objects
 * (snapshot_boxes()); the option "box=KIND" of a request draws the boxes of
 * that kind seen in the last #BOX_AGE_MS on the JPEG (record: the JPEG of the
 * events), with an overlay region of the JPEG encoder only: the video streams
 * have no boxes.
 */

#ifndef SNAPSHOT_H
#define SNAPSHOT_H

/** @brief Message queue of avd (created by dispatcher too). */
#define AVD_QUEUE       "/ipc_rmm"
/** @brief Snapshot request: mainOperation of the avd, payload = path. */
#define AVD_SNAPSHOT    0x1007
/** @brief Key frame request: payload 1 byte, the stream (0 main, 1 sub). */
#define AVD_IDR         0x1008

/** @brief Kinds of boxes (option "box=" of the requests: motion, person, animal, vehicle). */
enum { BOX_MOTION, BOX_PERSON, BOX_ANIMAL, BOX_VEHICLE, BOX_KINDS };
/** @brief Boxes kept per kind. */
#define BOX_MAX         8
/** @brief Boxes older than this (ms) are not drawn. */
#define BOX_AGE_MS      1500

/** @brief A box, in thousandths of the width and height of the frame (0..1000). */
struct snap_box {
    short x0, y0, x1, y1;
};

/** @brief Snapshot configuration. */
struct snapshot_cfg {
    int vipp[2], chn[2];        /**< main and sub VIPP, virtual channel used here */
    int width[2], height[2];    /**< size of the main and sub VIPP */
    int venc;                   /**< free encoder channel for the JPEG */
    const char *resolution;     /**< default: "high", "low" or "WxH" */
    int quality;                /**< default JPEG quality 1..99 */
    int osd;                    /**< default: OSD (date and time, logo/text) on the snapshot */
    int debug;                  /**< debug messages */
    void (*idr)(int stream);    /**< AVD_IDR: key frame now on the stream (NULL: ignored) */
    int (*off)(void);           /**< 1 = camera switched off: no snapshots (NULL: always on) */
};

/**
 * @brief Start the /ipc_rmm reader.
 *
 * Call after the VIPPs and the ISP are running. An invalid quality becomes 80,
 * an invalid default resolution "high". Messages already in the queue are
 * dropped as stale.
 *
 * @param c   configuration (copied)
 * @return 0, or -1 if the queue can't be opened or the thread can't start
 */
int  snapshot_start(const struct snapshot_cfg *c);
/** @brief Stop the /ipc_rmm reader and close the queue. */
void snapshot_stop(void);
/**
 * @brief Boxes of motion or objects seen now, for the "box=" option (thread safe).
 *
 * The boxes of the kind replace the previous ones; n = 0 keeps them (they get
 * old by themselves).
 *
 * @param kind BOX_MOTION... BOX_VEHICLE
 * @param b    boxes (at most #BOX_MAX are kept)
 * @param n    number of boxes
 */
void snapshot_boxes(int kind, const struct snap_box *b, int n);
/**
 * @brief Take a snapshot now.
 *
 * The file is written as PATH.tmp and then renamed.
 *
 * @param path    JPEG file
 * @param res     "high", "low" or "WxH"; NULL/"" = default
 * @param quality JPEG quality 1..99 (above 99 = 99); 0 = default
 * @param osd     1 with the OSD, 0 without; -1 = default
 * @param box     BOX_MOTION... BOX_VEHICLE: draw the recent boxes of that kind; -1 = none
 * @return 0, or -1 on errors (also when the reader is not running)
 */
int  snapshot_jpeg(const char *path, const char *res, int quality, int osd, int box);
/**
 * @brief Client: send the request to the running avd and wait for the file.
 *
 * A relative path is made absolute with the current directory; an existing
 * file is removed first.
 *
 * @param path       JPEG file
 * @param res        as snapshot_jpeg(), optionally followed by ",box=KIND"
 * @param quality    as snapshot_jpeg()
 * @param osd        as snapshot_jpeg()
 * @param timeout_ms how long to wait for the file
 * @return 0 when the file is there, -1 on errors or timeout
 */
int  snapshot_request(const char *path, const char *res, int quality, int osd, int timeout_ms);

#endif
