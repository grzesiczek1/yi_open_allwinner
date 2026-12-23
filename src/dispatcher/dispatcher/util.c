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
 * @file util.c
 * @brief Log, commands with timeout, sleep, cpld ioctl.
 */

#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>
#include <sys/ioctl.h>
#include <sys/select.h>
#include <sys/wait.h>

#include "dispatcher.h"
#include "config.h"

/**
 * @brief Write a log line on stderr: local time (HH:MM:SS.mmm), "dispatcher:"
 * and the message (at most 511 characters).
 * @param fmt printf format
 * @param ap  arguments of the format
 */
static void vlog(const char *fmt, va_list ap)
{
    struct timespec ts;
    struct tm tm;
    char buf[512];

    clock_gettime(CLOCK_REALTIME, &ts);
    localtime_r(&ts.tv_sec, &tm);
    vsnprintf(buf, sizeof(buf), fmt, ap);
    fprintf(stderr, "%02d:%02d:%02d.%03ld dispatcher: %s\n", tm.tm_hour, tm.tm_min, tm.tm_sec,
            ts.tv_nsec / 1000000, buf);
}

/** @brief Log a message on stderr. */
void dlog(const char *fmt, ...)
{
    va_list ap;

    va_start(ap, fmt);
    vlog(fmt, ap);
    va_end(ap);
}

/** @brief Log a debug message, only when cfg.debug is set. */
void ddebug(const char *fmt, ...)
{
    va_list ap;

    if (!cfg.debug) return;
    va_start(ap, fmt);
    vlog(fmt, ap);
    va_end(ap);
}

/** @brief Sleep, resumed after the signals. */
void msleep(int ms)
{
    struct timespec ts = { ms / 1000, (ms % 1000) * 1000000L };

    while (nanosleep(&ts, &ts) < 0 && errno == EINTR)
        ;
}

/** @brief 100 ms tick, monotonic. */
int tick(void)
{
    struct timespec ts;

    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (int) (ts.tv_sec * 10 + ts.tv_nsec / 100000000);
}

/** @brief Offset of the local time from UTC, seconds (schedules, cruise period). */
int local_offset(void)
{
    time_t now = time(NULL);
    struct tm tm;

    localtime_r(&now, &tm);
    return (int) tm.tm_gmtoff;
}

/**
 * @brief Time zone of the process: $TZ, else system.timezone of system.json
 * (config_tz()).
 */
void set_timezone(const char *config_file)
{
    const char *tz = config_tz(config_file);

    dlog("time zone %s (UTC%+d s)", *tz ? tz : "UTC", local_offset());
}

/** @brief Run a shell command with a timeout, collecting its stdout. */
int run(const char *cmd, char *out, int size, int timeout_s)
{
    int pfd[2], n = 0, r, status;
    pid_t pid;
    struct timespec t0, t;
    char tmp[256];

    if (pipe(pfd) < 0) return -1;
    pid = fork();
    if (pid < 0) {
        close(pfd[0]);
        close(pfd[1]);
        return -1;
    }
    if (pid == 0) {
        int fd = open("/dev/null", O_RDWR);
        setpgid(0, 0);
        dup2(fd, 0);
        dup2(pfd[1], 1);
        if (!cfg.debug) dup2(fd, 2);
        close(pfd[0]);
        close(pfd[1]);
        if (fd > 2) close(fd);
        execl("/bin/sh", "sh", "-c", cmd, (char *) NULL);
        _exit(127);
    }
    close(pfd[1]);
    ddebug("run: %s", cmd);
    clock_gettime(CLOCK_MONOTONIC, &t0);
    for (;;) {
        fd_set rf;
        struct timeval tv = { 1, 0 };

        clock_gettime(CLOCK_MONOTONIC, &t);
        if (t.tv_sec - t0.tv_sec >= timeout_s) {
            dlog("timeout: %s", cmd);
            kill(-pid, SIGKILL);
            n = -1;
            break;
        }
        FD_ZERO(&rf);
        FD_SET(pfd[0], &rf);
        if (select(pfd[0] + 1, &rf, NULL, NULL, &tv) <= 0) continue;
        if (out && n < size - 1)
            r = read(pfd[0], out + n, size - 1 - n);
        else
            r = read(pfd[0], tmp, sizeof(tmp));
        if (r <= 0) break;
        if (out && n < size - 1) n += r;
    }
    close(pfd[0]);
    while (waitpid(pid, &status, 0) < 0 && errno == EINTR)
        ;
    if (out && n >= 0) out[n] = 0;
    else if (out) out[0] = 0;
    return n;
}

/** @brief ioctl on /dev/cpld_periph without argument. */
int cpld_ioctl(unsigned long req)
{
    return cpld_fd < 0 ? -1 : ioctl(cpld_fd, req, 0);
}

/** @brief ioctl on /dev/cpld_periph with an argument. */
int cpld_ioctl_arg(unsigned long req, void *arg)
{
    return cpld_fd < 0 ? -1 : ioctl(cpld_fd, req, arg);
}

/** @brief Random string of letters and digits. */
void rand_str(char *dst, int n)
{
    static const char set[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789";
    unsigned char r[64];
    int fd = open("/dev/urandom", O_RDONLY), i;

    if (n > (int) sizeof(r)) n = sizeof(r);
    if (fd < 0 || read(fd, r, n) != n)
        for (i = 0; i < n; i++) r[i] = rand();
    if (fd >= 0) close(fd);
    for (i = 0; i < n; i++) dst[i] = set[r[i] % 62];
    dst[n] = 0;
}
