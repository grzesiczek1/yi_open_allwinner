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
 * @file fsread.h
 * @brief Reader of the shared frame buffer /fshare_frame_buf written by avd.
 */

#ifndef FSREAD_H
#define FSREAD_H

#include <stdint.h>

#include "fshare.h"

/**
 * @brief Callback of fsread_poll(), called for every new frame whose type has a bit of the mask.
 *
 * The data may be split in two parts (the frame wraps around the end of the
 * ring): d2 is NULL when n2 is 0.
 *
 * @param fh    header of the frame
 * @param d1    first part of the data
 * @param n1    bytes of the first part
 * @param d2    second part of the data (start of the ring), NULL if n2 is 0
 * @param n2    bytes of the second part
 * @param reset 1 on the first frame after a discontinuity (start, buffer recreated, frames lost)
 * @param arg   argument passed to fsread_poll()
 */
typedef void (*fsread_cb)(const struct fshare_frame_header *fh, const uint8_t *d1, uint32_t n1,
                          const uint8_t *d2, uint32_t n2, int reset, void *arg);

/**
 * @brief Open the shared frame buffer and its semaphores.
 *
 * A buffer already open is closed first.
 *
 * @return 0, -1 if the buffer or its semaphores are missing (retry later)
 */
int  fsread_open(void);
/** @brief Close the shared frame buffer and its semaphores (nothing if not open). */
void fsread_close(void);
/**
 * @brief Pass the frames written since the previous poll to a callback.
 *
 * Takes the reader lock of the buffer (at most 1 s of waiting for each
 * semaphore); on the first poll, or when the counter of the buffer restarted
 * (new buffer), all the frames in the buffer are passed.
 *
 * @param mask frame types (FT_*) to pass: a frame is passed if its type has a bit of the mask
 * @param cb   called for every frame
 * @param arg  argument for cb
 * @return the number of frames passed to cb (0 also when the lock is not
 *         obtained), -1 on errors (buffer gone: close and open again)
 */
int  fsread_poll(uint16_t mask, fsread_cb cb, void *arg);

#endif
