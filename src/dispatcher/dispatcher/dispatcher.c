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
 * @file dispatcher.c
 * @brief dispatcher - message router of the Yi cameras.
 *
 *  - receives on /ipc_dispatch the messages of other programs,
 *    handles the ones for itself and copies every message to
 *    /ipc_dispatch_1..N;
 *  - settings in system.json (settings.c);
 *  - drives the PTZ, the LEDs, the power schedules.
 *
 * Usage: dispatcher [-c config.json] [-d] [-p] [-h]
 */

#include <errno.h>
#include <fcntl.h>
#include <getopt.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <sys/prctl.h>
#include <sys/select.h>
#include <sys/stat.h>

#include "dispatcher.h"
#include "config.h"

#define DEFAULT_CONFIG  "/tmp/sd/yi-hack/etc/system.json" /**< default configuration file (-c) */
#define LOCALKO "/home/app/localko" /**< kernel modules folder */

/** @brief The state of dispatcher. */
volatile struct state st;
/** @brief File descriptor of /dev/cpld_periph, -1 if not open. */
int cpld_fd = -1;

/** @brief The options, with their defaults. */
struct dcfg cfg = {
    .mux_queues = 9, .ptz = 1, .ptz_calibrate = 1,
};

/** @brief Options of the section "dispatcher" of the configuration file. */
static const struct cfg_item cfg_items[] = {
    { "dispatcher.mux_queues", CFG_INT, &cfg.mux_queues, 0, 16, NULL, "copies of every message on /ipc_dispatch_1..N" },
    { "dispatcher.ptz", CFG_BOOL, &cfg.ptz, 0, 0, NULL, "drive the pan/tilt motors (/dev/ssp)" },
    { "dispatcher.ptz_calibrate", CFG_BOOL, &cfg.ptz_calibrate, 0, 0, NULL, "calibration against the end stops at start" },
    { "dispatcher.debug", CFG_BOOL, &cfg.debug, 0, 0, NULL, "debug messages" },
};
#define CFG_N ((int) (sizeof(cfg_items) / sizeof(cfg_items[0])))  /**< number of options */

/**
 * @brief SIGHUP: reload the settings of system.json (done by the worker).
 * @param sig signal number (unused)
 */
static void on_hup(int sig)
{
    settings_reload_flag = 1;
}

/**
 * @brief Open /dev/cpld_periph (status and white LEDs).
 *
 * If the device is missing, cpld_periph.ko of LOCALKO is loaded first with
 * the hw string. On failure cpld_fd stays -1 (logged).
 */
static void cpld_open(void)
{
    const char *localko = LOCALKO "/cpld_periph.ko";
    char cmd[96];

    if (access(CPLD_DEV, F_OK) != 0 && access(localko, R_OK) == 0) {
        snprintf(cmd, sizeof(cmd), "insmod %s hw=%.32s", localko, hw_id);
        run(cmd, NULL, 0, 10);
        sleep(1);
    }
    cpld_fd = open(CPLD_DEV, O_RDWR);
    if (cpld_fd < 0) dlog("%s: %s", CPLD_DEV, strerror(errno));
}

/**
 * @brief Argument of a message: 32 bit integer of the payload.
 * @param m   message (header and payload)
 * @param len length of the message
 * @param i   index of the argument
 * @return the argument, 0 if the message is too short
 */
static int32_t arg(const uint8_t *m, int len, int i)
{
    return len >= 16 + 4 * (i + 1) ? ((const int32_t *) (m + 16))[i] : 0;
}

/**
 * @brief Messages for dispatcher.
 *
 * Updates the state, drives the LEDs and the PTZ (ptz_handle()), reboots.
 * The other messages are only copied to the listeners.
 *
 * @param m   message (header and payload)
 * @param len length of the message
 */
