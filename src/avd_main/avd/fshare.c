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
 * @file fshare.c
 * @brief Writer of the shared frame buffer (see fshare.h).
 *
 * Locking:
 * - fshare_write_lock: held by the writer while it changes the ring, and by
 *   the readers as a group (the first reader takes it, the last one releases it);
 * - fshare_read_lock: protects the readers counter;
 * - fshare_read_notify_N: posted by the writer when slot N has new frames and
 *   its reader is waiting.
 */

#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <semaphore.h>
#include <stdio.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <sys/time.h>
#include <time.h>
#include <unistd.h>

#include "fshare.h"

/** @brief Mapping of the shared memory (NULL if not created). */
static uint8_t *base;
/** @brief Header of the buffer (at base). */
static struct fshare_header *hdr;
/** @brief Data area (ring buffer). */
static uint8_t *ring;
/** @brief Write lock and read lock semaphores. */
static sem_t *sem_write = SEM_FAILED, *sem_read = SEM_FAILED;
/** @brief Notify semaphores of the slots. */
static sem_t *sem_notify[FSHARE_SLOTS];
/** @brief Serializes the writers of this process. */
static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;
/** @brief Counter of the last frame written. */
static uint32_t counter;
/** @brief Size of the shared memory and of the ring. */
static uint32_t shm_size, ring_size;
/** @brief Writes stopped (camera switched off): see fshare_pause(). */
static volatile int paused;

/**
 * @brief Reader slot s.
 * @param s slot number, 0 to #FSHARE_SLOTS - 1
 * @return pointer to the slot in the shared memory
 */
static struct fshare_slot *slot(int s)
{
    return (struct fshare_slot *) (base + sizeof(struct fshare_header) + s * sizeof(struct fshare_slot));
}

/**
 * @brief Open the semaphore if it exists, else create it.
 *
 * Don't recreate it: the readers already running (rRTSPServer, h264grabber,
 * record) keep the one they opened and would never be notified. A write
 * lock left taken by a killed writer is handled in fshare_write().
 *
 * @param name  name of the semaphore
 * @param value initial value if created
 * @return the semaphore, or SEM_FAILED (reported)
 */
static sem_t *sem_get(const char *name, unsigned int value)
{
    sem_t *s;

    s = sem_open(name, O_CREAT | O_RDWR, 0644, value);
    if (s == SEM_FAILED) fprintf(stderr, "fshare: sem_open(%s): %s\n", name, strerror(errno));
    return s;
}

/**
 * @brief Whether the header of an existing buffer can be reused: its positions
 *        are consistent.
 * @return 1 if consistent, 0 otherwise
 */
static int header_valid(void)
{
    return (hdr->used >= 0) && ((uint32_t) hdr->used <= ring_size) &&
           (hdr->write_pos < ring_size) && (hdr->read_pos < ring_size) &&
           ((hdr->read_pos + (uint32_t) hdr->used) % ring_size == hdr->write_pos);
}

