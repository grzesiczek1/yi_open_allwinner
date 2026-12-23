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
 * @file ptz.c
 * @brief Pan/tilt motors (PTZ models with /dev/ssp).
 *
 * /dev/ssp (ssp_ms41909.ko): two steppers on GPIOs, position in
 * half steps (x 0..xmax = 360 deg, y 0..ymax), clamped only when read; no end
 * switches: calibration drives past the end against the mechanical stop.
 *   0x6d01 get position   struct ptz_pos
 *   0x6d02 move           struct ptz_ctrl {dir, mode, time}: dir 1 y-, 2 y+, 3 x+, 4 x-;
 *                         mode 0 = 3 ms/step, 10 = 2 ms/step; time in 0.1 ms, 0 = full travel
 *   0x6d03 stop
 *   0x6d04 get position, run times in ms (and reset them)
 *
 * Commands from the messages (main thread) are executed by the PTZ thread:
 * cmd 1 preset, 2 preset cruise, 3 360 cruise, 4 manual move, 5 go to x,y,
 * 6 privacy position (power off), 8 motion tracking move.
 */

#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>
#include <sys/ioctl.h>
#include <sys/stat.h>

#include "dispatcher.h"

#define SSP_DEV         "/dev/ssp"      /**< device of ssp_ms41909.ko */
#define MODEL_FILE      "/tmp/sd/yi-hack/model_suffix"  /**< model name */
#define SSP_GET_POS     0x6d01          /**< get position, struct ptz_pos */
#define SSP_MOVE        0x6d02          /**< move, struct ptz_ctrl */
#define SSP_STOP        0x6d03          /**< stop */
#define SSP_GET_RUN     0x6d04          /**< get position, run times in ms (and reset them) */

#define LOCALKO         "/home/app/localko"    /**< kernel modules folder */

/** @brief Argument of #SSP_MOVE. */
struct ptz_ctrl {
    int32_t rsv0, rsv1, dir, mode, time, rsv5, px_us, py_us;    /**< dir 1 y-, 2 y+, 3 x+, 4 x-; mode 0 = 3 ms/step, 10 = 2 ms/step; time in 0.1 ms, 0 = full travel */
};
/** @brief Argument of #SSP_GET_POS and #SSP_GET_RUN. */
struct ptz_pos {
    int32_t x, y, last_dir, rsv3, rsv4, running;    /**< position in half steps, last direction, motor running */
    uint32_t x_run, y_run;      /**< run times in ms (#SSP_GET_RUN) */
};

/** @brief Commands of the PTZ thread. */
enum { C_IDLE, C_PRESET, C_CRUISE_PRESET, C_CRUISE_360, C_MOVE, C_GOTO, C_POWERDOWN, C_WAITSCAN,
       C_TRACK };

/** @brief File descriptor of /dev/ssp, -1 if no PTZ. */
static int fd = -1;
/**
 * @brief Shared by the main and PTZ threads: current command, abort request,
 * end of the hold (tick), stop deadline of a manual move (tick), preset and
 * x,y targets, direction of the manual move.
 */
static volatile int cmd, abort_req, hold_until, watchdog, preset_idx, tgt_x, tgt_y, last_dir;
/** @brief Manual move against an end of x or y, and until when (tick). */
static volatile int edge_x, edge_y, edge_at;
/** @brief Motors in use, PTZ lock (blocks the cruise), motor run seconds of x and y. */
static volatile int running, lock, run_x, run_y;     /* run_x/y: motor run seconds */

/** @brief Models with PTZ. */
static const char *const models[] = {
    "r30gb", "r35gb", "r37gb", "r40ga", "h51ga", "h52ga", "h60ga",
    "q321br_lsx", "qg311r", "b091qp", NULL
};

/* ---- driver -------------------------------------------------------------- */

/**
 * @brief Read the position.
 * @param p receives the position
 * @return result of the ioctl (0, -1 on errors)
 */
static int get_pos(struct ptz_pos *p)
{
    memset(p, 0, sizeof(*p));
    return ioctl(fd, SSP_GET_POS, p);
}