static void handle(const uint8_t *m, int len)
{
    const struct msg_head *h = (const struct msg_head *) m;
    int32_t a0 = arg(m, len, 0);
    int i;

    switch (h->main) {
    case 0x74:                          /* power on (IPC_SWITCH_ON) */
        ptz_power_on();
        st.power_off = 0;
        if (st.led_by_power == 1) {
            cpld_ioctl(CPLD_LED_ON);
            st.led_off = 0;
            st.led_by_power = 0;
        }
        if (st.wled_mode == 1) cpld_ioctl(CPLD_WLED_ON);
        break;
    case 0x75:                          /* power off */
        cpld_ioctl(CPLD_LED_OFF);
        cpld_ioctl(CPLD_WLED_OFF);
        st.power_off = 1;
        if (st.led_off == 0) st.led_by_power = 1;
        st.led_off = 1;
        ptz_power_off();
        break;
    case 0x76:                          /* status LED on */
        if (st.power_off) break;
        cpld_ioctl(CPLD_LED_ON);
        st.led_off = 0;
        st.led_by_power = 0;
        break;
    case 0x77:                          /* status LED off */
        if (st.power_off) break;
        cpld_ioctl(CPLD_LED_OFF);
        st.led_by_power = 0;
        st.led_off = 1;
        break;
    case 0x78: st.rec_always = 0; break;        /* record on motion */
    case 0x79: st.rec_always = 1; break;        /* record always */
    case 0x7a: st.mirror = 1; break;
    case 0x7b: st.mirror = 0; break;
    case 0x9c:                          /* white LED mode */
        st.wled_mode = a0;
        cpld_ioctl(a0 == 1 ? CPLD_WLED_ON : CPLD_WLED_OFF);
        break;
    case 0xa2: cpld_ioctl(a0 == 1 ? CPLD_WLED_ON : CPLD_WLED_OFF); break;
    case 0xec:                          /* power schedules: 2 x {enable, weekdays, time} */
        st.sched_on.enable = arg(m, len, 0);
        st.sched_on.days = arg(m, len, 1);
        st.sched_on.time = arg(m, len, 2);
        st.sched_off.enable = arg(m, len, 3);
        st.sched_off.days = arg(m, len, 4);
        st.sched_off.time = arg(m, len, 5);
        break;
    case 0x0fff:                        /* reboot */
        do_reboot();
        break;
    case 0x1023:                        /* motion detection zone */
        for (i = 0; i < 4; i++) st.motion_area[i] = arg(m, len, i);
        break;
    case 0x1024: st.daynight = a0; break;       /* IR: 1 on, 2 off (avd) */
    case 0x1027: st.motion_sens = (uint8_t) a0; break;
    case 0x1029: st.babycry = a0; break;
    case 0x102a: st.mic_vol = a0; break;        /* 100 on, 101 off */
    case 0x103a:                        /* abnormal sound detection */
        st.abn_sound = a0;
        if (!st.abn_sens) st.abn_sens = 80;
        break;
    case 0x103b: st.abn_sens = (uint8_t) a0; break;
    case 0x103d: st.face = a0; break;
    case 0x103c: st.person = a0; break;
    case 0x103f: st.animal = a0; break;
    case 0x1040: st.vehicle = a0; break;

    case 0x7c: case 0x7d: case 0xe6: case 0xed: case 0xf7:      /* motion/face/person events */
    case 0x7006: case 0x7007: case 0x7008:                      /* body, vehicle, animal (avd, NPU) */
    case 0x7106: case 0x7107: case 0x7108:                      /* their end (avd, ours) */
    case 0x6002: case 0x6003: case 0x6004: case 0x6005:         /* baby crying, abnormal sound: start, stop (avd) */
    case 0x87:                                                  /* video backup state */
    case 0x9a: case 0x9b: case 0x1036:                          /* time-lapse */
    case 0xa1:                                                  /* alarm */
    case 0xea: case 0xeb: case 0xee: case 0xef:                 /* baby cry/abnormal sound flags */
    case 0xf5: case 0xf6:
    case 0x1028: case 0x1032: case 0x1033:                      /* LDC */
    case 0x1038: case 0x1039:                                   /* audio simplex/duplex */
    case 0x3000: case 0x3001: case 0x3002: case 0x3003:         /* viewpoint, voice control */
    case 0x4017: case 0x4018: case 0x4019: case 0x4020:
    case 0x5000: case 0x5001: case 0x5002:
    case 0x5003: case 0x5004: case 0x5005: case 0x5006:         /* router/extra disk */
        break;
    default:
        if (!ptz_handle(h, m, len)) {
            if (h->target & T_DISPATCH) ddebug("msg 0x%x from 0x%x: not handled", h->main, h->source);
            return;
        }
    }
}

