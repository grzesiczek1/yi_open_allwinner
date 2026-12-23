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
 * @file dispatcher.h
 * @brief Message router of the Yi cameras.
 *
 * Common declarations of dispatcher: message format, state, cpld ioctls,
 * options and the functions of every source file, grouped by file.
 */

#ifndef DISPATCHER_H
#define DISPATCHER_H

#include <stdint.h>
#include <mqueue.h>
#include <pthread.h>
#include <signal.h>

/** @name Message queues */
/** @{ */

#define MQ_DISPATCH     "/ipc_dispatch"         /**< queue of dispatcher: messages of the other programs */
#define MQ_AVD          "/ipc_rmm"              /**< queue of avd */
#define MQ_MSG_SIZE     512                     /**< maximum size of a message */

/** @brief Message header (16 bytes, little endian), payload follows. */
struct msg_head {
    uint32_t target;            /**< bitmask of the receivers, T_* */
    uint32_t source;            /**< bitmask of the sender */
    uint16_t main;              /**< operation */
    uint16_t sub;               /**< usually = main */
    uint32_t len;               /**< payload length (not always reliable) */
};

#define T_DISPATCH      0x001   /**< dispatcher */
#define T_AVD           0x002   /**< avd */
#define T_RCD           0x010   /**< record */

/** @} */

/** @brief Power schedule. */
struct sched {
    int32_t enable;             /**< schedule enabled */
    int32_t days;               /**< weekday mask, 0 = one shot (time absolute) */
    int32_t time;               /**< seconds of the day (local), or epoch when days = 0 */
};

/** @brief PTZ preset. */
struct preset {
    int32_t valid, x, y;        /**< valid: 1 if the slot is used; x, y: position in steps */
};

/**
 * @brief State of dispatcher.
 *
 * Shared by the main, worker and PTZ threads (hence volatile). Only what is
 * used: the settings of system.json (settings.c) and what the messages change.
 */
struct state {
    int32_t power_off;          /**< camera switched off (privacy) */
    int32_t led_off;            /**< status LED off */
    int32_t led_by_power;       /**< LED turned off by the power off: back on at power on */
    int32_t wled_mode;          /**< white LED: 1 on */
    int32_t rec_always;         /**< 0 on motion, 1 always, 2 off */
    int32_t mirror;             /**< image mirrored (PTZ directions swapped) */
    int32_t motion_area[4];     /**< enable, -, x1 | y1 << 16, x2 | y2 << 16 */
    int32_t face, person, animal, vehicle;   /**< AI detections */
    int32_t daynight;           /**< IR: 1 on, 2 off */
    uint8_t motion_sens;        /**< 0 high, 1 medium, 2 low */
    uint8_t abn_sens;           /**< abnormal sound threshold + 10 */
    int32_t mic_vol;            /**< 100 on, 101 off */
    int32_t babycry, abn_sound; /**< baby cry and abnormal sound detection */
    struct sched sched_on, sched_off;   /**< power on and power off schedules */
    /* PTZ */
    int32_t ptz_def_x, ptz_def_y;       /**< default position */
    struct preset presets[8];   /**< PTZ presets */
    int32_t cruise_on;          /**< cruise enabled */
    int32_t cruise_mode;        /**< 0 presets, 1 360 */
    int32_t cruise_stay;        /**< seconds at a preset */
    int32_t cruise_stay360;     /**< seconds at a 360 stop */
    int32_t cruise_start, cruise_end;   /**< seconds of the day */
    int32_t track;              /**< motion tracking */
};
/** @brief The state of dispatcher (dispatcher.c). */
extern volatile struct state st;

/** @name /dev/cpld_periph ioctls (status/white LED, reset button) */
/** @{ */

#define CPLD_DEV        "/dev/cpld_periph"      /**< device of the cpld_periph driver */
#define CPLD_LED_BLUE   0x7001  /**< blue LED on (connected) */
#define CPLD_LED_RESET1 0x7002
#define CPLD_LED_CONN   0x7004
#define CPLD_LED_RESET2 0x7009
#define CPLD_LED_STEADY 0x700a  /**< orange LED off */
#define CPLD_RESET_BTN  0x700e
#define CPLD_LED_OFF    0x701b  /**< status LED off */
#define CPLD_LED_ON     0x701c  /**< status LED on */
#define CPLD_WLED_ON    0x7021  /**< white LED */
#define CPLD_WLED_OFF   0x7022  /**< white LED off */

