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
 * @file daynight.c
 * @brief Day/night switching.
 *
 * Hardware (cpld_periph.ko, /dev/cpld_periph, commands _IOC(0, 0x70, n, 0):
 *   21, 22  IR-cut: 200 ms pulse on the coil (GPIO 236/235), one direction each;
 *           the direction of each command is swapped by the module parameter
 *           hw[51] (all '0' on the y291ga). 21 is taken as "filter in" (day).
 *   19      IR LEDs PWM, argument: pointer to int 0-100 (100 = on, verified)
 *   20      read back the PWM value
 *
 * Light level: the ISP LV (AW_MPI_ISP_GetEnvLV).
 * /sys/class/gpadc/vol reads 0 on the y291ga, and reading /sys/class/gpadc/status
 * crashes its kernel (oops): not used.
 *
 * At night the IR LEDs raise the LV, which could switch back to day and then
 * to night again (y291ga with a working IR-cut, 01/12: LV 0 in the dark, 744 with
 * the IR LEDs, day threshold 700). So, after each switch to night, for IR_SETTLE
 * seconds the LV with the IR light is measured (no decision meanwhile) and the day
 * threshold of that night becomes max(lv_day, that LV + IR_MARGIN): only a real
 * light added to the IR one switches back to day (864 with the room light on).
 * Safety net: after a night -> day -> night sequence within FLAP_TIME the day
 * threshold is raised above the LV seen at night.
 *
 * IR dimming (ir_dim_lv > 0: at night, after the IR light measurement, the IR LEDs
 * power goes down when the LV stays >= ir_dim_lv for DIM_DOWN_CNT seconds (12, 10
 * or 5 per step, smaller near 0) and up again when it stays below for DIM_UP_CNT
 * seconds (10, 5 or 1, up to ir_led). With the IR LEDs off and the LV still >=
 * ir_dim_lv the room light is enough: day. So a room light switched on at night
 * brings the camera back to day even below lv_day, and a little light at night
 * gives a weaker IR light (less glare on the near objects). The flap safety net
 * raises ir_dim_lv too.
 */

#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <stdio.h>
#include <string.h>
#include <sys/ioctl.h>
#include <time.h>
#include <unistd.h>

#include <mm_common.h>
#include <mpi_isp.h>

#include "daynight.h"

/** @brief Device of cpld_periph.ko. */
#define CPLD_DEV        "/dev/cpld_periph"
/** @brief ioctl request of the cpld_periph command n. */
#define CPLD_CMD(n)     _IOC(0, 0x70, (n), 0)
/** @brief IR-cut pulse, one direction ("filter in", day, unless inverted). */
#define CPLD_IRCUT_A    21
/** @brief IR-cut pulse, the other direction ("filter out", night, unless inverted). */
#define CPLD_IRCUT_B    22
/** @brief Set the IR LEDs PWM (pointer to int 0-100). */
#define CPLD_IRLED_SET  19
/** @brief Seconds: a night -> day -> night sequence within this time is a flap. */
#define FLAP_TIME       60
#define IR_SETTLE       8               /**< s after the switch to night: LV with the IR light */
/** @brief LV added to the one measured with the IR light to get the day threshold. */
#define IR_MARGIN       100
/** @brief Seconds with the LV >= ir_dim_lv before each IR dimming step. */
#define DIM_DOWN_CNT    2
/** @brief Seconds with the LV < ir_dim_lv before each IR raising step. */
#define DIM_UP_CNT      4

/** @brief Configuration in use (copy of the one given to daynight_start()). */
static struct daynight_cfg cfg;
/** @brief Automatic switching thread. */
static pthread_t th;
/** @brief The thread runs while set. */
static volatile int running;
/** @brief Current state: 1 night, 0 day, -1 not set yet. */
static volatile int is_night = -1;
/** @brief IR LEDs power set now (0-100). */
static int ir_pwm;

/** @brief Current state (see daynight.h). */
int daynight_is_night(void)
{
    return is_night == 1;
}

/**
 * @brief Send a command to cpld_periph (the device is opened for each command).
 * @param cmd command number (CPLD_*)
 * @param arg argument of the ioctl, or NULL
 * @return result of the ioctl, -1 if the device can't be opened
 */
static int cpld(int cmd, int *arg)
{
    int fd, ret;

    fd = open(CPLD_DEV, O_RDWR);
    if (fd < 0) {
        fprintf(stderr, "daynight: %s: %s\n", CPLD_DEV, strerror(errno));
        return -1;
    }
    ret = ioctl(fd, CPLD_CMD(cmd), arg);
    close(fd);
    return ret;
}

/**
 * @brief Switch to day or night (nothing if already in that state).
 *
 * Night: IR-cut filter out, then the IR LEDs on; day: IR LEDs off, then the
 * filter in. Then the ISP tuning (IR_NORMAL_CFG / NORMAL_CFG) and the
 * on_switch callback. The first time (avd start) the filter is moved to the
 * other side before, to put it in a known position.
 *
 * @param night 1 = night, 0 = day
 * @param lv    light level, only for the message (-1 = not measured)
 */
static void set_mode(int night, int lv)
{
    int pwm = night ? cfg.ir_led : 0;
    int day_cmd = cfg.ircut_invert ? CPLD_IRCUT_B : CPLD_IRCUT_A;
    int night_cmd = cfg.ircut_invert ? CPLD_IRCUT_A : CPLD_IRCUT_B;

    if (night == is_night) return;
    printf("daynight: %s (lv %d)\n", night ? "night" : "day", lv);
    if (is_night < 0) {                 /* first time: the filter to the other side first */
        cpld(night ? day_cmd : night_cmd, NULL);    /* the pulse lasts 200 ms (cpld_periph) */
        usleep(300000);
    }
    if (night) {
        cpld(night_cmd, NULL);          /* filter out first, then the IR light */
        cpld(CPLD_IRLED_SET, &pwm);
    } else {
        cpld(CPLD_IRLED_SET, &pwm);
        cpld(day_cmd, NULL);
    }
    ir_pwm = pwm;
    AW_MPI_ISP_SwitchIspCofig(cfg.isp_dev, night ? IR_NORMAL_CFG : NORMAL_CFG);
    is_night = night;
    if (cfg.on_switch) cfg.on_switch(night);
}

/**
 * @brief One IR dimming step (see the top of the file), called every second at night.
 * @param lv  light level
 * @param hi  seconds in a row with lv >= ir_dim_lv (updated)
 * @param lo  seconds in a row with lv < ir_dim_lv (updated)
 * @return 1 if the IR LEDs are already off and the light is enough for the day
 */
static int ir_dim(int lv, int *hi, int *lo)
{
    int pwm = ir_pwm;

    if (lv >= cfg.ir_dim_lv) {
        (*hi)++;
        *lo = 0;
    } else {
        (*lo)++;
        *hi = 0;
    }
    if (*hi >= DIM_DOWN_CNT) {
        *hi = 0;
        if (pwm == 0) return 1;
        pwm -= pwm > 40 ? 12 : pwm > 10 ? 10 : 5;
        if (pwm < 0) pwm = 0;
    } else if (*lo >= DIM_UP_CNT) {
        *lo = 0;
        pwm += pwm >= 30 ? 10 : pwm >= 5 ? 5 : 1;
        if (pwm > cfg.ir_led) pwm = cfg.ir_led;
    }
    if (pwm != ir_pwm) {
        cpld(CPLD_IRLED_SET, &pwm);
        ir_pwm = pwm;
    }
    return 0;
}

/**
 * @brief Automatic switching thread (DN_AUTO).
 *
 * Reads the ISP LV every second (after 3 s for the AE to settle) and switches
 * when it stays beyond the threshold for cfg.delay seconds; the IR light
 * measurement after a switch to night and the flap safety net are described
 * at the top of the file, as the IR dimming. Logs the LV every 30 s.
 *
 * @param arg unused
 * @return NULL
 */
static void *daynight_thread(void *arg)
{
    int cnt = 0, lv, lv_night_max = 0, tick = 0, lv_ir = 0, day_thr = cfg.lv_day, hi = 0, lo = 0;
    time_t last_day = 0, night_since = 0;

    (void) arg;
    sleep(3);                           /* let the AE settle */
    while (running) {
        lv = AW_MPI_ISP_GetEnvLV(cfg.isp_dev);
        if ((++tick % 30) == 0)
            printf("daynight: lv %d, %s (thresholds %d/%d), ir %d\n", lv, is_night ? "night" : "day",
                   cfg.lv_night, is_night ? day_thr : cfg.lv_day, ir_pwm);
        if (lv >= 0) {
            if (!is_night) {
                cnt = (lv < cfg.lv_night) ? cnt + 1 : 0;
                if (cnt >= cfg.delay) {
                    if (last_day && (time(NULL) - last_day < FLAP_TIME) && (lv_night_max + 100 > cfg.lv_day)) {
                        cfg.lv_day = lv_night_max + 100;
                        printf("daynight: the IR light switched back to day, day threshold raised to %d\n",
                               cfg.lv_day);
                    }
                    if (last_day && (time(NULL) - last_day < FLAP_TIME) && cfg.ir_dim_lv &&
                        (lv_night_max + 100 > cfg.ir_dim_lv)) {
                        cfg.ir_dim_lv = lv_night_max + 100;
                        printf("daynight: back to night soon after the day, IR dimming threshold raised to %d\n",
                               cfg.ir_dim_lv);
                    }
                    set_mode(1, lv);
                    cnt = 0;
                    lv_night_max = 0;
                    lv_ir = 0;
                    hi = lo = 0;
                    night_since = time(NULL);
                }
            } else {
                if (lv > lv_night_max) lv_night_max = lv;
                if (night_since) {              /* measuring the IR light */
                    if (lv > lv_ir) lv_ir = lv;
                    if (time(NULL) - night_since < IR_SETTLE) {
                        sleep(1);
                        continue;
                    }
                    night_since = 0;
                    day_thr = lv_ir + IR_MARGIN > cfg.lv_day ? lv_ir + IR_MARGIN : cfg.lv_day;
                    printf("daynight: lv %d with the IR light, day threshold %d\n", lv_ir, day_thr);
                }
                cnt = (lv > day_thr) ? cnt + 1 : 0;
                if (cfg.ir_dim_lv && cfg.ir_led && ir_dim(lv, &hi, &lo)) {
                    printf("daynight: IR LEDs off and lv %d >= %d\n", lv, cfg.ir_dim_lv);
                    cnt = cfg.delay;
                }
                if (cnt >= cfg.delay) {
                    set_mode(0, lv);
                    cnt = 0;
                    last_day = time(NULL);
                }
            }
        }
        sleep(1);
    }
    return NULL;
}

/** @brief Start the day/night switching (see daynight.h). */
int daynight_start(const struct daynight_cfg *c)
{
    cfg = *c;
    if (cfg.delay < 1) cfg.delay = 1;
    if (cfg.ir_led < 0) cfg.ir_led = 0;
    if (cfg.ir_led > 100) cfg.ir_led = 100;

    if (cfg.mode != DN_AUTO) {
        set_mode(cfg.mode == DN_NIGHT, -1);
        return 0;
    }
    set_mode(0, -1);
    running = 1;
    if (pthread_create(&th, NULL, daynight_thread, NULL) != 0) {
        running = 0;
        return -1;
    }
    return 0;
}

/** @brief Stop the automatic switching (see daynight.h). */
void daynight_stop(void)
{
    if (running) {
        running = 0;
        pthread_join(th, NULL);
    }
}
