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
 * @file config.h
 * @brief Configuration file (JSON).
 *
 * Every program owns the sections in which it has values: in those sections
 * unknown keys are reported as warnings and ignored (an old or misspelled key
 * must not stop the video), the other sections (of the other programs) are not
 * checked. A section can be shared: "detect" has the values of dispatcher
 * ("detect.zone"), so dispatcher checks its members, and the subsections of avd
 * ("detect.motion"), which avd checks. An item marked "foreign" lives in a
 * section of another program (dispatcher writes "video.mirror" of avd): it is
 * read and written but does not make its section owned.
 */

#ifndef CONFIG_H
#define CONFIG_H

/** @brief Type of a configuration item. */
enum cfg_type { CFG_INT, CFG_BOOL, CFG_ENUM, CFG_STRING };

/** @brief A configuration item: a key of the JSON file and the variable that holds it. */
struct cfg_item {
    const char *path;           /**< dotted path in the JSON file: "video.fps" */
    enum cfg_type type;         /**< type of the value */
    void *var;                  /**< int * (INT, BOOL, ENUM: index in choices), char ** (STRING) */
    int min, max;               /**< CFG_INT: allowed range */
    const char *const *choices; /**< CFG_ENUM: NULL terminated list of the allowed strings */
    const char *help;           /**< description */
    int foreign;                /**< key of a section owned by another program */
};

/**
 * @brief Load a configuration file.
 *
 * Sets the variables of the items found in the file (the others keep their
 * value). All the errors are reported: syntax, wrong types or values; unknown
 * keys in owned sections are only warnings.
 *
 * @param path  configuration file
 * @param items table of the items
 * @param n     number of items
 * @return 0 if the file is missing (defaults), 1 if loaded, -1 on errors
 */
int  config_load(const char *path, const struct cfg_item *items, int n);
/**
 * @brief Write the current values of the items into a configuration file.
 *
 * Everything else of the file is kept (other keys, other programs' sections,
 * order). The write is atomic (temporary file + rename) and serialized among
 * the programs with config_lock(). A file that does not parse is not
 * overwritten.
 *
 * @param path  configuration file
 * @param items table of the items
 * @param n     number of items
 * @return 0, or -1 on errors
 */
int  config_save(const char *path, const struct cfg_item *items, int n);
/** @brief Seconds after which the lock of a living owner is taken over. */
#define CONFIG_LOCK_STALE 10
/** @brief Seconds of waiting after which the lock is taken anyway. */
#define CONFIG_LOCK_WAIT  15
/**
 * @brief Lock of a configuration file.
 *
 * Shared by avd, dispatcher, talkd and the web scripts (lockrun): the
 * directory /tmp/.\<file name\>.lck, created with mkdir (atomic), with the
 * owner's pid inside. flock() can't be used: the camera kernel has no
 * CONFIG_FILE_LOCKING (ENOSYS). A lock whose owner is dead, or older than
 * #CONFIG_LOCK_STALE seconds, is taken over; after #CONFIG_LOCK_WAIT seconds
 * of waiting the lock is taken anyway.
 *
 * @param path configuration file
 * @param dir  receives the name of the lock (for config_unlock())
 * @param size size of dir
 * @return 0, or -1 if the directory can't be created at all
 */
int  config_lock(const char *path, char *dir, size_t size);
/**
 * @brief Release a lock taken with config_lock().
 * @param dir name of the lock returned by config_lock()
 */
void config_unlock(const char *dir);
/**
 * @brief Set the time zone of the process.
 *
 * $TZ (exported by system.sh at boot), else system.timezone of the
 * file (the setting when started by hand); then tzset().
 *
 * @param path configuration file
 * @return the time zone in use ("" = UTC)
 */
const char *config_tz(const char *path);
/**
 * @brief Print the current values as a JSON file (an example with the defaults).
 * @param items table of the items
 * @param n     number of items
 */
void config_print(const struct cfg_item *items, int n);

#endif
