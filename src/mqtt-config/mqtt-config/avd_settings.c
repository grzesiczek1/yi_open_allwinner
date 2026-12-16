/**
 * @file avd_settings.c
 * @brief The settings of system.json for mqttv4.
 *
 * Reading uses the JSON parser of avd.  Writing goes through
 * script/avd_conf.sh, the only writer of the sections, so the lock
 * and the checks are those of the web interface.
 */
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <unistd.h>

#include "json.h"
#include "avd_settings.h"

#define SYSTEM_JSON_MAX (256 * 1024)  /**< maximum size of system.json */

/**
 * @brief Read a whole file (at most SYSTEM_JSON_MAX - 1 bytes).
 * @param path file
 * @return the contents, 0 terminated, to free; NULL on errors (message on
 *         stderr, except for a failed allocation)
 */
static char *read_file(const char *path)
{
    FILE *f = fopen(path, "r");
    char *buf;
    size_t n;

    if (f == NULL) {
        fprintf(stderr, "Can't open file \"%s\": %s\n", path, strerror(errno));
        return NULL;
    }
    buf = malloc(SYSTEM_JSON_MAX + 1);
    if (buf == NULL) {
        fclose(f);
        return NULL;
    }
    n = fread(buf, 1, SYSTEM_JSON_MAX, f);
    fclose(f);
    if (n == SYSTEM_JSON_MAX) {
        fprintf(stderr, "File \"%s\" too big\n", path);
        free(buf);
        return NULL;
    }
    buf[n] = '\0';
    return buf;
}

/** @brief Read the members of a section of system.json. */
int avd_settings_read(const char *section, void (*handler)(const char *key, const char *value))
{
    char err[128], num[64];
    char *text;
    struct json *root, *sec, *m;

    text = read_file(SYSTEM_JSON_FILE);
    if (text == NULL)
        return -1;
    root = json_parse(text, err, sizeof(err));
    free(text);
    if (root == NULL) {
        fprintf(stderr, "File \"%s\": %s\n", SYSTEM_JSON_FILE, err);
        return -1;
    }
    sec = json_get(root, section);
    if (sec != NULL && sec->type == JSON_OBJECT) {
        for (m = sec->child; m != NULL; m = m->next) {
            switch (m->type) {
            case JSON_STRING:
                handler(m->key, m->string);
                break;
            case JSON_NUMBER:
                if (m->number == (double) (long long) m->number)
                    snprintf(num, sizeof(num), "%lld", (long long) m->number);
                else
                    snprintf(num, sizeof(num), "%g", m->number);
                handler(m->key, num);
                break;
            case JSON_BOOL:
                handler(m->key, m->boolean ? "yes" : "no");
                break;
            default:
                break;
            }
        }
    }
    json_free(root);
    return 0;
}

/**
 * @brief s as a JSON string (with quotes) in out.
 * @param out  receives the string, 0 terminated
 * @param size size of out
 * @param s    string to quote
 * @return 0, -1 if it doesn't fit
 */
static int json_quote(char *out, size_t size, const char *s)
{
    size_t n = 0;

    if (size < 3)
        return -1;
    out[n++] = '"';
    for (; *s; s++) {
        unsigned char c = (unsigned char) *s;
        if (n + 7 >= size)
            return -1;
        if (c == '"' || c == '\\') {
            out[n++] = '\\';
            out[n++] = c;
        } else if (c < 0x20) {
            n += snprintf(out + n, size - n, "\\u%04x", c);
        } else {
            out[n++] = c;
        }
    }
    out[n++] = '"';
    out[n] = '\0';
    return 0;
}

/** @brief Save KEY=value in a configuration. */
int avd_settings_set(const char *conf, const char *key, const char *value)
{
    char k[300], v[1100], body[1500];
    int fd[2], status, len;
    pid_t pid;

    if (json_quote(k, sizeof(k), key) != 0 || json_quote(v, sizeof(v), value) != 0)
        return -1;
    len = snprintf(body, sizeof(body), "{%s: %s}\n", k, v);
    if (len < 0 || len >= (int) sizeof(body))
        return -1;
    if (pipe(fd) != 0)
        return -1;
    pid = fork();
    if (pid < 0) {
        close(fd[0]);
        close(fd[1]);
        return -1;
    }
    if (pid == 0) {
        dup2(fd[0], 0);
        close(fd[0]);
        close(fd[1]);
        execl("/bin/sh", "sh", AVD_CONF_SCRIPT, "set", conf, (char *) NULL);
        _exit(127);
    }
    close(fd[0]);
    if (write(fd[1], body, len) != len)
        fprintf(stderr, "avd_conf.sh set %s: write error\n", conf);
    close(fd[1]);
    while (waitpid(pid, &status, 0) < 0) {
        if (errno != EINTR)
            return -1;
    }
    return (WIFEXITED(status) && WEXITSTATUS(status) == 0) ? 0 : -1;
}
