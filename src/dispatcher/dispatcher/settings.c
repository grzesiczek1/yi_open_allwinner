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
 * @file settings.c
 * @brief The camera settings in system.json.
 *
 * The values of system.json are converted to the state at start and on
 * SIGHUP; the changes of the state are written back by the worker.
 */

#include <dirent.h>
#include <limits.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "dispatcher.h"
#include "config.h"

#define SAVE_QUIET      3       /**< seconds without changes before writing */
#define VAL_LEN         32      /**< size of a value as text */

/** @brief Set by SIGHUP: settings_tick() reloads system.json. */
volatile sig_atomic_t settings_reload_flag;
/** @brief The configuration file (system.json). */
static const char *file;

/** @brief Values as in system.json. */
static int s_power = 1, s_led = 1, s_wled = 3, s_record, s_face, s_person, s_animal, s_vehicle;
/** @brief Motion detection zone "x1,y1,x2,y2", empty = off. */
static char *s_zone = "";
/** @brief PTZ position at start "x,y", empty = default. */
static char *s_pos = "";
/** @brief PTZ presets "x,y", empty = none. */
static char *s_preset[8] = { "", "", "", "", "", "", "", "" };
/** @brief Cruise settings. */
static int s_cruise, s_cruise_mode = 1, s_stay = 10, s_stay360 = 10, s_cstart, s_cend = 86400;
/** @brief Power schedules. */
static int s_on, s_on_days, s_on_time, s_off, s_off_days, s_off_time;
/** @brief Keys of avd: same defaults as avd. */
static int s_ai_fps = 5;    /**< detect.ai.fps of avd: only known, never written */
static int s_mirror, s_sens = 1, s_dn, s_track, s_mic = 1, s_babycry, s_abnormal, s_threshold = 50;

/** @brief Buffers of the strings converted from the state. */
static char b_zone[VAL_LEN], b_pos[VAL_LEN], b_preset[8][VAL_LEN];

/** @brief Values of record.mode. */
static const char *const record_names[] = { "motion", "always", "off", NULL };
/** @brief Values of ptz.cruise_mode. */
static const char *const cruise_names[] = { "presets", "360", NULL };
/** @brief Values of detect.motion.sensitivity. */
static const char *const sens_names[] = { "low", "medium", "high", NULL };
/** @brief Values of daynight.mode. */
static const char *const dn_names[] = { "auto", "day", "night", NULL };