/**
 * @brief Start a move.
 * @param dir  1 y-, 2 y+, 3 x+, 4 x-
 * @param mode 0 = 3 ms/step, 10 = 2 ms/step
 * @param time duration in 0.1 ms, 0 = full travel
 */
static void move(int dir, int mode, int time)
{
    struct ptz_ctrl c = { .dir = dir, .mode = mode, .time = time };

    ioctl(fd, SSP_MOVE, &c);
}

/** @brief Stop the motors and wait (at most about 1 s) until they are still. */
static void stop(void)
{
    struct ptz_pos p;
    int i;

    ioctl(fd, SSP_STOP, 0);
    for (i = 0; i < 1000; i++) {
        if (get_pos(&p) < 0 || !p.running) return;
        msleep(1);
    }
    dlog("ptz: stop timeout");
}

/**
 * @brief Time of a step on the axis of a direction.
 * @param dir direction, 1..4
 * @return hw_per_x (3, 4) or hw_per_y (1, 2), in 0.1 ms
 */
static int per(int dir)
{
    return dir >= 3 ? hw_per_x : hw_per_y;
}

/**
 * @brief Wait the end of a move of steps.
 * @param steps     steps of the move
 * @param p         time of a step, 0.1 ms
 * @param abortable return at once on a new command (abort_req)
 */
static void wait_steps(int steps, int p, int abortable)
{
    struct ptz_pos pos;
    int t = steps * p / 1000, end;

    if (t < 1) t = 1;
    end = tick() + t;
    while (tick() < end) {
        if (abortable && abort_req) return;
        msleep(100);
    }
    while (get_pos(&pos) == 0 && pos.running) {
        if (abortable && abort_req) return;
        msleep(100);
    }
}

/**
 * @brief Move by a number of steps (2 ms/step) and wait the end.
 * @param dir       1 y-, 2 y+, 3 x+, 4 x-
 * @param steps     steps; nothing if <= 0
 * @param abortable return at once on a new command
 */
static void move_steps(int dir, int steps, int abortable)
{
    if (steps <= 0) return;
    stop();
    move(dir, 10, steps * per(dir));
    wait_steps(steps, per(dir), abortable);
}

/**
 * @brief Set the running flag.
 * @param v 1 the PTZ is in use, 0 idle
 */
static void set_running(int v)
{
    running = v;
}

/** @brief Request from the main thread: stop the current action. */
static void abort_seq(void)
{
    abort_req = 1;
    stop();
}

/* ---- movements ----------------------------------------------------------- */

/** @brief Calibration: x against the max stop, y against 0 (full travels, not abortable). */
static void origin(void)
{
    dlog("ptz: calibration");
    move_steps(3, hw_x_max, 0);         /* x against the max stop */
    move_steps(1, hw_y_max, 0);         /* y against 0 */
    stop();
}

/** @brief Re-reference x: full travel against the max stop (abortable). */
static void selfcheck_x(void)
{
    move_steps(3, hw_x_max, 1);
}

/** @brief Re-reference y: full travel against 0 (abortable). */
static void selfcheck_y(void)
{
    move_steps(1, hw_y_max, 1);
}

/**
 * @brief Privacy position (power off): y to the end of its travel (direction
 * from hw_id[1]), then idle.
 */
static void powerdown(void)
{
    move_steps(hw_id[1] == '1' ? 1 : 2, hw_y_max, 0);
    stop();
    set_running(0);
}

/**
 * @brief Go to x,y, one axis after the other.
 *
 * Near 0 the axis is driven into the stop first (-200 / -100 steps) to
 * re-reference it (not y during the 360 cruise).
 * Abortable.
 *
 * @param tx target x, steps
 * @param ty target y, steps
 */
static void go_to(int tx, int ty)
{
    struct ptz_pos p;
    int leg[4], dir[4], i;

    set_running(1);
    stop();
    if (get_pos(&p) < 0) return;
    if (p.x > 200) {
        leg[0] = tx - p.x;
        leg[1] = 0;
    } else {
        leg[0] = -200 - p.x;
        leg[1] = tx; 
    }
    if (p.y > 100 || cmd == C_CRUISE_360) {
        leg[2] = ty - p.y;
        leg[3] = 0;
    } else {
        leg[2] = -100 - p.y;
        leg[3] = ty;
    }
    for (i = 0; i < 4; i++) {
        dir[i] = i < 2 ? (leg[i] > 0 ? 3 : 4) : (leg[i] > 0 ? 2 : 1);
        if (abort_req) break;
        move_steps(dir[i], abs(leg[i]), 1);
    }
    stop();
    set_running(0);
}