/** @} */

/** @name Configuration (dispatcher.json) */
/** @{ */

/** @brief Options of dispatcher (section "dispatcher" of the configuration file). */
struct dcfg {
    int mux_queues;             /**< /ipc_dispatch_1..N copies */
    int ptz;                    /**< PTZ thread */
    int ptz_calibrate;          /**< origin calibration at boot */
    int debug;                  /**< debug messages */
};
/** @brief The options (dispatcher.c). */
extern struct dcfg cfg;

/** @} */

/** @name Globals */
/** @{ */

/** @brief Queues /ipc_dispatch and /ipc_rmm ((mqd_t) -1 if not open). */
extern mqd_t q_dispatch, q_avd;
/** @brief File descriptor of /dev/cpld_periph, -1 if not open. */
extern int cpld_fd;

/** @} */

/** @name Log (util.c) */
/** @{ */

/**
 * @brief Log a message on stderr.
 *
 * The line is prefixed with the local time (HH:MM:SS.mmm) and "dispatcher:".
 *
 * @param fmt printf format, followed by its arguments
 */
void dlog(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
/**
 * @brief Log a debug message, as dlog(), only when cfg.debug is set.
 * @param fmt printf format, followed by its arguments
 */
void ddebug(const char *fmt, ...) __attribute__((format(printf, 1, 2)));

/** @} */

/** @name ipc.c */
/** @{ */

/**
 * @brief Open the message queues.
 *
 * /ipc_dispatch and /ipc_rmm with 8 x 512 bytes, mode
 * 0666 (other programs open them without O_CREAT); the listener queues
 * /ipc_dispatch_1..N (cfg.mux_queues, at most 16) with 64 messages, mode 0644.
 * All the queues are non-blocking.
 *
 * @return 0, or -1 if /ipc_dispatch can't be opened
 */
int  ipc_open(void);
/**
 * @brief Copy of a received message to the listeners (/ipc_dispatch_1..N).
 *
 * A full listener queue is skipped.
 *
 * @param buf message
 * @param len length of the message
 */
void mux_send(const void *buf, int len);
/**
 * @brief Send a message to a queue (priority 1, non-blocking).
 * @param q   queue
 * @param buf message
 * @param len length of the message
 * @return 0, or -1 if the queue is not open, the message is longer than
 *         #MQ_MSG_SIZE or mq_send() fails (e.g. queue full)
 */
int  q_send(mqd_t q, const void *buf, int len);
/**
 * @brief Send a message made of the header only (source T_DISPATCH, len 0).
 * @param q      queue
 * @param target bitmask of the receivers, T_*
 * @param op     operation (main)
 * @param sub    sub operation
 */
void send_head(mqd_t q, uint32_t target, uint16_t op, uint16_t sub);
/**
 * @brief Message through our own queue: the main loop handles it and the
 * listeners see it.
 * @param target bitmask of the receivers, T_*
 * @param op     operation (main and sub)
 */
void send_self(uint32_t target, uint16_t op);
/**
 * @brief Log the reason and ask the main loop to reboot (op 0x0fff on
 * /ipc_dispatch).
 * @param why reason, for the log
 */
void request_reboot(const char *why);
/**
 * @brief Reboot the camera (op 0x0fff): never returns.
 *
 * sync, then reboot; if still running after 10 s the normal reboot did not
 * work: reboot -f.
 */
void do_reboot(void);

/** @} */

/** @name util.c */
/** @{ */

/**
 * @brief Run a shell command with a timeout.
 *
 * Collects at most size-1 bytes of its stdout (out may be NULL) and kills it
 * (its whole process group) after timeout_s. It always reaps the child. The
 * stderr of the command is discarded unless cfg.debug is set.
 *
 * @param cmd       shell command (/bin/sh -c)
 * @param out       receives the output, 0 terminated; NULL to discard it
 * @param size      size of out
 * @param timeout_s seconds after which the command is killed
 * @return the bytes read, -1 on timeout or error
 */
int  run(const char *cmd, char *out, int size, int timeout_s);
/**
 * @brief Sleep, resumed after the signals.
 * @param ms milliseconds
 */
void msleep(int ms);
/**
 * @brief Monotonic tick.
 * @return time in 100 ms units, monotonic
 */
int  tick(void);
/**
 * @brief Offset of the local time from UTC (schedules, cruise period).
 * @return seconds east of UTC now (TZ)
 */
int  local_offset(void);
/**
 * @brief Set the time zone of the process.
 *
 * $TZ (exported by system.sh at boot); started without it (by hand from a
 * shell), system.timezone of system.json (config_tz()). osd.timezone of
 * system.json is for the OSD of avd only. The time zone in use is logged.
 *
 * @param config_file configuration file (system.json)
 */
void set_timezone(const char *config_file);
/**
 * @brief ioctl on /dev/cpld_periph without argument.
 * @param req request, CPLD_*
 * @return the result of ioctl(), -1 if the device is not open
 */
int  cpld_ioctl(unsigned long req);
/**
 * @brief ioctl on /dev/cpld_periph with an argument.
 * @param req request, CPLD_*
 * @param arg argument of the request
 * @return the result of ioctl(), -1 if the device is not open
 */
int  cpld_ioctl_arg(unsigned long req, void *arg);
/**
 * @brief Random string of letters and digits.
 *
 * From /dev/urandom, rand() if it can't be read.
 *
 * @param dst receives the string, 0 terminated (n + 1 bytes)
 * @param n   length, at most 64
 */
void rand_str(char *dst, int n);

/** @} */

/** @name conf.c (identity from mfg /dev/mtdblock6) */
/** @{ */

/** @brief hw version string (32 characters of mfg, all '0' if it can't be read). */
extern char hw_id[33];
/**
 * @brief PTZ geometry: travel of x and y in half steps, time of a step of x
 * and y in 0.1 ms.
 */
extern int hw_x_max, hw_y_max, hw_per_x, hw_per_y;
/** @brief Identity and PTZ geometry: reads the hw string of mfg, sets the geometry. */
void conf_init(void);
/**
 * @brief Default PTZ position, from the hw string.
 *
 * x: percent of hw_x_max in the digits 10-11 (else the middle); y: tenths of
 * hw_y_max in the digit 9 (else a third).
 *
 * @param x receives x, in steps
 * @param y receives y, in steps
 */
void default_pos(int *x, int *y);

/** @} */

/** @name settings.c (camera settings in system.json <-> state) */
/** @{ */

/** @brief Set by SIGHUP: settings_tick() reloads system.json. */
extern volatile sig_atomic_t settings_reload_flag;
/**
 * @brief Load the settings: system.json -> state.
 *
 * A missing file gives the defaults; on errors the valid keys are used. The
 * values are normalized (e.g. the default position) and taken as the saved
 * ones.
 *
 * @param path configuration file (system.json)
 */
void settings_init(const char *path);
/**
 * @brief Worker, every second: save the changes, reload on SIGHUP.
 *
 * With settings_reload_flag set, the file is reloaded and applied to the
 * state and to the hardware. Otherwise the settings that differ from the
 * file are written with config_save() after SAVE_QUIET (3) seconds without
 * changes (a failed save is retried in a minute); when keys of avd change,
 * avd gets a SIGHUP.
 */
void settings_tick(void);

/** @} */

/** @name worker.c */
/** @{ */

/**
 * @brief Worker thread.
 *
 * Every second checks the power schedules and calls settings_tick().
 *
 * @param arg unused
 * @return never returns
 */
void *worker_thread(void *arg);

/** @} */

/** @name ptz.c */
/** @{ */

/**
 * @brief Open the PTZ (/dev/ssp, loading ssp_ms41909.ko if needed).
 * @return 0 if a PTZ was found; -1 if disabled (cfg.ptz), UART PTZ (not
 *         supported) or /dev/ssp can't be opened
 */
int  ptz_init(void);
/**
 * @brief PTZ thread: executes the commands of the messages, the cruise, the
 * periodic re-reference.
 *
 * Calibration at start if cfg.ptz_calibrate is set.
 *
 * @param arg unused
 * @return never returns
 */
void *ptz_thread(void *arg);
/**
 * @brief PTZ messages (main thread).
 * @param h   header of the message
 * @param p   message (header and payload)
 * @param len length of the message
 * @return 1 if handled, 0 if not a PTZ message
 */
int  ptz_handle(const struct msg_head *h, const uint8_t *p, int len);
/** @brief Power off: stop the current action and go to the privacy position. */
void ptz_power_off(void);
/**
 * @brief Power on: marks the PTZ as running; the PTZ thread, seeing the
 * power on, goes back to the default position.
 */
void ptz_power_on(void);

/** @} */

#endif
