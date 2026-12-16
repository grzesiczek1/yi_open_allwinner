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
 *                               etc/settings_keys.json), which applies it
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

#define YI_HACK           "/tmp/sd/yi-hack"                  /**< yi-hack on the SD */
#define AVD_CONF          YI_HACK "/script/avd_conf.sh"      /**< writer of system.json (setkey) */
#define CONF2MQTT         YI_HACK "/script/conf2mqtt.sh"     /**< publishes the settings of a page */
#define PTZ_PRESETS       YI_HACK "/script/ptz_presets.sh"   /**< PTZ presets */
#define PTZ_CGI           YI_HACK "/www/cgi-bin/ptz.sh"      /**< PTZ steps (CGI of the web interface) */

extern int debug;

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
        if (!chars_in(file, LOWER, 32) || !chars_in(p, LOWER DIGITS ".", 63))
            return 0;
        return run(NULL, AVD_CONF, "setkey", p, value, NULL) == 0;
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
