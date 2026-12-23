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
 * @file worker.c
 * @brief Worker thread: power schedules and settings, every second.
 */

#include <stdio.h>
#include <time.h>
#include <unistd.h>

#include "dispatcher.h"

/**
 * @brief Check a power schedule entry and switch the camera when it is due.
 *
 * Weekly entries match the hour and minute of the local time on the days of
 * the mask, one shot entries the minute of the absolute time; an entry acts
 * at most once a minute and only if the camera is in the other power state.
 *
 * @param s  entry {enable, weekday mask (0 = one shot, time absolute), time}
 * @param on 1 = power on entry, 0 = power off entry
 */
static void schedule_check(volatile struct sched *s, int on)
{
    static time_t done[2];
    int32_t en = s->enable, rep = s->days, t = s->time;
    time_t now = time(NULL) + local_offset();
    struct tm tm;
    int match;

    if (!en || st.power_off != on || now / 60 == done[on]) return;
    gmtime_r(&now, &tm);
    if (rep)
        match = (rep & (1 << tm.tm_wday)) && (now % 86400) / 3600 == (t % 86400) / 3600 &&
                (now % 3600) / 60 == (t % 3600) / 60;
    else
        match = now / 60 == t / 60;
    if (!match) return;
    done[on] = now / 60;
    dlog("schedule: power %s", on ? "on" : "off");
    send_self(T_DISPATCH, on ? 0x74 : 0x75);
}

/** @brief Worker thread. */
void *worker_thread(void *arg)
{
    (void) arg;
    for (;;) {
        sleep(1);
        schedule_check(&st.sched_on, 1);
        schedule_check(&st.sched_off, 0);
        settings_tick();
    }
    return NULL;
}
