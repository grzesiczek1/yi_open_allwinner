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
 * @file conf.c
 * @brief Hardware of the camera and defaults of the state.
 *
 * The settings are in system.json (settings.c).
 */

#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "dispatcher.h"

#define MFG_DEV         "/dev/mtdblock6"        /**< mfg partition (identity) */
#define MFG_SIZE        292                     /**< bytes read from mfg */

/** @brief hw version string. */
char hw_id[33];
/** @brief PTZ geometry, with the defaults. */
int hw_x_max = 4100, hw_y_max = 1250, hw_per_x = 20, hw_per_y = 20;

/**
 * @brief Read the beginning of a device.
 * @param dev  device
 * @param buf  receives the data
 * @param size bytes to read
 * @return 0 if size bytes were read, -1 otherwise
 */
static int read_dev(const char *dev, void *buf, int size)
{
    int fd = open(dev, O_RDONLY), n;

    if (fd < 0) {
        dlog("%s: %s", dev, strerror(errno));
        return -1;
    }
    n = read(fd, buf, size);
    close(fd);
    return n == size ? 0 : -1;
}

/**
 * @brief Decimal number of the hw string.
 * @param s first digit
 * @param n number of digits
 * @return the value, 0 if a character is not a digit
 */
static int hw_digits(const char *s, int n)
{
    int v = 0, i;

    for (i = 0; i < n; i++) {
        if (s[i] < '0' || s[i] > '9') return 0;
        v = v * 10 + s[i] - '0';
    }
    return v;
}

/**
 * @brief PTZ geometry from the hw string, if it exists.
 *
 * Travel of x and y from the digits 23-26 and 27-30 (else 4100 and 1250),
 * doubled with a hw[12] of '2' (x) or '3' (y), whose step time is halved;
 * fixed values for the UART PTZ (hw[22] '2').
 */
static void geometry(void)
{
    const char *hw = hw_id;
    int rx = 1, ry = 1, xs, ys;

    if (hw[22] == '2') {        /* UART PTZ (not supported here) */
        hw_x_max = 2730;
        hw_y_max = 853;
        hw_per_x = 31;
        hw_per_y = 41;
        return;
    }
    if (hw[12] == '2') rx = 2;
    else if (hw[12] == '3') ry = 2;
    xs = hw_digits(hw + 23, 4);
    ys = hw_digits(hw + 27, 4);
    hw_x_max = (xs ? xs : 4100) * rx;
    hw_y_max = (ys ? ys : 1250) * ry;
    hw_per_x = 20 / rx;
    hw_per_y = 20 / ry;
}

/** @brief Default PTZ position, from the hw string. */
void default_pos(int *x, int *y)
{
    const char *hw = hw_id;
    int dx = hw_digits(hw + 10, 2), dy = hw_digits(hw + 9, 1);

    *x = dx ? hw_x_max * dx / 100 : hw_x_max / 2;
    *y = dy ? hw_y_max * dy / 10 : hw_y_max / 3;
}

/**
 * @brief hw string from mfg, read only.
 *
 * The 32 characters at 0xa8, valid if the word at 0xa4 is 0xaa; else all '0'.
 */
static void mfg(void)
{
    uint8_t m[MFG_SIZE];

    memset(hw_id, '0', 32);
    hw_id[32] = 0;
    if (read_dev(MFG_DEV, m, sizeof(m)) == 0) {
        if (*(int32_t *) (m + 0xa4) == 0xaa) memcpy(hw_id, m + 0xa8, 32);
    }
}

/** @brief Identity and PTZ geometry. */
void conf_init(void)
{
    mfg();
    geometry();
}