/** @brief Go to the default position (the middle if it is not set). */
static void go_default(void)
{
    int x = st.ptz_def_x, y = st.ptz_def_y;

    if (x <= 0 && y <= 0)
        go_to(hw_x_max / 2, hw_y_max - hw_y_max / 2);
    else
        go_to(x > 0 ? x : 0, y > 0 ? y : 0);
}

/** @brief Store the current position as the default position (saved in system.json). */
static void save_pos(void)
{
    struct ptz_pos p;

    if (get_pos(&p) < 0) return;
    if (p.x != st.ptz_def_x || p.y != st.ptz_def_y) ddebug("ptz: position %d,%d", p.x, p.y);
    st.ptz_def_x = p.x;
    st.ptz_def_y = p.y;
}

/**
 * @brief Cruise to run now: enabled, not locked, inside the cruise period
 * (local time).
 * @return 0 none, C_CRUISE_PRESET or C_CRUISE_360 if a cruise is enabled now
 */
static int cruise_check(void)
{
    time_t now;
    struct tm tm;
    int sod;

    if (lock || !st.cruise_on) return 0;
    now = time(NULL) + local_offset();
    gmtime_r(&now, &tm);
    sod = tm.tm_hour * 3600 + tm.tm_min * 60 + tm.tm_sec;
    if (sod < st.cruise_start || sod > st.cruise_end) return 0;

    return st.cruise_mode == 0 ? C_CRUISE_PRESET : C_CRUISE_360;
}

/**
 * @brief Stay at a cruise point.
 * @param seconds time to stay
 * @return 1, 0 if interrupted (new command, or the cruise is no longer the
 *         current one)
 */
static int stay(int seconds)
{
    int end = tick() + seconds * 10;

    while (tick() < end) {
        if (abort_req || cruise_check() != cmd) return 0;
        msleep(200);
    }
    return 1;
}

/**
 * @brief One stop of the 360 cruise.
 *
 * Goes to the next x (steps of 1/8 of the travel, back and forth between
 * the ends) at the default y and stays there (10 s if not set).
 */
static void cruise_360(void)
{
    static int x = 0, step = 1;
    int d = hw_x_max / 8;

    go_to(x, st.ptz_def_y);
    if (!stay(st.cruise_stay360 ? st.cruise_stay360 : 10)) return;
    if (step > 0) {
        x += d;
        if (x + 299 >= hw_x_max) { x = hw_x_max; step = -1; }
    } else {
        x -= d;
        if (x < 300) { x = 0; step = 1; }
    }
}

/**
 * @brief One pass of the preset cruise.
 *
 * Visits the valid presets sorted by x, alternately in one direction and in
 * the other, staying at each one (10 s if not set); re-references x after
 * many moves.
 */
static void cruise_preset(void)
{
    static int dir = 1, last = -1, visits;
    int idx[8], xs[8], n = 0, i, j, k;

    for (i = 0; i < 8; i++)
        if (st.presets[i].valid == 1) {
            idx[n] = i;
            xs[n++] = st.presets[i].x;
        }
    if (!n) {
        msleep(500);
        return;
    }
    for (i = 0; i < n; i++)             /* sort by x */
        for (j = i + 1; j < n; j++)
            if (xs[j] < xs[i]) {
                k = xs[i]; xs[i] = xs[j]; xs[j] = k;
                k = idx[i]; idx[i] = idx[j]; idx[j] = k;
            }
    for (i = 0; i < n; i++) {
        k = idx[dir > 0 ? i : n - 1 - i];
        if (k == last && n > 1) continue;       /* the turnaround point, just visited */
        go_to(st.presets[k].x, st.presets[k].y);
        last = k;
        if (!stay(st.cruise_stay ? st.cruise_stay : 10)) return;
        visits++;
    }
    dir = -dir;
    if (visits > 29 && dir > 0) {       /* re-reference after many moves */
        visits = 0;
        selfcheck_x();
    }
}