/** @brief Print the usage on stdout. */
static void usage(void)
{
    printf("dispatcher - Yi camera message router\n"
           "usage: dispatcher [-c config.json] [-d] [-p] [-h]\n"
           "  -c  configuration file (default %s)\n"
           "  -d  debug messages\n"
           "  -p  print the configuration with the current values and exit\n", DEFAULT_CONFIG);
}

/**
 * @brief Start the worker and PTZ threads, then receive the messages of
 * /ipc_dispatch: every message is copied to the listeners and handled.
 * @param argc number of arguments
 * @param argv arguments (see usage())
 * @return 0 for -h and -p, 1 on errors (invalid option, queues); the main
 *         loop does not return
 */
int main(int argc, char **argv)
{
    const char *config_file = DEFAULT_CONFIG;
    uint8_t buf[MQ_MSG_SIZE];
    pthread_t th;
    int c, print = 0, debug = 0, n;

    while ((c = getopt(argc, argv, "c:dph")) != -1) {
        switch (c) {
            case 'c':
                config_file = optarg;
                break;
            case 'd':
                debug = 1;
                break;
            case 'p':
                print = 1;
                break;
            default:
                usage();
                return c == 'h' ? 0 : 1;
        }
    }

    /* options (section "dispatcher"): an invalid file is reported, the valid keys are used */
    if (config_load(config_file, cfg_items, CFG_N) < 0)
        dlog("%s: errors in the dispatcher section", config_file);
    if (debug) cfg.debug = 1;
    if (print) {
        config_print(cfg_items, CFG_N);
        return 0;
    }

    signal(SIGPIPE, SIG_IGN);
    signal(SIGHUP, on_hup);
    setvbuf(stderr, NULL, _IOLBF, 0);

    if (ipc_open() < 0) return 1;
    conf_init();
    set_timezone(config_file);
    settings_init(config_file);
    cpld_open();

    /* normal operation: the driver lit the orange (boot) LED at load;
       turn it off and set the blue one on (kept dark while the status
       LED is off by the settings) */
    if (st.led_off) cpld_ioctl(CPLD_LED_OFF);
    cpld_ioctl(CPLD_LED_STEADY);
    cpld_ioctl(CPLD_LED_BLUE);
    if (!st.led_off) cpld_ioctl(CPLD_LED_ON);
    pthread_create(&th, NULL, worker_thread, NULL);
    pthread_detach(th);
    if (ptz_init() == 0) {
        pthread_create(&th, NULL, ptz_thread, NULL);
        pthread_detach(th);
    }
    dlog("started: %d listener queues", cfg.mux_queues);

    for (;;) {
        fd_set rf;

        FD_ZERO(&rf);
        FD_SET((int) q_dispatch, &rf);
        if (select((int) q_dispatch + 1, &rf, NULL, NULL, NULL) <= 0) continue;
        n = mq_receive(q_dispatch, (char *) buf, sizeof(buf), NULL);
        if (n < 0) {
            if (errno != EAGAIN) {
                dlog("mq_receive: %s", strerror(errno));
                msleep(1000);
            }
            continue;
        }
        mux_send(buf, n);
        if (n < (int) sizeof(struct msg_head)) continue;
        if (cfg.debug) {
            const struct msg_head *h = (const struct msg_head *) buf;
            ddebug("msg 0x%04x target 0x%x source 0x%x len %d", h->main, h->target, h->source, n);
        }
        handle(buf, n);
    }
    return 0;
}
