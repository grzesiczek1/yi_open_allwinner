/*
 * avd_settings.h - the settings of system.json
 */
#ifndef AVD_SETTINGS_H
#define AVD_SETTINGS_H

#define SYSTEM_JSON_FILE   "/tmp/sd/yi-hack/etc/system.json"
#define AVD_CONF_SCRIPT "/tmp/sd/yi-hack/script/avd_conf.sh"

/*
 * Calls handler(key, value) for every member of the section (strings as they
 * are, numbers as text, true/false as yes/no; objects, as mqtt.advertise, are
 * skipped). 0 on success, -1 if system.json
 * can't be read or parsed (message on stderr); a missing section is empty.
 */
int avd_settings_read(const char *section, void (*handler)(const char *key, const char *value));

/*
 * Saves KEY=value in the configuration conf (system, camera, mqtt,
 * mqtt_advertise) with "avd_conf.sh set conf", which takes the lock of
 * system.json and writes it atomically.
 * Waits for the script; 0 on success.
 */
int avd_settings_set(const char *conf, const char *key, const char *value);

#endif