/* ---- thread -------------------------------------------------------------- */

/** @brief PTZ thread. */
void *ptz_thread(void *arg)
{
    struct ptz_pos p;
    int init = 0, check_y = 0, was_holding = 0, rt_at = tick() + 600;
    int last_x = 0, last_y = 0;

    (void) arg;
    if (cfg.ptz_calibrate) origin();
    if (st.power_off) powerdown();

    for (;;) {
        int c;

        if (cmd == C_IDLE) cmd = cruise_check();
        c = cmd;
        if (c == C_IDLE) set_running(0);
        if (c == C_POWERDOWN) {
            check_y = 1;
            if (st.power_off) {
                init = 0;
                powerdown();
            }
            cmd = C_IDLE;
        }
        if (tick() > rt_at) {           /* motor run time, periodic re-reference */
            memset(&p, 0, sizeof(p));
            if (ioctl(fd, SSP_GET_RUN, &p) == 0) {
                run_x += p.x_run / 1000;
                run_y += p.y_run / 1000;
            }
            rt_at = tick() + 600;
        }
        if (st.power_off || c == C_POWERDOWN) {
            msleep(500);
            continue;
        }
        if (abort_req) {
            abort_req = 0;
            if (c != C_MOVE && c != C_TRACK) hold_until = 0;
        }
        if (!init) {                    /* boot or power on: back to the default position */
            if (check_y) selfcheck_y();
            if (!cruise_check()) go_default();
            check_y = 0;
            init = 1;
            msleep(500);
            continue;
        }
        if (hold_until >= tick()) {
            was_holding = 1;
        } else if (was_holding) {       /* a hold just expired */
            was_holding = 0;
            if (c == C_TRACK && !cruise_check()) go_default();
            if (c == C_MOVE) save_pos();
            if (c != C_CRUISE_PRESET && c != C_CRUISE_360) cmd = C_IDLE;
        } else {
            switch (c) {
            case C_PRESET:
                if (preset_idx >= 0 && preset_idx < 8 && st.presets[preset_idx].valid == 1)
                    go_to(st.presets[preset_idx].x, st.presets[preset_idx].y);
                hold_until = tick() + 100;
                break;
            case C_CRUISE_PRESET:
                cruise_preset();
                break;
            case C_CRUISE_360:
                cruise_360();
                break;
            case C_GOTO: {
                int tx = tgt_x, ty = tgt_y;

                if (get_pos(&p) == 0) {
                    if (hw_id[1] == '1') tx = 2 * p.x - tx;
                    if (hw_id[2] == '1') ty = 2 * p.y - ty;
                }
                go_to(tx, ty);
                edge_x = edge_y = 0;
                hold_until = tick() + 100;
                break;
            }
            case C_IDLE:
                if (run_x - last_x >= 60) {
                    last_x = run_x;
                    selfcheck_x();
                    go_default();
                }
                if (run_y - last_y >= 20) {
                    last_y = run_y;
                    selfcheck_y();
                    go_default();
                }
                break;
            }
        }
        if (!running && cmd == C_IDLE && hold_until < tick()) save_pos();
        if (watchdog > 0 && watchdog < tick()) {
            dlog("ptz: no message, stop");
            stop();
            watchdog = 0;
            set_running(0);
            last_dir = 0;
            edge_x = edge_y = 0;
        }
        msleep(500);
    }
    return NULL;
}

/**
 * @brief Model with pan/tilt motors.
 *
 * The /home of the other models has ssp_ms41909.ko anyway (shared with the
 * PTZ models), and the hw string doesn't tell (all '0' when the flash has
 * none): the model name. Without the model file the PTZ is tried as before.
 *
 * @return 1 for a model with motors
 */
