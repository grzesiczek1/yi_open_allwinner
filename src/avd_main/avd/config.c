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
 * @file config.c
 * @brief Shared configuration file (see config.h).
 */

#include <errno.h>
#include <math.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>
#include <sys/stat.h>

#include "config.h"
#include "json.h"

/** @brief Maximum size of a configuration file (bytes). */
#define MAX_FILE (64 * 1024)

/**
 * @brief Read a whole file into memory.
 * @param path    file to read
 * @param missing set to 1 if the file does not exist (ENOENT), else 0
 * @return the contents, 0 terminated (to free()), or NULL if missing, larger
 *         than #MAX_FILE or on errors (reported, except the missing file)
 */
static char *read_file(const char *path, int *missing)
{
    FILE *f = fopen(path, "r");
    char *buf;
    size_t n;

    *missing = 0;
    if (!f) {
        if (errno == ENOENT) *missing = 1;
        else fprintf(stderr, "config: %s: %s\n", path, strerror(errno));
        return NULL;
    }
    buf = malloc(MAX_FILE + 1);
    if (!buf) {
        fclose(f);
        return NULL;
    }
    n = fread(buf, 1, MAX_FILE + 1, f);
    fclose(f);
    if (n > MAX_FILE) {
        fprintf(stderr, "config: %s: larger than %d bytes\n", path, MAX_FILE);
        free(buf);
        return NULL;
    }
    buf[n] = 0;
    return buf;
}

/**
 * @brief Whether the program owns a member: a non-foreign item is the member
 *        sec or is in it, at any depth.
 * @param sec   dotted path of the member
 * @param items table of the items
 * @param n     number of items
 * @return 1 if owned, 0 otherwise
 */
static int owned(const char *sec, const struct cfg_item *items, int n)
{
    size_t l = strlen(sec);
    int i;

    for (i = 0; i < n; i++)
        if (!items[i].foreign && !strncmp(items[i].path, sec, l) &&
            (items[i].path[l] == '.' || items[i].path[l] == 0))
            return 1;
    return 0;
}

/**
 * @brief Whether the program has values in a section: a non-foreign item is
 *        a value directly in the section sec.
 * @param sec   dotted path of the section
 * @param items table of the items
 * @param n     number of items
 * @return 1 if it has, 0 otherwise
 */
static int has_values(const char *sec, const struct cfg_item *items, int n)
{
    size_t l = strlen(sec);
    int i;

    for (i = 0; i < n; i++)
        if (!items[i].foreign && !strncmp(items[i].path, sec, l) && items[i].path[l] == '.' &&
            !strchr(items[i].path + l + 1, '.'))
            return 1;
    return 0;
}

/**
 * @brief Report the members of the tree that are not in the table.
 *
 * The members of a section are checked if the program has values in it; in
 * the other sections only the members of the program are followed (the rest
 * is another program's). An unknown member is only a warning (ignored: an old
 * or misspelled key must not stop the program); a known section that is not
 * an object is an error. Recursive on the subsections.
 *
 * @param path   configuration file (for the messages)
 * @param obj    object of the tree to check
 * @param items  table of the items
 * @param n      number of items
 * @param prefix dotted path of obj ("" for the root)
 * @return number of errors (the unknown members are not errors)
 */
static int check_unknown(const char *path, const struct json *obj, const struct cfg_item *items, int n,
                         const char *prefix)
{
    const struct json *c;
    char full[128];
    int i, errors = 0, known, checked = *prefix && has_values(prefix, items, n);

    for (c = obj->child; c; c = c->next) {
        snprintf(full, sizeof(full), "%s%s%s", prefix, *prefix ? "." : "", c->key);
        if (!checked && !owned(full, items, n)) continue;      /* another program's */
        known = 0;
        for (i = 0; i < n; i++) {
            size_t l = strlen(full);
            if (!strcmp(items[i].path, full)) known = 1;                          /* a value */
            else if (!strncmp(items[i].path, full, l) && items[i].path[l] == '.') known = 2;  /* a section */
        }
        if (!known) {
            fprintf(stderr, "config: %s: line %d: unknown option \"%s\" ignored\n", path, c->line, full);
        } else if (known == 2) {
            if (c->type != JSON_OBJECT) {
                fprintf(stderr, "config: %s: line %d: \"%s\" must be an object\n", path, c->line, full);
                errors++;
            } else {
                errors += check_unknown(path, c, items, n, full);
            }
        }
    }
    return errors;
}

