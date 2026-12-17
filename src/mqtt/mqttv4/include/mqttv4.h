#ifndef MQTTV4_H
#define MQTTV4_H

#include <errno.h>
#include <fcntl.h>
#include <unistd.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <signal.h>

#include "config.h"
#include "ipc.h"
#include "mqtt.h"
#include "files.h"

#define MQTTV4_VERSION      "0.1.0"
/* settings: sections "network_services" (mqtt) and "mqtt" of system.json (avd_settings.h) */
#define CA_CERT             "/tmp/sd/yi-hack/etc/mqtt/ca.crt"
#define CLIENT_CERT         "/tmp/sd/yi-hack/etc/mqtt/client.crt"
#define CLIENT_KEY          "/tmp/sd/yi-hack/etc/mqtt/client.key"

#define MQTTV4_SNAPSHOT     "export MOD=$(cat /tmp/sd/yi-hack/model_suffix); /tmp/sd/yi-hack/bin/imggrabber -m $MOD -r high -w"

#define TH_AVAILABLE 0
#define TH_WAITING   1
#define TH_RUNNING   2

typedef struct
{
    char *mqtt_prefix;
    char *mqtt_prefix_stat;
    char *topic_birth_will;
    char *topic_motion;
    char *topic_motion_image;
    double motion_image_delay;
    char *topic_motion_files;
    char *topic_sound_detection;
    char *topic_baby_crying;
    char *topic_ai_person;
    char *topic_ai_animal;
    char *topic_ai_vehicle;
    char *birth_msg;
    char *will_msg;
    char *motion_start_msg;
    char *motion_stop_msg;
    char *ai_person_detection_msg;
    char *ai_vehicle_detection_msg;
    char *ai_animal_detection_msg;
    char *ai_person_detection_stop_msg;
    char *ai_animal_detection_stop_msg;
    char *ai_vehicle_detection_stop_msg;
    char *baby_crying_msg;
    char *baby_crying_stop_msg;
    char *sound_detection_msg;
    char *sound_detection_stop_msg;
} mqttv4_conf_t;

#endif // MQTTV4_H