/** @brief Create or open the shared frame buffer (see fshare.h). */
int fshare_create(uint32_t size)
{
    char name[32];
    struct stat st;
    int fd, i, existing;

    fd = shm_open(FSHARE_SHM, O_CREAT | O_RDWR, 0644);
    if (fd < 0) {
        fprintf(stderr, "fshare: shm_open: %s\n", strerror(errno));
        return -1;
    }
    /* Keep the size of an existing buffer (previous run): the readers have it mapped */
    existing = (fstat(fd, &st) == 0) && (st.st_size > FSHARE_DATA_OFFSET + 65536);
    if (size == 0) size = existing ? (uint32_t) st.st_size : FSHARE_DEFAULT_SIZE;
    if (existing && (size != (uint32_t) st.st_size)) existing = 0;
    shm_size = size;
    ring_size = size - FSHARE_DATA_OFFSET;
    if (ftruncate(fd, shm_size) < 0) {
        fprintf(stderr, "fshare: ftruncate: %s\n", strerror(errno));
        close(fd);
        return -1;
    }
    base = mmap(NULL, shm_size, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
    close(fd);
    if (base == MAP_FAILED) {
        fprintf(stderr, "fshare: mmap: %s\n", strerror(errno));
        base = NULL;
        return -1;
    }
    hdr = (struct fshare_header *) base;
    ring = base + FSHARE_DATA_OFFSET;
    /*
     * An existing buffer (left by a previous run) is
     * continued, not cleared: the readers already running keep their slot
     * mask (set only once) and their last counter, so the counter goes on from
     * the last frame written (slot_read() takes only counters greater than the
     * last one read).
     */
    if (existing && header_valid()) {
        counter = hdr->last_counter;
        printf("fshare: %s, %u bytes (ring %u), continuing after frame %u\n",
               FSHARE_SHM, shm_size, ring_size, counter);
    } else {
        if (existing) {
            /* Inconsistent positions: empty the ring, keep the slots */
            hdr->used = 0;
            hdr->write_pos = hdr->read_pos = 0;
            counter = hdr->last_counter;
        } else {
            memset(base, 0, shm_size);
        }
        printf("fshare: %s, %u bytes (ring %u), new\n", FSHARE_SHM, shm_size, ring_size);
    }

    sem_write = sem_get(FSHARE_WRITE_LOCK, 1);
    sem_read = sem_get(FSHARE_READ_LOCK, 1);
    if ((sem_write == SEM_FAILED) || (sem_read == SEM_FAILED)) return -1;
    for (i = 0; i < FSHARE_SLOTS; i++) {
        snprintf(name, sizeof(name), FSHARE_READ_NOTIFY, i);
        sem_notify[i] = sem_get(name, 0);
        if (sem_notify[i] == SEM_FAILED) return -1;
    }
    return 0;
}

/** @brief Close the semaphores and unmap the buffer (see fshare.h). */
void fshare_destroy(void)
{
    int i;

    for (i = 0; i < FSHARE_SLOTS; i++)
        if (sem_notify[i] && (sem_notify[i] != SEM_FAILED)) sem_close(sem_notify[i]);
    if (sem_read != SEM_FAILED) sem_close(sem_read);
    if (sem_write != SEM_FAILED) sem_close(sem_write);
    if (base) munmap(base, shm_size);
    base = NULL;
}

/**
 * @brief Copy into the ring at offset pos, wrapping at the end.
 * @param pos offset in the ring
 * @param src data
 * @param n   bytes
 * @return the offset after the data
 */
static uint32_t ring_put(uint32_t pos, const void *src, uint32_t n)
{
    uint32_t first = ring_size - pos;

    if (n <= first) {
        memcpy(ring + pos, src, n);
    } else {
        memcpy(ring + pos, src, first);
        memcpy(ring, (const uint8_t *) src + first, n - first);
    }
    return (pos + n) % ring_size;
}

/**
 * @brief Copy from the ring at offset pos, wrapping at the end.
 * @param dst receives the data
 * @param pos offset in the ring
 * @param n   bytes
 */
static void ring_get(void *dst, uint32_t pos, uint32_t n)
{
    uint32_t first = ring_size - pos;

    if (n <= first) {
        memcpy(dst, ring + pos, n);
    } else {
        memcpy(dst, ring + pos, first);
        memcpy((uint8_t *) dst + first, ring, n - first);
    }
}

/**
 * @brief Take the write lock.
 *
 * The readers hold it only while they copy frames (no blocking calls inside),
 * so a wait longer than 1 s means that the lock was left taken by a killed
 * process (a previous avd or a reader): go on without it, the sem_post() at
 * the end of the write gives it back to everybody. Warned once.
 */
static void write_lock(void)
{
    struct timespec ts;
    static int warned;

    clock_gettime(CLOCK_REALTIME, &ts);
    ts.tv_sec += 1;
    while (sem_timedwait(sem_write, &ts) != 0) {
        if (errno == EINTR) continue;
        if (!warned++) fprintf(stderr, "fshare: write lock stuck, recovered\n");
        return;
    }
}

/** @brief Write one frame, time of now (see fshare.h). */
int fshare_write(uint16_t type, uint16_t stream_counter, uint16_t ref_lost,
                 const uint8_t *data1, uint32_t len1, const uint8_t *data2, uint32_t len2)
{
    return fshare_write_at(type, stream_counter, ref_lost, data1, len1, data2, len2, 0);
}

/**
 * @brief Wall clock time of a monotonic clock time.
 * @param tv     receives the time: now, minus the age of pts
 * @param pts_us CLOCK_MONOTONIC time in us, 0 = now; an age outside 0-2 s is
 *               taken as wrong (now)
 */
static void time_of_pts(struct timeval *tv, uint64_t pts_us)
{
    struct timespec m;
    int64_t age, us;

    gettimeofday(tv, NULL);
    if (!pts_us || clock_gettime(CLOCK_MONOTONIC, &m) < 0) return;
    age = (int64_t) m.tv_sec * 1000000 + m.tv_nsec / 1000 - (int64_t) pts_us;
    if (age <= 0 || age >= 2000000) return;
    us = (int64_t) tv->tv_sec * 1000000 + tv->tv_usec - age;
    tv->tv_sec = (time_t) (us / 1000000);
    tv->tv_usec = (suseconds_t) (us % 1000000);
}

/** @brief Write one frame with its capture time (see fshare.h). */
int fshare_write_at(uint16_t type, uint16_t stream_counter, uint16_t ref_lost,
                    const uint8_t *data1, uint32_t len1, const uint8_t *data2, uint32_t len2,
                    uint64_t pts_us)
{
    struct fshare_frame_header fh, old;
    uint32_t total = sizeof(fh) + len1 + len2;
    struct timeval tv;
    uint32_t pos;
    int s;

    if (paused) return 0;
    /* A key frame of a detailed scene can be larger than half of the ring: only what
     * doesn't fit is refused (a full ring would look empty to the readers) */
    if (!base || (total >= ring_size)) return -1;

    pthread_mutex_lock(&lock);
    time_of_pts(&tv, pts_us);
    if (++counter == 0) counter = 1;
    memset(&fh, 0, sizeof(fh));
    fh.len = len1 + len2;
    fh.counter = counter;
    fh.time_sec = tv.tv_sec;
    fh.time_min = (type & (FT_IDR | FT_SPS | FT_PPS | FT_VPS)) ? tv.tv_sec / 60 : 0;
    fh.time_ms = (uint32_t) (tv.tv_sec * 1000ULL + tv.tv_usec / 1000);
    fh.type = type;
    fh.stream_counter = stream_counter;
    fh.ref_lost = ref_lost;

    write_lock();

    /* Make room: drop the oldest frames */
    while ((uint32_t) (ring_size - hdr->used) < total) {
        ring_get(&old, hdr->read_pos, sizeof(old));
        if (old.len > ring_size - sizeof(old)) {
            /* Corrupted chain (never seen): empty the ring */
            hdr->used = 0;
            hdr->read_pos = hdr->write_pos;
            break;
        }
        hdr->read_pos = (hdr->read_pos + sizeof(old) + old.len) % ring_size;
        hdr->used -= sizeof(old) + old.len;
        if (hdr->used <= 0) {
            hdr->used = 0;
            hdr->read_pos = hdr->write_pos;
        }
    }

    pos = ring_put(hdr->write_pos, &fh, sizeof(fh));
    pos = ring_put(pos, data1, len1);
    if (len2) pos = ring_put(pos, data2, len2);
    __sync_synchronize();
    hdr->write_pos = pos;
    hdr->used += total;
    hdr->last_time = fh.time_ms;
    hdr->last_counter = fh.counter;
    if (total > hdr->size_max) hdr->size_max = total;   /* header included: larger is harmless */

    /* Notify the readers that want this type of frame */
    for (s = 0; s < FSHARE_SLOTS; s++) {
        struct fshare_slot *sl = slot(s);
        uint16_t m = sl->mask;

        if (!(m & type & FSHARE_TYPE_MASK)) continue;
        if ((m & 0x000F) && !(m & type & 0x000F)) continue;
        sl->has_data = 1;
        if (sl->waiting) {
            sl->waiting = 0;
            sem_post(sem_notify[s]);
        }
    }

    sem_post(sem_write);
    pthread_mutex_unlock(&lock);
    return 0;
}

/** @brief Stop or resume the writes (see fshare.h). */
void fshare_pause(int on)
{
    paused = on;
}