/** @brief The settings of system.json handled by dispatcher. */
static const struct cfg_item items[] = {
    { "camera.power", CFG_BOOL, &s_power, 0, 0, NULL, "camera on (ipc_cmd -t)" },
    { "camera.led", CFG_BOOL, &s_led, 0, 0, NULL, "status LED (ipc_cmd -l)" },
    { "camera.white_led", CFG_INT, &s_wled, 0, 255, NULL, "white LED mode (op 0x9c): 1 = on" },
    { "record.mode", CFG_ENUM, &s_record, 0, 0, record_names, "record: motion (on events), always or off (ipc_cmd -v)", 1 },
    { "detect.zone", CFG_STRING, &s_zone, 0, 0, NULL, "x1,y1,x2,y2 in 1280x720 (ipc_cmd -z), empty = off" },
    { "detect.ai.face", CFG_BOOL, &s_face, 0, 0, NULL, "face detection (ipc_cmd -c)" },
    { "detect.ai.person", CFG_BOOL, &s_person, 0, 0, NULL, "AI person detection (ipc_cmd -a)" },
    { "detect.ai.animal", CFG_BOOL, &s_animal, 0, 0, NULL, "AI animal detection (ipc_cmd -N)" },
    { "detect.ai.vehicle", CFG_BOOL, &s_vehicle, 0, 0, NULL, "AI vehicle detection (ipc_cmd -E)" },
    { "detect.ai.fps", CFG_INT, &s_ai_fps, 1, 30, NULL, "", 1 },   /* avd's, here so that detect.ai is complete */
    { "ptz.position", CFG_STRING, &s_pos, 0, 0, NULL, "x,y in steps: position at start (the last one), empty = default" },
    { "ptz.preset_0", CFG_STRING, &s_preset[0], 0, 0, NULL, "x,y in steps, empty = none" },
    { "ptz.preset_1", CFG_STRING, &s_preset[1], 0, 0, NULL, "" },
    { "ptz.preset_2", CFG_STRING, &s_preset[2], 0, 0, NULL, "" },
    { "ptz.preset_3", CFG_STRING, &s_preset[3], 0, 0, NULL, "" },
    { "ptz.preset_4", CFG_STRING, &s_preset[4], 0, 0, NULL, "" },
    { "ptz.preset_5", CFG_STRING, &s_preset[5], 0, 0, NULL, "" },
    { "ptz.preset_6", CFG_STRING, &s_preset[6], 0, 0, NULL, "" },
    { "ptz.preset_7", CFG_STRING, &s_preset[7], 0, 0, NULL, "" },
    { "ptz.cruise", CFG_BOOL, &s_cruise, 0, 0, NULL, "cruise on (ipc_cmd -C)" },
    { "ptz.cruise_mode", CFG_ENUM, &s_cruise_mode, 0, 0, cruise_names, "presets or 360" },
    { "ptz.cruise_stay", CFG_INT, &s_stay, 1, 3600, NULL, "seconds on each preset" },
    { "ptz.cruise_stay_360", CFG_INT, &s_stay360, 1, 3600, NULL, "seconds on each 360 stop" },
    { "ptz.cruise_start", CFG_INT, &s_cstart, 0, 86400, NULL, "cruise period start, seconds of the day" },
    { "ptz.cruise_end", CFG_INT, &s_cend, 0, 86400, NULL, "cruise period end, seconds of the day" },
    { "schedule.on_enable", CFG_BOOL, &s_on, 0, 0, NULL, "scheduled power on (op 0xec)" },
    { "schedule.on_days", CFG_INT, &s_on_days, 0, 127, NULL, "weekdays, bit 0 = Sunday; 0 = once at on_time (epoch)" },
    { "schedule.on_time", CFG_INT, &s_on_time, 0, INT_MAX, NULL, "seconds of the day (local), or epoch when on_days = 0" },
    { "schedule.off_enable", CFG_BOOL, &s_off, 0, 0, NULL, "scheduled power off" },
    { "schedule.off_days", CFG_INT, &s_off_days, 0, 127, NULL, "" },
    { "schedule.off_time", CFG_INT, &s_off_time, 0, INT_MAX, NULL, "" },
    /* keys of avd (ipc_cmd -r, -s, -i, -o, -I, -B, -b, -n) */
    { "video.mirror", CFG_BOOL, &s_mirror, 0, 0, NULL, "", 1 },
    { "detect.motion.sensitivity", CFG_ENUM, &s_sens, 0, 0, sens_names, "", 1 },
    { "daynight.mode", CFG_ENUM, &s_dn, 0, 0, dn_names, "", 1 },
    { "detect.tracking.enable", CFG_BOOL, &s_track, 0, 0, NULL, "", 1 },
    { "audio.enable", CFG_BOOL, &s_mic, 0, 0, NULL, "", 1 },
    { "detect.sound.babycry", CFG_BOOL, &s_babycry, 0, 0, NULL, "", 1 },
    { "detect.sound.abnormal", CFG_BOOL, &s_abnormal, 0, 0, NULL, "", 1 },
    { "detect.sound.threshold", CFG_INT, &s_threshold, 30, 90, NULL, "", 1 },
};
#define N ((int) (sizeof(items) / sizeof(items[0])))  /**< number of settings */

static char saved[N][VAL_LEN];  /**< values in the file */
static char prev[N][VAL_LEN];   /**< values at the previous check */

/**
 * @brief Current value of a setting as text.
 * @param i   index in items
 * @param out receives the value (VAL_LEN bytes)
 */
static void value(int i, char *out)
{
    const struct cfg_item *it = &items[i];

    if (it->type == CFG_STRING) snprintf(out, VAL_LEN, "%s", *(char **) it->var);
    else snprintf(out, VAL_LEN, "%d", *(int *) it->var);
}

/**
 * @brief Parse a position "x,y".
 * @param s text, may be NULL
 * @param x receives x
 * @param y receives y
 * @return 1 if parsed, 0 otherwise
 */
static int parse_xy(const char *s, int *x, int *y)
{
    return s && sscanf(s, "%d,%d", x, y) == 2;
}