/**
 * @brief Set the variable of an item from a JSON value, checking type and range.
 *
 * Errors are reported with the line of the value. A CFG_STRING variable
 * receives a strdup() of the string (the previous one is not freed).
 *
 * @param path configuration file (for the messages)
 * @param it   the item
 * @param v    its value in the tree
 * @return 0, or -1 if the value is wrong
 */
static int set_item(const char *path, const struct cfg_item *it, const struct json *v)
{
    int k;

    switch (it->type) {
    case CFG_INT:
        if (v->type != JSON_NUMBER || v->number != floor(v->number)) {
            fprintf(stderr, "config: %s: line %d: \"%s\" must be an integer\n", path, v->line, it->path);
            return -1;
        }
        if (v->number < it->min || v->number > it->max) {
            fprintf(stderr, "config: %s: line %d: \"%s\" must be between %d and %d\n", path, v->line,
                    it->path, it->min, it->max);
            return -1;
        }
        *(int *) it->var = (int) v->number;
        return 0;
    case CFG_BOOL:
        if (v->type != JSON_BOOL) {
            fprintf(stderr, "config: %s: line %d: \"%s\" must be true or false\n", path, v->line, it->path);
            return -1;
        }
        *(int *) it->var = v->boolean;
        return 0;
    case CFG_ENUM:
        if (v->type == JSON_STRING) {
            for (k = 0; it->choices[k]; k++) {
                if (!strcmp(v->string, it->choices[k])) {
                    *(int *) it->var = k;
                    return 0;
                }
            }
        }
        fprintf(stderr, "config: %s: line %d: \"%s\" must be one of:", path, v->line, it->path);
        for (k = 0; it->choices[k]; k++) fprintf(stderr, " \"%s\"", it->choices[k]);
        fprintf(stderr, "\n");
        return -1;
    case CFG_STRING:
        if (v->type != JSON_STRING) {
            fprintf(stderr, "config: %s: line %d: \"%s\" must be a string\n", path, v->line, it->path);
            return -1;
        }
        *(char **) it->var = strdup(v->string);
        return 0;
    }
    return -1;
}

/** @brief Load a configuration file (see config.h). */
int config_load(const char *path, const struct cfg_item *items, int n)
{
    char err[160];
    struct json *root, *v;
    char *text;
    int i, missing, errors = 0;

    text = read_file(path, &missing);
    if (!text) return missing ? 0 : -1;
    root = json_parse(text, err, sizeof(err));
    free(text);
    if (!root) {
        fprintf(stderr, "config: %s: %s\n", path, err);
        return -1;
    }
    if (root->type != JSON_OBJECT) {
        fprintf(stderr, "config: %s: the file must contain a JSON object\n", path);
        json_free(root);
        return -1;
    }
    errors += check_unknown(path, root, items, n, "");
    for (i = 0; i < n; i++) {
        v = json_get(root, items[i].path);
        if (v && v->type != JSON_NULL && set_item(path, &items[i], v) < 0) errors++;
    }
    json_free(root);
    return errors ? -1 : 1;
}

/**
 * @brief Set the value of an item in the tree (the members of the path are
 *        created as needed, an ENUM is written as its string).
 * @param root root of the tree
 * @param it   the item
 * @return 0, or -1 on errors
 */
static int tree_set(struct json *root, const struct cfg_item *it)
{
    static const enum json_type jt[] = { JSON_NUMBER, JSON_BOOL, JSON_STRING, JSON_STRING };
    struct json *v = json_set(root, it->path, jt[it->type]);
    const char *str;

    if (!v) return -1;
    switch (it->type) {
    case CFG_INT: v->number = *(int *) it->var; return 0;
    case CFG_BOOL: v->boolean = *(int *) it->var != 0; return 0;
    case CFG_ENUM: str = it->choices[*(int *) it->var]; break;
    case CFG_STRING: str = *(char **) it->var; break;
    default: return -1;
    }
    free(v->string);
    v->string = strdup(str ? str : "");
    return v->string ? 0 : -1;
}

/** @brief Set the time zone of the process (see config.h). */
const char *config_tz(const char *path)
{
    char *tz = NULL;
    const struct cfg_item item = { "system.timezone", CFG_STRING, &tz, 0, 0, NULL, "time zone", 1 };

    if (!getenv("TZ") || !*getenv("TZ")) {
        if (config_load(path, &item, 1) > 0 && tz && *tz) setenv("TZ", tz, 1);
        free(tz);
    }
    tzset();
    return getenv("TZ") ? getenv("TZ") : "";
}

