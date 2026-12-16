/**
 * @file avd_settings.h
 * @brief The settings of system.json.
 */
#ifndef AVD_SETTINGS_H
#define AVD_SETTINGS_H

#define SYSTEM_JSON_FILE   "/tmp/sd/yi-hack/etc/system.json"    /**< settings file */
#define AVD_CONF_SCRIPT "/tmp/sd/yi-hack/script/avd_conf.sh"    /**< writer of the sections */

/**
 * @brief Read the members of a section of system.json.
 *
 * Calls handler(key, value) for every member of the section (strings as they
 * are, numbers as text, true/false as yes/no; objects, as mqtt.advertise, are
 * skipped). A missing section is empty.
 *
 * @param section name of the section
 * @param handler called with the key and the value of every member
 * @return 0 on success, -1 if system.json can't be read or parsed (message
 *         on stderr)
 */
int avd_settings_read(const char *section, void (*handler)(const char *key, const char *value));

/**
 * @brief Save KEY=value in a configuration.
 *
 * Runs "avd_conf.sh set conf", which takes the lock of system.json and
 * writes it atomically, with {"KEY": "value"} on its stdin, and waits for
 * the script.
 *
 * @param conf  configuration: system, camera, mqtt, mqtt_advertise
 * @param key   key
 * @param value value (as a JSON string)
 * @return 0 on success, -1 otherwise
 */
int avd_settings_set(const char *conf, const char *key, const char *value);

#endif
