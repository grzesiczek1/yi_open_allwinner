#!/bin/sh

export LD_LIBRARY_PATH=/lib:/usr/lib:/home/lib:/home/qigan/lib:/home/app/locallib:/tmp/sd:/tmp/sd/gdb:/tmp/sd/yi-hack/lib

YI_HACK_PREFIX="/tmp/sd/yi-hack"
PATH=$PATH:$YI_HACK_PREFIX/bin:$YI_HACK_PREFIX/usr/bin

. /tmp/sd/yi-hack/script/avd_get.sh
conf_load mqtt_advertise

get_mqtt_advertise_config()
{
    conf_get mqtt_advertise $1
}

# the defaults of mqtt_advertise are added to system.json at boot (avd_conf.sh sync)

MQTT_ADV_LINK_ENABLE=$(get_mqtt_advertise_config link_enable)
MQTT_ADV_LINK_BOOT=$(get_mqtt_advertise_config link_boot)
MQTT_ADV_LINK_CRON=$(get_mqtt_advertise_config link_cron)
MQTT_ADV_LINK_CRONTAB=$(get_mqtt_advertise_config link_crontab)
MQTT_ADV_INFO_GLOBAL_ENABLE=$(get_mqtt_advertise_config info_global_enable)
MQTT_ADV_INFO_GLOBAL_BOOT=$(get_mqtt_advertise_config info_global_boot)
MQTT_ADV_INFO_GLOBAL_CRON=$(get_mqtt_advertise_config info_global_cron)
MQTT_ADV_INFO_GLOBAL_CRONTAB=$(get_mqtt_advertise_config info_global_crontab)
MQTT_ADV_CAMERA_SETTING_ENABLE=$(get_mqtt_advertise_config camera_setting_enable)
MQTT_ADV_CAMERA_SETTING_BOOT=$(get_mqtt_advertise_config camera_setting_boot)
MQTT_ADV_CAMERA_SETTING_CRON=$(get_mqtt_advertise_config camera_setting_cron)
MQTT_ADV_CAMERA_SETTING_CRONTAB=$(get_mqtt_advertise_config camera_setting_crontab)
MQTT_ADV_TELEMETRY_ENABLE=$(get_mqtt_advertise_config telemetry_enable)
MQTT_ADV_TELEMETRY_BOOT=$(get_mqtt_advertise_config telemetry_boot)
MQTT_ADV_TELEMETRY_CRON=$(get_mqtt_advertise_config telemetry_cron)
MQTT_ADV_TELEMETRY_CRONTAB=$(get_mqtt_advertise_config telemetry_crontab)
HOMEASSISTANT_ENABLE=$(get_mqtt_advertise_config homeassistant_enable)
HOMEASSISTANT_BOOT=$(get_mqtt_advertise_config homeassistant_boot)
HOMEASSISTANT_CRON=$(get_mqtt_advertise_config homeassistant_cron)
HOMEASSISTANT_CRONTAB=$(get_mqtt_advertise_config homeassistant_crontab)

if [ "$MQTT_ADV_LINK_ENABLE" == "true" ]; then
    if [ "$MQTT_ADV_LINK_BOOT" == "true" ]; then
        $YI_HACK_PREFIX/script/mqtt_advertise/mqtt_adv_links.sh &
    fi
    if [ "$MQTT_ADV_LINK_CRON" == "true" ]; then
        echo "$MQTT_ADV_LINK_CRONTAB  $YI_HACK_PREFIX/script/mqtt_advertise/mqtt_adv_links.sh" >>/var/spool/cron/crontabs/root
    fi
fi
if [ "$MQTT_ADV_INFO_GLOBAL_ENABLE" == "true" ]; then
    if [ "$MQTT_ADV_INFO_GLOBAL_BOOT" == "true" ]; then
        $YI_HACK_PREFIX/script/mqtt_advertise/mqtt_adv_info_global.sh &
    fi
    if [ "$MQTT_ADV_INFO_GLOBAL_CRON" == "true" ]; then
        echo "$MQTT_ADV_INFO_GLOBAL_CRONTAB  $YI_HACK_PREFIX/script/mqtt_advertise/mqtt_adv_info_global.sh" >>/var/spool/cron/crontabs/root
    fi
fi
if [ "$MQTT_ADV_CAMERA_SETTING_ENABLE" == "true" ]; then
    if [ "$MQTT_ADV_CAMERA_SETTING_BOOT" == "true" ]; then
        $YI_HACK_PREFIX/script/mqtt_advertise/mqtt_adv_config.sh &
    fi
    if [ "$MQTT_ADV_CAMERA_SETTING_CRON" == "true" ]; then
        echo "$MQTT_ADV_CAMERA_SETTING_CRONTAB  $YI_HACK_PREFIX/script/mqtt_advertise/mqtt_adv_config.sh" >>/var/spool/cron/crontabs/root
    fi
    FW_VERSION=$(cat $YI_HACK_PREFIX/version)

    $YI_HACK_PREFIX/script/mqtt_advertise/mqtt_set_config.sh &
fi
if [ "$MQTT_ADV_TELEMETRY_ENABLE" == "true" ]; then
    if [ "$MQTT_ADV_TELEMETRY_BOOT" == "true" ]; then
        $YI_HACK_PREFIX/script/mqtt_advertise/mqtt_adv_telemetry.sh &
    fi
    if [ "$MQTT_ADV_TELEMETRY_CRON" == "true" ]; then
        echo "$MQTT_ADV_TELEMETRY_CRONTAB  $YI_HACK_PREFIX/script/mqtt_advertise/mqtt_adv_telemetry.sh" >>/var/spool/cron/crontabs/root
    fi
fi

# $YI_HACK_PREFIX/script/mqtt_advertise/mqtt_adv_homeassistant_clean.sh
if [ "$HOMEASSISTANT_ENABLE" == "true" ]; then
    if [ "$HOMEASSISTANT_BOOT" == "true" ]; then
        $YI_HACK_PREFIX/script/mqtt_advertise/mqtt_adv_homeassistant.sh &
    fi
    if [ "$HOMEASSISTANT_CRON" == "true" ]; then
        echo "$HOMEASSISTANT_CRONTAB  $YI_HACK_PREFIX/script/mqtt_advertise/mqtt_adv_homeassistant.sh" >>/var/spool/cron/crontabs/root
    fi
fi