static int has_motors(void)
{
    char m[32] = "";
    FILE *f;
    int i;

    f = fopen(MODEL_FILE, "r");
    if (!f) return 1;
    if (!fgets(m, sizeof(m), f)) m[0] = 0;
    fclose(f);
    m[strcspn(m, "\r\n")] = 0;
    for (i = 0; models[i]; i++)
        if (!strcmp(m, models[i])) return 1;
    return 0;
}

/** @brief Open the PTZ. */
int ptz_init(void)
{
    const char *localko = LOCALKO "/ssp_ms41909.ko";
    char cmdline[128];

    if (!cfg.ptz) return -1;
    if (!has_motors()) {
        dlog("ptz: no motors on this model");
        return -1;
    }
    if (hw_id[22] == '2') {
        dlog("ptz: UART PTZ not supported");
        return -1;
    }
    /*
     * The ssp_ms41909.ko reads the x/y speed codes at hw[47] and hw[48], after
     * the 32 characters of the hw string.
     * Padded with '0' in case a PTZ model has that module: speed code 0 = 2000
     * us per step. Some module reads only the first 32 characters.
     */
    if (access(SSP_DEV, F_OK) != 0 && access(localko, R_OK) == 0) {
        snprintf(cmdline, sizeof(cmdline), "insmod %s hw=%.32s%s", localko, hw_id,
                 "00000000000000000");
        run(cmdline, NULL, 0, 10);
        sleep(1);
    }
    fd = open(SSP_DEV, O_RDWR);
    if (fd < 0) {
        ddebug("ptz: %s: %s", SSP_DEV, strerror(errno));
        return -1;
    }
    dlog("ptz: %dx%d steps", hw_x_max, hw_y_max);
    return 0;
}

/* ---- messages (main thread) ---------------------------------------------- */

/**
 * @brief Argument of a message: 32 bit integer of the payload.
 * @param p   message (header and payload)
 * @param len length of the message
 * @param i   index of the argument
 * @return the argument, 0 if the message is too short
 */
static int arg(const uint8_t *p, int len, int i)
{
    return len >= 16 + 4 * (i + 1) ? ((const int32_t *) (p + 16))[i] : 0;
}

/**
 * @brief Manual move (main thread).
 *
 * The move goes on while the messages repeat: a message every 3 s at least
 * keeps it going (watchdog). The directions are swapped when the image is
 * mirrored; no move against an end already reached.
 *
 * @param h   header of the message (unused)
 * @param dir 1 up, 2 down, 3 left, 4 right
 */
static void manual_move(const struct msg_head *h, int dir)
{
    struct ptz_pos p;

    if (st.power_off) return;
    if (edge_at <= tick()) last_dir = 0;
    set_running(1);
    if (st.mirror) dir = dir == 1 ? 2 : dir == 2 ? 1 : dir == 3 ? 4 : dir == 4 ? 3 : dir;
    hold_until = tick() + 100;
    watchdog = tick() + 30;
    cmd = C_MOVE;
    if (dir == last_dir) return;        /* repeated message: keep moving */
    abort_seq();
    msleep(20);
    if (get_pos(&p) == 0) {
        edge_x = (dir == 3 && p.x >= hw_x_max) || (dir == 4 && p.x <= 0);
        edge_y = (dir == 2 && p.y >= hw_y_max) || (dir == 1 && p.y <= 0);
        edge_at = tick() + 5 + (dir >= 3 ? (dir == 3 ? hw_x_max - p.x : p.x) / 40
                                         : (dir == 2 ? hw_y_max - p.y : p.y) / 25);
    }
    last_dir = dir;
    if (!edge_x && !edge_y) move(dir, 0, 0);
}

/** @brief Power off: stop the current action and go to the privacy position. */
void ptz_power_off(void)
{
    if (fd < 0) return;
    abort_seq();
    cmd = C_POWERDOWN;
}

/** @brief Power on: marks the PTZ as running. */
void ptz_power_on(void)
{
    if (fd < 0) return;
    set_running(1);
}

