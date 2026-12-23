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
 * @file log.c
 * @brief Replacement of log_printf() of the SDK liblog (glog based), used by the MPP library.
 *
 * Linking it here avoids liblog.so/libglog.so.
 * Levels: 0 info, 1 warning, 2 error, 3 fatal. Info messages only with -d.
 */

#include <stdarg.h>
#include <stdio.h>
#include <string.h>

/** @brief Minimum level printed, set to 0 by -d. */
int avd_log_level = 1;

/** @brief MPP messages printed as errors/warnings at every channel creation, harmless. */
static const char *const quiet[] = {
    "input frame buffers in list manager",              /* VideoBufMgrCreate */
    "nbufs %d",                                         /* VideoViSetViDevAttr */
    "unsupported v4l2 color space",                     /* map_v4l2_colorspace_to_VENC_COLOR_SPACE */
    "avsync_first video frame",                         /* VideoEncEmptyThisBuffer */
    NULL
};

/**
 * @brief Print a message of the MPP library on stderr ("<level letter> file:line func: message").
 *
 * Messages below avd_log_level are dropped; when avd_log_level > 0 the
 * harmless non-fatal ones listed in quiet[] are dropped too. A final newline
 * is added if missing.
 *
 * @param file   source file (only its base name is printed)
 * @param func   function
 * @param line   line
 * @param level  0 info, 1 warning, 2 error, 3 fatal
 * @param format printf format, followed by its arguments
 * @return 0
 */
int log_printf(const char *file, const char *func, int line, const int level, const char *format, ...)
{
    static const char *tag[] = { "I", "W", "E", "F" };
    const char *base = strrchr(file, '/');
    va_list ap;
    int i;

    if (level < avd_log_level) return 0;
    if (avd_log_level > 0 && level < 3)
        for (i = 0; quiet[i]; i++)
            if (strstr(format, quiet[i])) return 0;
    fprintf(stderr, "%s %s:%d %s: ", tag[(level >= 0 && level <= 3) ? level : 0],
            base ? base + 1 : file, line, func);
    va_start(ap, format);
    vfprintf(stderr, format, ap);
    va_end(ap);
    if (format[0] && format[strlen(format) - 1] != '\n') fputc('\n', stderr);
    return 0;
}

/** @brief Prefix of the libcedarc messages: printf("%s: %s <%s:%u>: " fmt "\n", level, tag, func, line, ...). */
#define CDC_PREFIX "%s: %s <%s:%u>: "

/**
 * @brief Wrapper of printf() (linked with -Wl,--wrap=printf).
 *
 * When avd_log_level > 0, the libcedarc messages (format starting with
 * #CDC_PREFIX) are dropped unless their level starts with "error"; everything
 * else is printed with vprintf().
 *
 * @param format printf format, followed by its arguments
 * @return the result of vprintf(), or 0 if the message is dropped
 */
int __wrap_printf(const char *format, ...)
{
    va_list ap;
    int r;

    va_start(ap, format);
    if (avd_log_level > 0 && !strncmp(format, CDC_PREFIX, sizeof(CDC_PREFIX) - 1)) {
        va_list cp;
        const char *lvl;

        va_copy(cp, ap);
        lvl = va_arg(cp, const char *);
        va_end(cp);
        if (lvl && strncmp(lvl, "error", 5)) {
            va_end(ap);
            return 0;
        }
    }
    r = vprintf(format, ap);
    va_end(ap);
    return r;
}
