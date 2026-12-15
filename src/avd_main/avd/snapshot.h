/*
 * Copyright (c) 2026 roleo.
 *
 * This program is free software: you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation, version 3.
 *
 * This program is distributed in the hope that it will be useful, but
 * WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE. See the GNU
 * General Public License for more details.
 *
 * You should have received a copy of the GNU General Public License
 * along with this program. If not, see <http://www.gnu.org/licenses/>.
 */

/**
 * @file snapshot.h
 * @brief JPEG snapshots on request (message 0x1007 on /ipc_rmm).
 *
 * A frame of a VIPP (virtual channel opened on demand) goes to a JPEG encoder
 * channel created on demand; the video engine scales it to the requested size.
 * The file is written as PATH.tmp and then renamed.
 */

#ifndef SNAPSHOT_H
#define SNAPSHOT_H

/** @brief Message queue of avd (created by dispatcher too). */
#define AVD_QUEUE       "/ipc_rmm"
/** @brief Snapshot request: mainOperation of the avd, payload = path. */
#define AVD_SNAPSHOT    0x1007

/** @brief Snapshot configuration. */
struct snapshot_cfg {
    int vipp[2], chn[2];        /**< main and sub VIPP, virtual channel used here */
    int width[2], height[2];    /**< size of the main and sub VIPP */
    int venc;                   /**< free encoder channel for the JPEG */
    const char *resolution;     /**< default: "high", "low" or "WxH" */
    int quality;                /**< default JPEG quality 1..99 */
    int osd;                    /**< default: OSD (date and time, logo/text) on the snapshot */
    int debug;                  /**< debug messages */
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
 * @brief Take a snapshot now.
 *
 * The file is written as PATH.tmp and then renamed.
 *
 * @param path    JPEG file
 * @param res     "high", "low" or "WxH"; NULL/"" = default
 * @param quality JPEG quality 1..99 (above 99 = 99); 0 = default
 * @param osd     1 with the OSD, 0 without; -1 = default
 * @return 0, or -1 on errors (also when the reader is not running)
 */
int  snapshot_jpeg(const char *path, const char *res, int quality, int osd);
/**
 * @brief Client: send the request to the running avd and wait for the file.
 *
 * A relative path is made absolute with the current directory; an existing
 * file is removed first.
 *
 * @param path       JPEG file
 * @param res        as snapshot_jpeg()
 * @param quality    as snapshot_jpeg()
 * @param osd        as snapshot_jpeg()
 * @param timeout_ms how long to wait for the file
 * @return 0 when the file is there, -1 on errors or timeout
 */
int  snapshot_request(const char *path, const char *res, int quality, int osd, int timeout_ms);

#endif