/** @brief system.json values -> state. */
static void to_state(void)
{
    int i, x, y, z[4];

    st.power_off = !s_power;
    if (s_power) {
        st.led_off = !s_led;
        st.led_by_power = 0;
    } else {                    /* LED off while the camera is off, back on at power on */
        st.led_off = 1;
        st.led_by_power = s_led;
    }
    st.wled_mode = s_wled;
    st.rec_always = s_record;
    for (i = 0; i < 4; i++) st.motion_area[i] = 0;
    if (sscanf(s_zone, "%d,%d,%d,%d", &z[0], &z[1], &z[2], &z[3]) == 4) {
        st.motion_area[0] = 1;
        st.motion_area[2] = (z[0] & 0xffff) | (z[1] << 16);
        st.motion_area[3] = (z[2] & 0xffff) | (z[3] << 16);
    }
    st.face = s_face;
    st.person = s_person;
    st.animal = s_animal;
    st.vehicle = s_vehicle;
    if (!parse_xy(s_pos, &x, &y)) default_pos(&x, &y);
    st.ptz_def_x = x;
    st.ptz_def_y = y;
    for (i = 0; i < 8; i++) {
        int used = parse_xy(s_preset[i], &x, &y);

        st.presets[i].valid = used;
        st.presets[i].x = used ? x : 0;
        st.presets[i].y = used ? y : 0;
    }
    st.cruise_on = s_cruise;
    st.cruise_mode = s_cruise_mode;
    st.cruise_stay = s_stay;
    st.cruise_stay360 = s_stay360;
    st.cruise_start = s_cstart;
    st.cruise_end = s_cend;
    st.sched_on.enable = s_on;
    st.sched_on.days = s_on_days;
    st.sched_on.time = s_on_time;
    st.sched_off.enable = s_off;
    st.sched_off.days = s_off_days;
    st.sched_off.time = s_off_time;
    st.mirror = s_mirror;
    st.motion_sens = 2 - s_sens;             /* 0 high, 1 medium, 2 low */
    st.daynight = s_dn == 1 ? 2 : 1;         /* IR: 1 on (auto/night), 2 off (day) */
    st.track = s_track;
    st.mic_vol = s_mic ? 100 : 101;
    st.babycry = s_babycry;
    st.abn_sound = s_abnormal;
    st.abn_sens = s_threshold + 10;          /* ipc_cmd -n value = threshold + 10 */
}

/** @brief state -> system.json values. */
static void from_state(void)
{
    int i, sens = st.motion_sens, thr = st.abn_sens - 10;
    int32_t a = st.motion_area[2], b = st.motion_area[3];

    s_power = !st.power_off;
    s_led = s_power ? !st.led_off : st.led_by_power == 1;
    s_wled = st.wled_mode;
    s_record = (st.rec_always >= 0 && st.rec_always <= 2) ? st.rec_always : 0;   /* 2 = off */
    if (st.motion_area[0])
        snprintf(b_zone, VAL_LEN, "%d,%d,%d,%d", a & 0xffff, (a >> 16) & 0xffff, b & 0xffff, (b >> 16) & 0xffff);
    else
        b_zone[0] = 0;
    s_zone = b_zone;
    s_face = st.face != 0;
    s_person = st.person != 0;
    s_animal = st.animal != 0;
    s_vehicle = st.vehicle != 0;
    snprintf(b_pos, VAL_LEN, "%d,%d", st.ptz_def_x, st.ptz_def_y);
    s_pos = b_pos;
    for (i = 0; i < 8; i++) {
        if (st.presets[i].valid == 1)
            snprintf(b_preset[i], VAL_LEN, "%d,%d", st.presets[i].x, st.presets[i].y);
        else
            b_preset[i][0] = 0;
        s_preset[i] = b_preset[i];
    }
    s_cruise = st.cruise_on == 1;
    s_cruise_mode = st.cruise_mode != 0;
    s_stay = st.cruise_stay;
    s_stay360 = st.cruise_stay360;
    s_cstart = st.cruise_start;
    s_cend = st.cruise_end;
    s_on = st.sched_on.enable != 0;
    s_on_days = st.sched_on.days & 0x7f;
    s_on_time = st.sched_on.time;
    s_off = st.sched_off.enable != 0;
    s_off_days = st.sched_off.days & 0x7f;
    s_off_time = st.sched_off.time;
    s_mirror = st.mirror != 0;
    s_sens = sens <= 2 ? 2 - sens : 1;
    if (st.daynight == 2) s_dn = 1;          /* IR off: day */
    else if (s_dn == 1) s_dn = 0;               /* IR on: auto (or night, if it was) */
    s_track = st.track != 0;
    s_mic = st.mic_vol != 101;
    s_babycry = st.babycry != 0;
    s_abnormal = st.abn_sound != 0;
    s_threshold = thr < 30 ? 30 : thr > 90 ? 90 : thr;
}