/** @brief PTZ messages; returns 1 if handled. */
int ptz_handle(const struct msg_head *h, const uint8_t *p, int len)
{
    struct ptz_pos pos;
    int i, a0 = arg(p, len, 0), a1 = arg(p, len, 1);

    switch (h->main) {
    case 0x4000:                        /* add preset: current position, first free slot */
        if (fd < 0 || get_pos(&pos) < 0) break;
        for (i = 0; i < 8; i++)
            if (st.presets[i].valid != 1) {
                st.presets[i].valid = 1;
                st.presets[i].x = pos.x;
                st.presets[i].y = pos.y;
                break;
            }
        break;
    case 0x4001:                        /* delete preset */
        if (a0 >= 0 && a0 < 8) {
            st.presets[a0].valid = st.presets[a0].x = st.presets[a0].y = 0;
        }
        break;
    case 0x4002:                        /* go to preset */
        if (fd < 0 || a0 < 0 || a0 > 7) break;
        set_running(1);
        abort_seq();
        preset_idx = a0;
        cmd = C_PRESET;
        break;
    case 0x4003:                        /* cruise mode (0 presets, 1 360) and stay time */
        st.cruise_mode = a0;
        if (a0 == 0) st.cruise_stay = a1 ? a1 : 10;
        else st.cruise_stay360 = a1 ? a1 : 10;
        if ((a0 == 0 && cmd == C_CRUISE_360) || (a0 != 0 && cmd == C_CRUISE_PRESET)) {
            abort_seq();
            cmd = C_IDLE;
        }
        break;
    case 0x4004:                        /* cruise start */
        if (st.cruise_on != 1) {
            st.cruise_on = 1;
        }
        if (fd >= 0) {
            set_running(1);
            abort_seq();
            cmd = cruise_check();
        }
        break;
    case 0x4005:                        /* cruise stop */
        if (st.cruise_on == 1) {
            st.cruise_on = 0;
        }
        if (fd >= 0 && (cmd == C_CRUISE_PRESET || cmd == C_CRUISE_360)) {
            abort_seq();
            cmd = C_IDLE;
        }
        set_running(0);
        break;
    case 0x4006:                        /* move: p0 direction 1 up, 2 down, 3 left, 4 right */
        if (fd >= 0) manual_move(h, a0);
        break;
    case 0x4007:                        /* stop */
        if (fd < 0) break;
        watchdog = 0;
        abort_req = 1;
        stop();
        last_dir = 0;
        set_running(0);
        edge_x = edge_y = 0;
        save_pos();
        break;
    case 0x4008:                        /* go to 0, 800 */
    case 0x4009:                        /* jump: p0, p1 0..100, 50 = no movement */
        if (fd < 0 || get_pos(&pos) < 0) break;
        set_running(1);
        abort_seq();
        if (h->main == 0x4008) {
            tgt_x = 0;
            tgt_y = 800;
        } else {
            int dx = (a0 - 50) * 911 / 100, dy = (a1 - 50) * 694 / 100;

            if (st.mirror) { dx = -dx; dy = -dy; }
            tgt_x = pos.x + dx > 0 ? pos.x + dx : 0;
            tgt_y = pos.y + dy > 0 ? pos.y + dy : 0;
            edge_x = (pos.x <= 0 && dx <= 0) || (pos.x >= hw_x_max && dx >= 0);
            edge_y = (pos.y <= 0 && dy <= 0) || (pos.y >= hw_y_max && dy >= 0);
        }
        hold_until = tick() + 100;
        cmd = C_GOTO;
        break;
    case 0x400a:                        /* cruise period, seconds of the day */
        st.cruise_start = a0;
        st.cruise_end = a1;
        break;
    case 0x400b:                        /* motion tracking */
        st.track = a0;
        if (!a0 && fd >= 0 && cmd == C_TRACK) {
            stop();
            set_running(0);
        }
        break;
    case 0x400c:                        /* go to absolute x, y (steps) */
        if (fd < 0) break;
        abort_seq();
        tgt_x = a0;
        tgt_y = a1;
        hold_until = tick() + 100;
        cmd = C_GOTO;
        break;
    case 0x1025:                        /* PTZ lock (blocks the cruise) */
        if (fd >= 0) abort_seq();
        lock = 1;
        cmd = C_IDLE;
        hold_until = tick() + 50;
        break;
    case 0x1026:
        lock = 0;
        break;
    default:
        return 0;
    }
    return 1;
}
