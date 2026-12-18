/**
 * @file validate.c
 * @brief Commands received on \<prefix\>/cmnd/...
 *
 * @verbatim
 *   <page>, empty payload       publish the settings of the page (conf2mqtt.sh:
 *                               <prefix>/stat/<page>/<key>)
 *   <page>/<key> VALUE          change a setting, names of system.json
 *                               (cmnd/camera/detect.sound.threshold 70): checked
 *                               and saved by avd_conf.sh setkey (the keys of
 *                               etc/settings_keys.json), which applies it; then
 *                               its value (the new one, or the old one if
 *                               refused) is published, retained, on
 *                               <prefix>/stat/<page>/<key>, as conf2mqtt.sh
 *                               does (avd_conf.sh page; not users and passwords)
 *   ptz/<action> VALUE          PTZ: move (right, left, down, up, stop), goto_preset
 *                               (0-7), add_preset (name), set_home_position,
 *                               remove_preset (0-7)
   @endverbatim
 * The programs run without a shell (fork and exec): topic and payload are
 * arguments, never parts of a command line.
 */
#include <ctype.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <unistd.h>
#include "validate.h"
#include "mqtt-config.h"
#include "mqtt.h"
#include "json.h"

#define YI_HACK           "/tmp/sd/yi-hack"                  /**< yi-hack on the SD */
#define AVD_CONF          YI_HACK "/script/avd_conf.sh"      /**< writer of system.json (setkey) */
#define CONF2MQTT         YI_HACK "/script/conf2mqtt.sh"     /**< publishes the settings of a page */
#define PTZ_PRESETS       YI_HACK "/script/ptz_presets.sh"   /**< PTZ presets */
#define PTZ_CGI           YI_HACK "/www/cgi-bin/ptz.sh"      /**< PTZ steps (CGI of the web interface) */
#define PAGE_MAX          (64 * 1024)                        /**< largest output of avd_conf.sh page */

extern int debug;
extern mqtt_conf_t mqtt_conf;

/**
 * @brief Runs sh SCRIPT ARGS... and waits for it.
 * @param env one more environment variable ("NAME=value"), or NULL
 * @param script the script
 * @param a1 first argument, or NULL (the arguments end at the first NULL)
 * @param a2 second argument, or NULL
 * @param a3 third argument, or NULL
 * @param a4 fourth argument, or NULL
 * @return exit code of the script, -1 on errors
 */
static int run(const char *env, const char *script, const char *a1, const char *a2,
               const char *a3, const char *a4)
{
    pid_t pid;
    int status;

    if (debug) printf("Running %s %s %s %s %s\n", script, a1 ? a1 : "", a2 ? a2 : "",
                      a3 ? a3 : "", a4 ? a4 : "");
    pid = fork();
    if (pid < 0)
        return -1;
    if (pid == 0) {
        if (env != NULL)
            putenv((char *) env);
        execl("/bin/sh", "sh", script, a1, a2, a3, a4, (char *) NULL);
        _exit(127);
    }
    if (waitpid(pid, &status, 0) < 0)
        return -1;
    return WIFEXITED(status) ? WEXITSTATUS(status) : -1;
}

/**
 * @brief The settings of a page: the output of "avd_conf.sh page PAGE", a JSON
 *        object {"key": value} with the keys of the page in settings_keys.json
 *        (defaults for the missing ones, video.rotate computed).
 * @param page the page
 * @return the tree (json_free()), NULL on errors
 */
static struct json *page_json(const char *page)
{
    int fd[2], status = -1;
    pid_t pid;
    char *buf, err[128];
    size_t n = 0;
    ssize_t r;
    struct json *j = NULL;

    buf = malloc(PAGE_MAX);
    if (buf == NULL)
        return NULL;
    if (pipe(fd) != 0) {
        free(buf);
        return NULL;
    }
    pid = fork();
    if (pid < 0) {
        close(fd[0]);
        close(fd[1]);
        free(buf);
        return NULL;
    }
    if (pid == 0) {
        dup2(fd[1], 1);
        close(fd[0]);
        close(fd[1]);
        execl("/bin/sh", "sh", AVD_CONF, "page", page, (char *) NULL);
        _exit(127);
    }
    close(fd[1]);
    while (n < PAGE_MAX - 1) {
        r = read(fd[0], buf + n, PAGE_MAX - 1 - n);
        if (r > 0)
            n += r;
        else if (r == 0 || errno != EINTR)
            break;
    }
    close(fd[0]);   /* before waitpid: a script still writing gets EPIPE and ends */
    while (waitpid(pid, &status, 0) < 0 && errno == EINTR)
        ;
    buf[n] = '\0';
    if (n < PAGE_MAX - 1 && WIFEXITED(status) && WEXITSTATUS(status) == 0)
        j = json_parse(buf, err, sizeof(err));
    if (j == NULL)
        printf("avd_conf.sh page %s: no valid output\n", page);
    free(buf);
    return j;
}

/**
 * @brief A value as text, as conf2mqtt.sh publishes it (jq tostring): true or
 *        false, numbers in the shortest form, strings as they are with the new
 *        lines as \\n, null.
 * @param j the value
 * @param out receives the text
 * @param size size of out
 * @return 0, -1 for arrays and objects or if it doesn't fit
 */
