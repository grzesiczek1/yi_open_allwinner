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
 * @file fsread.c
 * @brief Polling reader of /fshare_frame_buf (see fsread.h).
 */

#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <semaphore.h>
#include <stdio.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#include "fsread.h"

static int fd = -1;                     /**< descriptor of the shared memory, -1 = closed */
static uint8_t *base;                   /**< mapping of the shared memory, NULL = closed */
static uint32_t shm_size, ring_size;    /**< bytes: whole shared memory, ring of the frames */
static sem_t *sem_read = SEM_FAILED, *sem_write = SEM_FAILED;   /**< semaphores of the readers-writer lock */
static uint32_t last;           /**< counter of the last frame passed on */
static int started;                     /**< a poll was done since the open (last is valid) */

/** @brief Close the shared frame buffer and its semaphores. */
void fsread_close(void)
{
    if (base) munmap(base, shm_size);
    base = NULL;
    if (fd >= 0) close(fd);
    fd = -1;
    if (sem_read != SEM_FAILED) sem_close(sem_read);
    if (sem_write != SEM_FAILED) sem_close(sem_write);
    sem_read = sem_write = SEM_FAILED;
    started = 0;
}

/** @brief Open the shared frame buffer and its semaphores. */
int fsread_open(void)
{
    struct stat st;

    fsread_close();
    fd = shm_open(FSHARE_SHM, O_RDWR, 0);
    if (fd < 0) return -1;
    if (fstat(fd, &st) < 0 || st.st_size <= FSHARE_DATA_OFFSET + 65536) goto fail;
    shm_size = st.st_size;
    ring_size = shm_size - FSHARE_DATA_OFFSET;
    base = mmap(NULL, shm_size, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
    if (base == MAP_FAILED) {
        base = NULL;
        goto fail;
    }
    sem_read = sem_open(FSHARE_READ_LOCK, O_RDWR);
    sem_write = sem_open(FSHARE_WRITE_LOCK, O_RDWR);
    if (sem_read == SEM_FAILED || sem_write == SEM_FAILED) goto fail;
    return 0;
fail:
    fsread_close();
    return -1;
}

/**
 * @brief Wait for a semaphore, with a timeout (restarted after signals).
 * @param s  semaphore
 * @param ms maximum wait in ms
 * @return 0, -1 on timeout or errors
 */
static int timed_wait(sem_t *s, int ms)
{
    struct timespec ts;

    clock_gettime(CLOCK_REALTIME, &ts);
    ts.tv_sec += ms / 1000;
    ts.tv_nsec += (ms % 1000) * 1000000L;
    if (ts.tv_nsec >= 1000000000L) {
        ts.tv_sec++;
        ts.tv_nsec -= 1000000000L;
    }
    while (sem_timedwait(s, &ts) != 0)
        if (errno != EINTR) return -1;
    return 0;
}

/**
 * @brief Take the reader lock of the buffer.
 *
 * The count of the readers is in the header, protected by the read semaphore;
 * the first reader takes the write semaphore (the writer waits for it). Each
 * semaphore is waited for at most 1 s.
 *
 * @param h header of the shared buffer
 * @return 0, -1 if not obtained
 */
static int reader_lock(struct fshare_header *h)
{
    if (timed_wait(sem_read, 1000) < 0) return -1;
    h->readers++;
    if (h->readers == 1 && timed_wait(sem_write, 1000) < 0) {
        h->readers--;
        sem_post(sem_read);
        return -1;
    }
    sem_post(sem_read);
    return 0;
}

/**
 * @brief Release the reader lock taken with reader_lock().
 *
 * The last reader releases the write semaphore.
 *
 * @param h header of the shared buffer
 */
static void reader_unlock(struct fshare_header *h)
{
    while (sem_wait(sem_read) != 0 && errno == EINTR);
    if (h->readers > 0) h->readers--;
    if (h->readers == 0) sem_post(sem_write);
    sem_post(sem_read);
}

/**
 * @brief Copy bytes out of the ring, wrapping around its end.
 * @param dst destination
 * @param pos offset in the ring
 * @param n   bytes to copy
 */
static void ring_get(void *dst, uint32_t pos, uint32_t n)
{
    const uint8_t *ring = base + FSHARE_DATA_OFFSET;
    uint32_t first = ring_size - pos;

    if (n <= first) {
        memcpy(dst, ring + pos, n);
    } else {
        memcpy(dst, ring + pos, first);
        memcpy((uint8_t *) dst + first, ring, n - first);
    }
}

/** @brief Pass the frames written since the previous poll to a callback. */
int fsread_poll(uint16_t mask, fsread_cb cb, void *arg)
{
    struct fshare_header *h = (struct fshare_header *) base;
    const uint8_t *ring = base + FSHARE_DATA_OFFSET;
    struct fshare_frame_header fh;
    struct stat st;
    uint32_t pos, left, newest;
    int n = 0, reset = 0, first = 1, all = 0;

    if (!base) return -1;
    /* avd restarted with another size: the mapping is no longer valid */
    if (fstat(fd, &st) < 0 || (uint32_t) st.st_size != shm_size) return -1;
    if (h->last_counter == last && started) return 0;
    if (reader_lock(h) < 0) return 0;

    newest = h->last_counter;
    if (!started || (int32_t) (newest - last) < 0) {
        reset = all = 1;        /* first poll, or the counter restarted (new buffer): take everything */
        started = 1;
    }
    pos = h->read_pos;
    left = (h->used > 0 && (uint32_t) h->used <= ring_size) ? (uint32_t) h->used : 0;
    while (left >= sizeof(fh) && pos < ring_size) {
        uint32_t total, dpos, n1;

        ring_get(&fh, pos, sizeof(fh));
        total = sizeof(fh) + fh.len;
        if (fh.len > ring_size - sizeof(fh) || total > left) break;     /* never seen */
        if (all) {
            /* take everything */
        } else if ((int32_t) (fh.counter - last) <= 0) {
            goto next;
        } else if (first && fh.counter != last + 1) {
            reset = 1;          /* the oldest new frame is not the next one: frames lost */
        }
        first = 0;
        if (fh.type & mask) {
            dpos = (pos + sizeof(fh)) % ring_size;
            n1 = ring_size - dpos;
            if (fh.len <= n1)
                cb(&fh, ring + dpos, fh.len, NULL, 0, reset, arg);
            else
                cb(&fh, ring + dpos, n1, ring, fh.len - n1, reset, arg);
            reset = 0;
            n++;
        }
next:
        pos = (pos + total) % ring_size;
        left -= total;
    }
    last = newest;
    reader_unlock(h);
    return n;
}
