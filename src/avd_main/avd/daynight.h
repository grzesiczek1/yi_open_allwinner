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
 * @file daynight.h
 * @brief Day/night switching: IR-cut, IR LEDs, ISP tuning, encoder.
 */

#ifndef DAYNIGHT_H
#define DAYNIGHT_H

/** @brief Day/night mode (daynight_cfg::mode). */
enum { DN_AUTO = 0, DN_DAY, DN_NIGHT };

/** @brief Day/night configuration. */
struct daynight_cfg {
    int mode;           /**< DN_AUTO, DN_DAY, DN_NIGHT */
    int lv_night;       /**< auto: go to night when the ISP LV stays below this... */
    int lv_day;         /**< ...and back to day when it stays above this */
    int delay;          /**< seconds the LV must stay beyond the threshold */
    int ir_led;         /**< IR LEDs PWM at night, 0-100 (0 = never on) */
    int ir_dim_lv;      /**< auto: dim the IR LEDs while the LV stays at or above this, 0 = fixed power */
    int ircut_invert;   /**< swap the IR-cut directions */
    int isp_dev;        /**< ISP device (LV and day/night tuning) */
    void (*on_switch)(int night);   /**< called after a switch (e.g. encoder day/night flag) */
};

/**
 * @brief Start the day/night switching.
 *
 * Copies the configuration (delay at least 1, ir_led clipped to 0-100). With
 * DN_DAY or DN_NIGHT the mode is set once; with DN_AUTO the camera starts in
 * day mode and a thread follows the ISP LV.
 *
 * @param c   day/night configuration
 * @return 0, or -1 if the thread can't be created
 */
int  daynight_start(const struct daynight_cfg *c);
/** @brief Stop the automatic switching thread, if running (the mode stays as it is). */
void daynight_stop(void);
/**
 * @brief Current state.
 * @return 1 = night, 0 = day (or not set yet)
 */
int  daynight_is_night(void);

#endif