/**
 * @brief SIGHUP to avd: reload of system.json.
 *
 * Every process named avd (/proc/PID/comm) gets the signal.
 */
static void signal_avd(void)
{
    DIR *d = opendir("/proc");
    struct dirent *e;
    char path[64], name[32];
    FILE *f;

    if (!d) return;
    while ((e = readdir(d))) {
        if (e->d_name[0] < '1' || e->d_name[0] > '9') continue;
        snprintf(path, sizeof(path), "/proc/%s/comm", e->d_name);
        if (!(f = fopen(path, "r"))) continue;
        name[0] = 0;
        if (fgets(name, sizeof(name), f)) name[strcspn(name, "\n")] = 0;
        fclose(f);
        if (strcmp(name, "avd")) continue;
        dlog("settings: reload of avd %s", e->d_name);
        kill(atoi(e->d_name), SIGHUP);
    }
    closedir(d);
}

/**
 * @brief Current values of all the settings as text.
 * @param dst receives N values
 */
static void snapshot(char dst[][VAL_LEN])
{
    int i;

    for (i = 0; i < N; i++) value(i, dst[i]);
}

/**
 * @brief Load system.json into the s_* values (errors and missing file logged).
 * @return as config_load(): 0 file missing (defaults), 1 loaded, -1 on errors
 *         (the valid keys are used)
 */
static int load(void)
{
    int r = config_load(file, items, N);

    if (r < 0) dlog("settings: errors in %s (see above): the valid keys are used", file);
    else if (r == 0) dlog("settings: %s missing: defaults", file);
    return r;
}

/** @brief Load the settings: system.json -> state. */
void settings_init(const char *path)
{
    file = path;
    load();
    to_state();
    from_state();                /* normalized values (e.g. the default position) */
    snapshot(saved);
    memcpy(prev, saved, sizeof(prev));
    dlog("settings: power %s, led %s, record %s, ptz position %s", s_power ? "on" : "off",
         s_led ? "on" : "off", record_names[s_record], s_pos);
}

/**
 * @brief SIGHUP: the file changed; apply it to the state and to the hardware.
 *
 * A change of the power goes through the main loop (op 0x74 / 0x75);
 * otherwise, with the camera on, the status and white LEDs are set.
 */
static void reload(void)
{
    int power = !st.power_off;

    dlog("settings: reload of %s", file);
    load();
    to_state();
    from_state();
    snapshot(saved);
    memcpy(prev, saved, sizeof(prev));
    if (power != s_power) {
        send_self(T_DISPATCH, s_power ? 0x74 : 0x75);
    } else if (s_power) {
        cpld_ioctl(st.led_off ? CPLD_LED_OFF : CPLD_LED_ON);
        cpld_ioctl(st.wled_mode == 1 ? CPLD_WLED_ON : CPLD_WLED_OFF);
    }
}

/** @brief Worker, once a second: save the changes, reload on SIGHUP. */
void settings_tick(void)
{
    static int quiet;
    struct cfg_item changed[N];
    char now[N][VAL_LEN], list[256];
    int i, n = 0, avd = 0, moved = 0;

    if (settings_reload_flag) {
        settings_reload_flag = 0;
        reload();
        quiet = 0;
        return;
    }
    from_state();
    snapshot(now);
    for (i = 0; i < N; i++) {
        if (strcmp(now[i], prev[i])) moved = 1;
        if (strcmp(now[i], saved[i])) changed[n++] = items[i];
    }
    memcpy(prev, now, sizeof(prev));
    if (moved) quiet = 0;
    else quiet++;
    if (!n || quiet < SAVE_QUIET) return;

    list[0] = 0;
    for (i = 0; i < n; i++) {
        if (changed[i].foreign || changed[i].var == &s_power) avd = 1;   /* avd: camera.power too */
        if (strlen(list) + strlen(changed[i].path) + 3 < sizeof(list))
            snprintf(list + strlen(list), sizeof(list) - strlen(list), "%s%s", i ? ", " : "", changed[i].path);
    }
    if (config_save(file, changed, n) < 0) {
        dlog("settings: %s not saved", file);
        quiet = -60;            /* retry in a minute */
        return;
    }
    memcpy(saved, now, sizeof(saved));
    dlog("settings saved: %s", list);
    if (avd) signal_avd();
}