/** @brief Print the current values as JSON (see config.h). */
void config_print(const struct cfg_item *items, int n)
{
    struct json *root = json_new(JSON_OBJECT);
    int i;

    if (!root) return;
    for (i = 0; i < n; i++) tree_set(root, &items[i]);
    json_write(stdout, root);
    json_free(root);
}

/**
 * @brief Remove a lock: its pid file and directory (or a plain file with
 *        that name).
 * @param dir name of the lock
 */
static void lock_remove(const char *dir)
{
    char pidfile[160];

    snprintf(pidfile, sizeof(pidfile), "%s/pid", dir);
    unlink(pidfile);
    if (rmdir(dir) != 0 && errno == ENOTDIR) unlink(dir);
}

/**
 * @brief Whether the lock is stale: its owner is dead, or it is older than
 *        #CONFIG_LOCK_STALE seconds.
 * @param dir name of the lock
 * @return 1 if stale, 0 otherwise
 */
static int lock_stale(const char *dir)
{
    char pidfile[160];
    struct stat st;
    FILE *f;
    int pid = 0;

    snprintf(pidfile, sizeof(pidfile), "%s/pid", dir);
    f = fopen(pidfile, "r");
    if (f) {
        if (fscanf(f, "%d", &pid) != 1) pid = 0;
        fclose(f);
    }
    if (pid > 0 && kill(pid, 0) != 0 && errno == ESRCH) return 1;
    if (stat(dir, &st) == 0 && time(NULL) - st.st_mtime > CONFIG_LOCK_STALE) return 1;
    return 0;
}

/** @brief Lock a configuration file (see config.h). */
int config_lock(const char *path, char *dir, size_t size)
{
    const char *base = strrchr(path, '/');
    struct timespec ts = { 0, 20 * 1000 * 1000 };
    char pidfile[160];
    FILE *f;
    int i;

    snprintf(dir, size, "/tmp/.%s.lck", base ? base + 1 : path);
    for (i = 0; ; i++) {
        if (mkdir(dir, 0700) == 0) break;
        if (errno != EEXIST || i > CONFIG_LOCK_WAIT * 50 + 50) {
            fprintf(stderr, "config: lock %s: %s\n", dir, strerror(errno));
            return -1;
        }
        if (lock_stale(dir) || i >= CONFIG_LOCK_WAIT * 50) {
            if (!lock_stale(dir)) fprintf(stderr, "config: lock %s: still held, taken\n", dir);
            lock_remove(dir);
            continue;
        }
        nanosleep(&ts, NULL);
    }
    snprintf(pidfile, sizeof(pidfile), "%s/pid", dir);
    f = fopen(pidfile, "w");
    if (f) {
        fprintf(f, "%d\n", (int) getpid());
        fclose(f);
    }
    return 0;
}

/** @brief Release a lock taken with config_lock() (see config.h). */
void config_unlock(const char *dir)
{
    lock_remove(dir);
}

/** @brief Write the current values into a configuration file (see config.h). */
int config_save(const char *path, const struct cfg_item *items, int n)
{
    char err[160], tmp[256], lock[96];
    struct json *root = NULL;
    char *text;
    FILE *f;
    int i, missing, locked, ret = -1;

    snprintf(tmp, sizeof(tmp), "%s.tmp", path);
    locked = config_lock(path, lock, sizeof(lock)) == 0;

    text = read_file(path, &missing);
    if (text) {
        root = json_parse(text, err, sizeof(err));
        free(text);
        if (!root || root->type != JSON_OBJECT) {
            fprintf(stderr, "config: %s: %s: not saved\n", path, root ? "not a JSON object" : err);
            goto out;
        }
    } else if (missing) {
        root = json_new(JSON_OBJECT);
    }
    if (!root) goto out;
    for (i = 0; i < n; i++)
        if (tree_set(root, &items[i]) < 0) goto out;
    f = fopen(tmp, "w");
    if (!f) {
        fprintf(stderr, "config: %s: %s\n", tmp, strerror(errno));
        goto out;
    }
    json_write(f, root);
    if (fflush(f) != 0 || fsync(fileno(f)) != 0 || ferror(f)) {
        fprintf(stderr, "config: %s: write error: %s\n", tmp, strerror(errno));
        fclose(f);
        unlink(tmp);
        goto out;
    }
    fclose(f);
    if (rename(tmp, path) != 0) {
        fprintf(stderr, "config: %s: %s\n", path, strerror(errno));
        unlink(tmp);
        goto out;
    }
    ret = 0;
out:
    json_free(root);
    if (locked) config_unlock(lock);
    return ret;
}
