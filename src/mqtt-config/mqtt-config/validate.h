/**
 * @file validate.h
 * @brief Commands received on \<prefix\>/cmnd/... (see validate.c).
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <limits.h>
#include <errno.h>

/**
 * @brief Publishes the settings of a page with conf2mqtt.sh.
 * @param page page name (lower case letters and _, at most 32)
 * @return 1 if done, 0 otherwise
 */
int mqtt_dump(const char *page);
/**
 * @brief Runs the command of the topic \<prefix\>/cmnd/FILE/PARAM.
 * @param file page of the settings (camera, mqtt, ...) or ptz
 * @param param key of system.json (with a dot) or PTZ action
 * @param value payload
 * @return 1 if done, 0 if refused or failed
 */
int mqtt_command(const char *file, const char *param, const char *value);