static int value_text(const struct json *j, char *out, size_t size)
{
    size_t n = 0;
    const char *s;
    int prec;

    switch (j->type) {
    case JSON_NULL:
        snprintf(out, size, "null");
        return 0;
    case JSON_BOOL:
        snprintf(out, size, "%s", j->boolean ? "true" : "false");
        return 0;
    case JSON_NUMBER:
        if (j->number == (double) (long long) j->number) {
            snprintf(out, size, "%lld", (long long) j->number);
            return 0;
        }
        for (prec = 1; prec <= 17; prec++) {
            snprintf(out, size, "%.*g", prec, j->number);
            if (strtod(out, NULL) == j->number)
                break;
        }
        return 0;
    case JSON_STRING:
        for (s = j->string; *s; s++) {
            if (n + 3 > size)
                return -1;
            if (*s == '\n') {
                out[n++] = '\\';
                out[n++] = 'n';
            } else {
                out[n++] = *s;
            }
        }
        out[n] = '\0';
        return 0;
    default:
        return -1;
    }
}

/**
 * @brief Publishes the value of a key on \<prefix\>/stat/\<page\>/\<key\>,
 *        retained, as conf2mqtt.sh does (value from avd_conf.sh page). Users
 *        and passwords are not published; nothing if the key is not in the page.
 * @param page the page of the command topic
 * @param key key of system.json
 */
static void publish_key(const char *page, const char *key)
{
    struct json *conf, *m;
    char topic[MAX_LINE_LENGTH], value[1024];
    int plen;

    /* the prefix of the topics: "<prefix>/" of the subscription "<prefix>/cmnd/#" */
    if (mqtt_conf.mqtt_prefix_cmnd == NULL || (plen = strlen(mqtt_conf.mqtt_prefix_cmnd) - 6) < 0 ||
        strstr(key, "password") != NULL || strstr(key, "user") != NULL)
        return;
    conf = page_json(page);
    if (conf == NULL)
        return;
    /* the keys of the page have dots: compared whole, not as paths (json_get) */
    for (m = conf->type == JSON_OBJECT ? conf->child : NULL; m != NULL; m = m->next) {
        if (strcmp(m->key, key) != 0)
            continue;
        if (value_text(m, value, sizeof(value)) == 0 &&
            snprintf(topic, sizeof(topic), "%.*sstat/%s/%s", plen, mqtt_conf.mqtt_prefix_cmnd, page, key) < (int) sizeof(topic))
            mqtt_publish(topic, value, 1);
        break;
    }
    if (m == NULL)
        printf("Key %s not in the page %s, state not published\n", key, page);
    json_free(conf);
}

/**
 * @brief Checks that a string is made only of the characters of a set.
 * @param s the string
 * @param set allowed characters
 * @param max longest length
 * @return 1 if s is not empty, at most max long and only of set; 0 otherwise
 */
static int chars_in(const char *s, const char *set, size_t max)
{
    size_t n = strlen(s);

    if (n == 0 || n > max)
        return 0;
    for (; *s; s++) {
        if (strchr(set, *s) == NULL)
            return 0;
    }
    return 1;
}

#define LOWER  "abcdefghijklmnopqrstuvwxyz_"  /**< characters of pages and keys */
#define DIGITS "0123456789"                    /**< digits */

int mqtt_dump(const char *page)
{
    if (!chars_in(page, LOWER, 32)) {
        printf("Wrong page \"%s\"\n", page);
        return 0;
    }
    return run(NULL, CONF2MQTT, page, NULL, NULL, NULL) == 0;
}

/**
 * @brief Checks a PTZ preset number.
 * @param v the value
 * @return 1 for "0" to "7", 0 otherwise
 */
static int preset_num(const char *v)
{
    return v[0] >= '0' && v[0] <= '7' && v[1] == '\0';
}

int mqtt_command(const char *file, const char *param, const char *value)
{
    static char qs[64];
    char p[64];
    size_t i;

    if (strlen(param) >= sizeof(p))
        return 0;
    for (i = 0; param[i]; i++)
        p[i] = tolower((unsigned char) param[i]);
    p[i] = '\0';

    /* settings: a key of system.json has a dot */
    if (strchr(p, '.') != NULL) {
        int done;

        if (!chars_in(file, LOWER, 32) || !chars_in(p, LOWER DIGITS ".", 63))
            return 0;
        done = run(NULL, AVD_CONF, "setkey", p, value, NULL) == 0;
        /* the state, also when refused: the integration sees the real value
           without asking for the whole page (cmnd/<page>, one process per key) */
        publish_key(file, p);
        return done;
    }

    if (strcmp(file, "ptz") != 0)
        return 0;
    if (strcmp(p, "move") == 0) {
        if (strcmp(value, "right") && strcmp(value, "left") && strcmp(value, "down") &&
            strcmp(value, "up") && strcmp(value, "stop"))
            return 0;
        snprintf(qs, sizeof(qs), "QUERY_STRING=action=step&dir=%s", value);
        return run(qs, PTZ_CGI, NULL, NULL, NULL, NULL) == 0;
    } else if (strcmp(p, "goto_preset") == 0) {
        if (!preset_num(value))
            return 0;
        return run(NULL, PTZ_PRESETS, "-a", "go_preset", "-n", value) == 0;
    } else if (strcmp(p, "remove_preset") == 0) {
        if (!preset_num(value))
            return 0;
        return run(NULL, PTZ_PRESETS, "-a", "del_preset", "-n", value) == 0;
    } else if (strcmp(p, "add_preset") == 0) {
        if (!chars_in(value, LOWER DIGITS "ABCDEFGHIJKLMNOPQRSTUVWXYZ-", 32))
            return 0;
        return run(NULL, PTZ_PRESETS, "-a", "add_preset", "-m", value) == 0;
    } else if (strcmp(p, "set_home_position") == 0) {
        return run(NULL, PTZ_PRESETS, "-a", "set_home_position", NULL, NULL) == 0;
    }
    return 0;
}
