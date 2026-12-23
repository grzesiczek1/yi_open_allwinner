#!/bin/sh

export LD_LIBRARY_PATH=/lib:/usr/lib:/home/lib:/home/qigan/lib:/home/app/locallib:/tmp/sd:/tmp/sd/gdb:/tmp/sd/yi-hack/lib

YI_HACK_PREFIX="/tmp/sd/yi-hack"

PATH=$PATH:$YI_HACK_PREFIX/bin:$YI_HACK_PREFIX/usr/bin
LD_LIBRARY_PATH=$YI_HACK_PREFIX/lib:$LD_LIBRARY_PATH

. /tmp/sd/yi-hack/script/avd_get.sh
conf_load mqtt system mqtt_advertise network_services

get_config()
{
    conf_get mqtt $1
}

get_system_config()
{
    conf_get system $1
}

get_mqtt_advertise_config()
{
    conf_get mqtt_advertise $1
}

get_network_addr() {
    LOCAL_IP=$(ifconfig $1 | awk '/inet addr/{print substr($2,6)}')
    LOCAL_MAC=$(cat /sys/class/net/$1/address)
}

get_network_addr eth0
if [ -z $LOCAL_IP ]; then
    get_network_addr wlan0
fi
HTTPD_PORT=$(conf_get network_services httpd_port)

MQTT_IP=$(get_config ip)
MQTT_PORT=$(get_config port)
MQTT_USER=$(get_config user)
MQTT_PASSWORD=$(get_config password)
MQTT_CLIENT_ID=$(get_config client_id)
MQTT_QOS=$(get_config qos)
MQTT_TLS=$(get_config tls)
MQTT_CA_CERT=$(get_config ca_cert)
MQTT_CLIENT_CERT=$(get_config client_cert)
MQTT_CLIENT_KEY=$(get_config client_key)

TOPIC_BIRTH_WILL=$(get_config topic_birth_will)
BIRTH_MSG=$(get_config birth_msg)
WILL_MSG=$(get_config will_msg)

TOPIC_MOTION=$(get_config topic_motion)
MOTION_START_MSG=$(get_config motion_start_msg)
MOTION_STOP_MSG=$(get_config motion_stop_msg)

TOPIC_SOUND_DETECTION=$(get_config topic_sound_detection)
SOUND_DETECTION_MSG=$(get_config sound_detection_msg)
SOUND_DETECTION_STOP_MSG=$(get_config sound_detection_stop_msg)

TOPIC_BABY_CRYING=$(get_config topic_baby_crying)
BABY_CRYING_MSG=$(get_config baby_crying_msg)
BABY_CRYING_STOP_MSG=$(get_config baby_crying_stop_msg)

TOPIC_MOTION_IMAGE=$(get_config topic_motion_image)

# AI: own topics with start and stop
TOPIC_AI_PERSON=$(get_config topic_ai_person)
TOPIC_AI_ANIMAL=$(get_config topic_ai_animal)
TOPIC_AI_VEHICLE=$(get_config topic_ai_vehicle)
AI_PERSON_DETECTION_MSG=$(get_config ai_person_detection_msg)
AI_VEHICLE_DETECTION_MSG=$(get_config ai_vehicle_detection_msg)
AI_ANIMAL_DETECTION_MSG=$(get_config ai_animal_detection_msg)
AI_PERSON_DETECTION_STOP_MSG=$(get_config ai_person_detection_stop_msg)
AI_VEHICLE_DETECTION_STOP_MSG=$(get_config ai_vehicle_detection_stop_msg)
AI_ANIMAL_DETECTION_STOP_MSG=$(get_config ai_animal_detection_stop_msg)

HOST=$MQTT_IP
if [ ! -z $MQTT_PORT ]; then
    HOST=$HOST' -p '$MQTT_PORT
fi
if [ ! -z $MQTT_USER ]; then
    HOST=$HOST' -u '$MQTT_USER' -w '$MQTT_PASSWORD
fi
if [ ! -z $MQTT_CLIENT_ID ]; then
    CLIENT_ID='-i '"$MQTT_CLIENT_ID"_adv_$$
fi

if [ "$MQTT_TLS" == "true" ]; then
    MQTT_TLS="-t"

    if [ -f $YI_HACK_PREFIX/etc/mqtt/ca.crt ]; then
        MQTT_CA_CERT="-A $YI_HACK_PREFIX/etc/mqtt/ca.crt"

        if [ -f $YI_HACK_PREFIX/etc/mqtt/client.crt ]; then
            MQTT_CLIENT_CERT="-c $YI_HACK_PREFIX/etc/mqtt/client.crt"

            if [ -f $YI_HACK_PREFIX/etc/mqtt/client.key ]; then
                MQTT_CLIENT_KEY="-K $YI_HACK_PREFIX/etc/mqtt/client.key"
            else
                MQTT_CLIENT_CERT=""
                MQTT_CLIENT_KEY=""
            fi
        else
            MQTT_CLIENT_CERT=""
            MQTT_CLIENT_KEY=""
        fi
    else
        MQTT_TLS=""
        MQTT_CA_CERT=""
        MQTT_CLIENT_CERT=""
        MQTT_CLIENT_KEY=""
    fi
else
    MQTT_TLS=""
    MQTT_CA_CERT=""
    MQTT_CLIENT_CERT=""
    MQTT_CLIENT_KEY=""
fi

MQTT_PREFIX=$(get_config prefix)

HOMEASSISTANT_MQTT_PREFIX=$(get_mqtt_advertise_config homeassistant_mqtt_prefix)
HOMEASSISTANT_RETAIN=$(get_mqtt_advertise_config homeassistant_retain)
HOMEASSISTANT_QOS=$(get_mqtt_advertise_config homeassistant_qos)
MQTT_ADV_INFO_GLOBAL_ENABLE=$(get_mqtt_advertise_config info_global_enable)
MQTT_ADV_INFO_GLOBAL_TOPIC=$(get_mqtt_advertise_config info_global_topic)
MQTT_ADV_INFO_GLOBAL_RETAIN=$(get_mqtt_advertise_config info_global_retain)
MQTT_ADV_INFO_GLOBAL_QOS=$(get_mqtt_advertise_config info_global_qos)
MQTT_ADV_CAMERA_SETTING_ENABLE=$(get_mqtt_advertise_config camera_setting_enable)
MQTT_ADV_CAMERA_SETTING_TOPIC=$(get_mqtt_advertise_config camera_setting_topic)
MQTT_ADV_CAMERA_SETTING_RETAIN=$(get_mqtt_advertise_config camera_setting_retain)
MQTT_ADV_CAMERA_SETTING_QOS=$(get_mqtt_advertise_config camera_setting_qos)
MQTT_ADV_TELEMETRY_ENABLE=$(get_mqtt_advertise_config telemetry_enable)
MQTT_ADV_TELEMETRY_TOPIC=$(get_mqtt_advertise_config telemetry_topic)
MQTT_ADV_TELEMETRY_RETAIN=$(get_mqtt_advertise_config telemetry_retain)
MQTT_ADV_TELEMETRY_QOS=$(get_mqtt_advertise_config telemetry_retain)
NAME=$(get_mqtt_advertise_config homeassistant_name)
IDENTIFIERS=$(get_mqtt_advertise_config homeassistant_identifiers)
MANUFACTURER=$(get_mqtt_advertise_config homeassistant_manufacturer)
MODEL=$(get_mqtt_advertise_config homeassistant_model)
SW_VERSION=$(cat $YI_HACK_PREFIX/version)
DEVICE_DETAILS="{\"identifiers\":[\"$IDENTIFIERS\"],\"connections\":[[\"mac\",\"${LOCAL_MAC}\"]],\"manufacturer\":\"$MANUFACTURER\",\"model\":\"$MODEL\",\"name\":\"$NAME\",\"sw_version\":\"$SW_VERSION\",\"configuration_url\":\"http://$LOCAL_IP:$HTTPD_PORT\"}"
if [ "$HOMEASSISTANT_RETAIN" == "true" ]; then
    HA_RETAIN="-r"
else
    HA_RETAIN=""
fi
if [ "$HOMEASSISTANT_QOS" == "0" ] || [ "$HOMEASSISTANT_QOS" == "1" ] || [ "$HOMEASSISTANT_QOS" == "2" ]; then
    HA_QOS="-q $HOMEASSISTANT_QOS"
else
    HA_QOS=""
fi

mqtt_publish(){
  $YI_HACK_PREFIX/bin/mqtt-pub -T $HA_QOS $HA_RETAIN -h $HOST $CLIENT_ID $MQTT_TLS $MQTT_CA_CERT $MQTT_CLIENT_CERT $MQTT_CLIENT_KEY -n $TOPIC -m "$CONTENT"
}
hass_topic(){
  # type, topic, Full name (optional)
#  [ -n "$3" ] && UNIQUE_NAME="$NAME $3"
  [ -n "$3" ] && UNIQUE_NAME="$3"
  # settings: names of system.json (camera.power), with "_" for "." in the ids
  ID=$(echo "$2" | tr . _)
  UNIQUE_ID="$IDENTIFIERS-$ID"
  TOPIC="$HOMEASSISTANT_MQTT_PREFIX/$1/$IDENTIFIERS/$ID/config"
}
hass_setup_number(){
  # topic, Full name, icon, state_topic, min, max, step, mode, entity category (optional)
  hass_topic "number" "$1" "$2"
  CONTENT='{"availability_topic":"'$MQTT_PREFIX'/'$TOPIC_BIRTH_WILL'","payload_available":"'$BIRTH_MSG'","payload_not_available":"'$WILL_MSG'","device":'$DEVICE_DETAILS','$QOS' '$RETAIN' "icon":"mdi:'$3'","state_topic":"'$MQTT_PREFIX'/'$4'","name":"'$UNIQUE_NAME'","unique_id":"'$UNIQUE_ID'","value_template":"{{ value_json[\"'$1'\"] | int }}", "platform": "mqtt"'
  CONTENT=$CONTENT', "command_topic":"'$MQTT_PREFIX'/'$4'/'$1'/set", "min": '$5', "max": '$6', "step": '$7', "mode": "'$8'"'
  if [ -n "$9" ]; then
    CONTENT=$CONTENT', "entity_category":"'$9'"'
  fi
  CONTENT="$CONTENT}"
}
hass_setup_select(){
  # topic, Full name, icon, state_topic, options (as quoted list), entity category (optional)
  hass_topic "select" "$1" "$2"
  CONTENT='{"availability_topic":"'$MQTT_PREFIX'/'$TOPIC_BIRTH_WILL'","payload_available":"'$BIRTH_MSG'","payload_not_available":"'$WILL_MSG'","device":'$DEVICE_DETAILS','$QOS' '$RETAIN' "icon":"mdi:'$3'","state_topic":"'$MQTT_PREFIX'/'$4'","name":"'$UNIQUE_NAME'","unique_id":"'$UNIQUE_ID'","value_template":"{{ value_json[\"'$1'\"] }}", "platform": "mqtt"'
  CONTENT=$CONTENT', "command_topic":"'$MQTT_PREFIX'/'$4'/'$1'/set", "options": ['$5']'
  if [ -n "$6" ]; then
    CONTENT=$CONTENT', "entity_category":"'$6'"'
  fi
  CONTENT="$CONTENT}"
}
hass_setup_sensor(){
  # topic, Full name, icon, state_topic, unit_of_measurement (optional), entity category (optional)
  hass_topic "sensor" "$1" "$2"
  CONTENT='{"availability_topic":"'$MQTT_PREFIX'/'$TOPIC_BIRTH_WILL'","payload_available":"'$BIRTH_MSG'","payload_not_available":"'$WILL_MSG'","device":'$DEVICE_DETAILS','$QOS' '$RETAIN' "icon":"mdi:'$3'","state_topic":"'$MQTT_PREFIX'/'$4'","name":"'$UNIQUE_NAME'","unique_id":"'$UNIQUE_ID'","value_template":"{{ value_json.'$1' }}", "platform": "mqtt"'
  if [ -n "$5" ]; then
    CONTENT=$CONTENT', "unit_of_measurement":"'$5'"'
  fi
  if [ -n "$6" ]; then
    CONTENT=$CONTENT', "entity_category":"'$6'"'
  fi
  CONTENT="$CONTENT}"
}
hass_setup_switch(){
  # topic, Full name, icon, state_topic, entity_category (optional)
  hass_topic "switch" "$1" "$2"
  CONTENT='{"availability_topic":"'$MQTT_PREFIX'/'$TOPIC_BIRTH_WILL'","payload_available":"'$BIRTH_MSG'","payload_not_available":"'$WILL_MSG'","device":'$DEVICE_DETAILS','$QOS' '$RETAIN' "icon":"mdi:'$3'","state_topic":"'$MQTT_PREFIX'/'$4'","name":"'$UNIQUE_NAME'","unique_id":"'$UNIQUE_ID'","value_template":"{{ \"ON\" if value_json[\"'$1'\"] else \"OFF\" }}", "platform": "mqtt"'
  CONTENT=$CONTENT', "command_topic":"'$MQTT_PREFIX'/'$4'/'$1'/set", "payload_on":"true", "payload_off":"false", "state_on":"ON", "state_off":"OFF"'
  if [ -n "$5" ]; then
    CONTENT=$CONTENT', "entity_category":"'$5'"'
  fi
  CONTENT="$CONTENT}"
}

if [ "$MQTT_ADV_INFO_GLOBAL_ENABLE" == "true" ]; then
    #Don't know why... ..Home Assistant don't allow retain for Sensor and Binary Sensor
    ## if [ "$MQTT_ADV_INFO_GLOBAL_RETAIN" == "true" ]; then
    ##    RETAIN='"retain":true, '
    ## else
        RETAIN=""
    ## fi
    if [ "$MQTT_ADV_INFO_GLOBAL_QOS" == "1" ] || [ "$MQTT_ADV_INFO_GLOBAL_QOS" == "2" ]; then
        QOS='"qos":'$MQTT_ADV_INFO_GLOBAL_QOS', '
    else
        QOS=""
    fi
    #Hostname
    hass_setup_sensor "hostname" "Hostname" "network" $MQTT_ADV_INFO_GLOBAL_TOPIC "" "diagnostic"
    mqtt_publish
    #IP
    hass_setup_sensor "local_ip" "Local IP" "ip" $MQTT_ADV_INFO_GLOBAL_TOPIC "" "diagnostic"
    mqtt_publish
    #Netmask
    hass_setup_sensor "netmask" "Netmask" "ip" $MQTT_ADV_INFO_GLOBAL_TOPIC "" "diagnostic"
    mqtt_publish
    #Gateway
    hass_setup_sensor "gateway" "Gateway" "ip" $MQTT_ADV_INFO_GLOBAL_TOPIC "" "diagnostic"
    mqtt_publish
    #WLan ESSID
    hass_setup_sensor "wlan_essid" "WiFi ESSID" "wifi" $MQTT_ADV_INFO_GLOBAL_TOPIC "" "diagnostic"
    mqtt_publish
    #Mac Address
    hass_setup_sensor "mac_addr" "Mac Address" "network" $MQTT_ADV_INFO_GLOBAL_TOPIC "" "diagnostic"
    mqtt_publish
    #Home Version
    hass_setup_sensor "home_version" "Home Version" "memory" $MQTT_ADV_INFO_GLOBAL_TOPIC "" "diagnostic"
    mqtt_publish
    #Firmware Version
    hass_setup_sensor "fw_version" "Firmware Version" "network" $MQTT_ADV_INFO_GLOBAL_TOPIC "" "diagnostic"
    mqtt_publish
    #Model Suffix
    hass_setup_sensor "model_suffix" "Model Suffix" "network" $MQTT_ADV_INFO_GLOBAL_TOPIC "" "diagnostic"
    mqtt_publish
    #Serial Number
    hass_setup_sensor "serial_number" "Serial Number" "webcam" $MQTT_ADV_INFO_GLOBAL_TOPIC "" "diagnostic"
    mqtt_publish
else
    for ITEM in hostname local_ip netmask gateway wlan_essid mac_addr home_version fw_version model_suffix serial_number; do
        TOPIC=$HOMEASSISTANT_MQTT_PREFIX/sensor/$IDENTIFIERS/$ITEM/config
        $YI_HACK_PREFIX/bin/mqtt-pub -T $HA_QOS $HA_RETAIN -h $HOST $CLIENT_ID $MQTT_TLS $MQTT_CA_CERT $MQTT_CLIENT_CERT $MQTT_CLIENT_KEY -n $TOPIC -m ""
    done
fi
if [ "$MQTT_ADV_TELEMETRY_ENABLE" == "true" ]; then
    #Don't know why... ..Home Assistant don't allow retain for Sensor and Binary Sensor
    ## if [ "$MQTT_ADV_TELEMETRY_RETAIN" == "true" ]; then
    ##    RETAIN='"retain":true, '
    ## else
        RETAIN=""
    ## fi
    if [ "$MQTT_ADV_TELEMETRY_QOS" == "true" ] || [ "$MQTT_ADV_TELEMETRY_QOS" == "2" ]; then
        QOS='"qos":'$MQTT_ADV_TELEMETRY_QOS', '
    else
        QOS=""
    fi
    #Total Memory
    hass_setup_sensor "total_memory" "Total Memory" "memory" $MQTT_ADV_TELEMETRY_TOPIC "KB" "diagnostic"
    mqtt_publish
    #Free Memory
    hass_setup_sensor "free_memory" "Free Memory" "memory" $MQTT_ADV_TELEMETRY_TOPIC "KB" "diagnostic"
    mqtt_publish
    #FreeSD
    hass_topic "sensor" "free_sd" "Free SD"
    CONTENT='{"availability_topic":"'$MQTT_PREFIX'/'$TOPIC_BIRTH_WILL'","payload_available":"'$BIRTH_MSG'","payload_not_available":"'$WILL_MSG'","device":'$DEVICE_DETAILS','$QOS' '$RETAIN' "icon":"mdi:micro-sd","state_topic":"'$MQTT_PREFIX'/'$MQTT_ADV_TELEMETRY_TOPIC'","name":"'$UNIQUE_NAME'","unique_id":"'$UNIQUE_ID'","value_template":"{{ value_json.free_sd|regex_replace(find=\"%\", replace=\"\", ignorecase=False) }}","platform": "mqtt","unit_of_measurement":"%","entity_category": "diagnostic"}'
    mqtt_publish
    #Load AVG
    hass_setup_sensor "load_avg" "Load AVG" "network" $MQTT_ADV_TELEMETRY_TOPIC "" "diagnostic"
    mqtt_publish
    #Uptime
    hass_topic "sensor" "uptime" "Uptime"
    CONTENT='{"availability_topic":"'$MQTT_PREFIX'/'$TOPIC_BIRTH_WILL'","payload_available":"'$BIRTH_MSG'","payload_not_available":"'$WILL_MSG'","device":'$DEVICE_DETAILS','$QOS' '$RETAIN' "device_class":"timestamp","icon":"mdi:timer-outline","state_topic":"'$MQTT_PREFIX'/'$MQTT_ADV_TELEMETRY_TOPIC'","name":"'$UNIQUE_NAME'","'unique_id'":"'$UNIQUE_ID'","value_template":"{{ (as_timestamp(now())-(value_json.uptime|int))|timestamp_local }}", "platform": "mqtt","entity_category": "diagnostic"}'
    mqtt_publish
    #WLanStrenght
    hass_topic "sensor" "wlan_strength" "Wlan Strengh"
    CONTENT='{"availability_topic":"'$MQTT_PREFIX'/'$TOPIC_BIRTH_WILL'","payload_available":"'$BIRTH_MSG'","payload_not_available":"'$WILL_MSG'","device":'$DEVICE_DETAILS','$QOS' '$RETAIN' "icon":"mdi:wifi","state_topic":"'$MQTT_PREFIX'/'$MQTT_ADV_TELEMETRY_TOPIC'","name":"'$UNIQUE_NAME'","unique_id":"'$UNIQUE_ID'","value_template":"{{ ((value_json.wlan_strength|int) * 100 / 70 )|int }}","platform": "mqtt","unit_of_measurement":"%","entity_category": "diagnostic"}'
    mqtt_publish
    #WLanSignal
    hass_topic "sensor" "wlan_signal" "Wlan Signal"
    CONTENT='{"availability_topic":"'$MQTT_PREFIX'/'$TOPIC_BIRTH_WILL'","payload_available":"'$BIRTH_MSG'","payload_not_available":"'$WILL_MSG'","device":'$DEVICE_DETAILS','$QOS' '$RETAIN' "device_class":"signal_strength","state_class":"measurement","state_topic":"'$MQTT_PREFIX'/'$MQTT_ADV_TELEMETRY_TOPIC'","name":"'$UNIQUE_NAME'","unique_id":"'$UNIQUE_ID'","value_template":"{{ value_json.wlan_signal | default(none) }}","platform": "mqtt","unit_of_measurement":"dBm","entity_category": "diagnostic"}'
    mqtt_publish
else
    for ITEM in total_memory free_memory free_sd load_avg uptime wlan_strength wlan_signal; do
        hass_topic "sensor" "$ITEM"
        $YI_HACK_PREFIX/bin/mqtt-pub -T $HA_QOS $HA_RETAIN -h $HOST $CLIENT_ID $MQTT_TLS $MQTT_CA_CERT $MQTT_CLIENT_CERT $MQTT_CLIENT_KEY -n $TOPIC -m ""
    done
fi

# Motion Detection
hass_topic "binary_sensor" "motion_detection" "Movement"
MQTT_RETAIN_MOTION=$(get_config retain_motion)
#Don't know why... ..Home Assistant don't allow retain for Sensor and Binary Sensor
# if [ "$MQTT_RETAIN_MOTION" == "true" ]; then
#    RETAIN='"retain":true, '
# else
    RETAIN=""
# fi
CONTENT='{"availability_topic":"'$MQTT_PREFIX'/'$TOPIC_BIRTH_WILL'","payload_available":"'$BIRTH_MSG'","payload_not_available":"'$WILL_MSG'","device":'$DEVICE_DETAILS', "qos": "'$MQTT_QOS'", '$RETAIN' "device_class":"motion","state_topic":"'$MQTT_PREFIX'/'$TOPIC_MOTION'","name":"'$UNIQUE_NAME'","unique_id":"'$UNIQUE_ID'","payload_on":"'$MOTION_START_MSG'","payload_off":"'$MOTION_STOP_MSG'", "platform": "mqtt"}'
mqtt_publish
# Person Detection
hass_topic "binary_sensor" "ai_person_detection" "Person Detection"
MQTT_RETAIN_AI_PERSON_DETECTION=$(get_config retain_ai_detection)
#Don't know why... ..Home Assistant don't allow retain for Sensor and Binary Sensor
# if [ "$MQTT_RETAIN_AI_PERSON_DETECTION" == "true" ]; then
#    RETAIN='"retain":true, '
# else
    RETAIN=""
# fi
CONTENT='{"availability_topic":"'$MQTT_PREFIX'/'$TOPIC_BIRTH_WILL'","payload_available":"'$BIRTH_MSG'","payload_not_available":"'$WILL_MSG'","device":'$DEVICE_DETAILS', "qos": "'$MQTT_QOS'", '$RETAIN' "device_class":"motion","state_topic":"'$MQTT_PREFIX'/'$TOPIC_AI_PERSON'","name":"'$UNIQUE_NAME'","unique_id":"'$UNIQUE_ID'","payload_on":"'$AI_PERSON_DETECTION_MSG'","payload_off":"'$AI_PERSON_DETECTION_STOP_MSG'", "platform": "mqtt"}'
mqtt_publish
# Vehicle Detection
hass_topic "binary_sensor" "ai_vehicle_detection" "Vehicle Detection"
MQTT_RETAIN_AI_VEHICLE_DETECTION=$(get_config retain_ai_detection)
#Don't know why... ..Home Assistant don't allow retain for Sensor and Binary Sensor
# if [ "$MQTT_RETAIN_AI_VEHICLE_DETECTION" == "true" ]; then
#    RETAIN='"retain":true, '
# else
    RETAIN=""
# fi
CONTENT='{"availability_topic":"'$MQTT_PREFIX'/'$TOPIC_BIRTH_WILL'","payload_available":"'$BIRTH_MSG'","payload_not_available":"'$WILL_MSG'","device":'$DEVICE_DETAILS', "qos": "'$MQTT_QOS'", '$RETAIN' "device_class":"motion","state_topic":"'$MQTT_PREFIX'/'$TOPIC_AI_VEHICLE'","name":"'$UNIQUE_NAME'","unique_id":"'$UNIQUE_ID'","payload_on":"'$AI_VEHICLE_DETECTION_MSG'","payload_off":"'$AI_VEHICLE_DETECTION_STOP_MSG'", "platform": "mqtt"}'
mqtt_publish
# Animal Detection
hass_topic "binary_sensor" "ai_animal_detection" "Animal Detection"
MQTT_RETAIN_AI_ANIMAL_DETECTION=$(get_config retain_ai_detection)
#Don't know why... ..Home Assistant don't allow retain for Sensor and Binary Sensor
# if [ "$MQTT_RETAIN_AI_ANIMAL_DETECTION" == "true" ]; then
#    RETAIN='"retain":true, '
# else
    RETAIN=""
# fi
CONTENT='{"availability_topic":"'$MQTT_PREFIX'/'$TOPIC_BIRTH_WILL'","payload_available":"'$BIRTH_MSG'","payload_not_available":"'$WILL_MSG'","device":'$DEVICE_DETAILS', "qos": "'$MQTT_QOS'", '$RETAIN' "device_class":"motion","state_topic":"'$MQTT_PREFIX'/'$TOPIC_AI_ANIMAL'","name":"'$UNIQUE_NAME'","unique_id":"'$UNIQUE_ID'","payload_on":"'$AI_ANIMAL_DETECTION_MSG'","payload_off":"'$AI_ANIMAL_DETECTION_STOP_MSG'", "platform": "mqtt"}'
mqtt_publish
# Sound Detection
hass_topic "binary_sensor" "sound_detection" "Sound Detection"
MQTT_RETAIN_SOUND_DETECTION=$(get_config retain_sound_detection)
#Don't know why... ..Home Assistant don't allow retain for Sensor and Binary Sensor
# if [ "$MQTT_RETAIN_SOUND_DETECTION" == "true" ]; then
#    RETAIN='"retain":true, '
# else
    RETAIN=""
# fi
CONTENT='{"availability_topic":"'$MQTT_PREFIX'/'$TOPIC_BIRTH_WILL'","payload_available":"'$BIRTH_MSG'","payload_not_available":"'$WILL_MSG'","device":'$DEVICE_DETAILS', "qos": "'$MQTT_QOS'", '$RETAIN' "device_class":"sound","state_topic":"'$MQTT_PREFIX'/'$TOPIC_SOUND_DETECTION'","name":"'$UNIQUE_NAME'","unique_id":"'$UNIQUE_ID'","payload_on":"'$SOUND_DETECTION_MSG'","payload_off":"'$SOUND_DETECTION_STOP_MSG'", "platform": "mqtt"}'
mqtt_publish
# Baby Crying Detection (own topic, with start and stop like the sound)
hass_topic "binary_sensor" "baby_crying" "Baby Crying"
RETAIN=""
CONTENT='{"availability_topic":"'$MQTT_PREFIX'/'$TOPIC_BIRTH_WILL'","payload_available":"'$BIRTH_MSG'","payload_not_available":"'$WILL_MSG'","device":'$DEVICE_DETAILS', "qos": "'$MQTT_QOS'", '$RETAIN' "device_class":"sound","icon":"mdi:baby-face-outline","state_topic":"'$MQTT_PREFIX'/'$TOPIC_BABY_CRYING'","name":"'$UNIQUE_NAME'","unique_id":"'$UNIQUE_ID'","payload_on":"'$BABY_CRYING_MSG'","payload_off":"'$BABY_CRYING_STOP_MSG'", "platform": "mqtt"}'
mqtt_publish
# Motion Detection Image
hass_topic "camera" "motion_detection_image" "Motion Detection Image"
MQTT_RETAIN_MOTION_IMAGE=$(get_config retain_motion_image)
#Don't know why... ..Home Assistant don't allow retain for Sensor and Binary Sensor
# if [ "$MQTT_RETAIN_MOTION_IMAGE" == "true" ]; then
#    RETAIN='"retain":true, '
# else
    RETAIN=""
# fi
CONTENT='{"availability_topic":"'$MQTT_PREFIX'/'$TOPIC_BIRTH_WILL'","payload_available":"'$BIRTH_MSG'","payload_not_available":"'$WILL_MSG'","device":'$DEVICE_DETAILS', "qos": "'$MQTT_QOS'", '$RETAIN' "topic":"'$MQTT_PREFIX'/'$TOPIC_MOTION_IMAGE'","name":"'$UNIQUE_NAME'","unique_id":"'$UNIQUE_ID'", "platform": "mqtt"}'
mqtt_publish
# Entities of the camera settings (type:key)
NEW_ENTITIES="switch:camera.power select:record.mode switch:detect.motion.enable select:detect.motion.sensitivity
switch:detect.ai.person switch:detect.ai.vehicle switch:detect.ai.animal
switch:detect.tracking.enable switch:detect.sound.abnormal switch:detect.sound.babycry
number:detect.sound.threshold switch:camera.led select:daynight.mode switch:video.rotate"
if [ "$MQTT_ADV_CAMERA_SETTING_ENABLE" == "true" ]; then
    if [ "$MQTT_ADV_CAMERA_SETTING_RETAIN" == "true" ]; then
        RETAIN='"retain":true, '
    else
        RETAIN=""
    fi
    if [ "$MQTT_ADV_CAMERA_SETTING_QOS" == "1" ] || [ "$MQTT_ADV_CAMERA_SETTING_QOS" == "2" ]; then
        QOS='"qos":'$MQTT_ADV_CAMERA_SETTING_QOS', '
    else
        QOS=""
    fi
    # Settings of the camera: names of system.json (avd_conf.sh page camera,
    # published by mqtt_adv_config.sh; changed by mqtt_set_config.sh)
    hass_setup_switch "camera.power" "Switch Status" "video" $MQTT_ADV_CAMERA_SETTING_TOPIC "config"
    mqtt_publish
    hass_setup_select "record.mode" "Recording" "content-save" $MQTT_ADV_CAMERA_SETTING_TOPIC '"motion","always","off"' "config"
    mqtt_publish
    hass_setup_switch "detect.motion.enable" "Motion Detection" "motion-sensor" $MQTT_ADV_CAMERA_SETTING_TOPIC "config"
    mqtt_publish
    hass_setup_select "detect.motion.sensitivity" "Detection sensitivity" "knob" $MQTT_ADV_CAMERA_SETTING_TOPIC '"low","medium","high"' "config"
    mqtt_publish
    hass_setup_switch "detect.ai.person" "AI Person Detection" "human-greeting-variant" $MQTT_ADV_CAMERA_SETTING_TOPIC "config"
    mqtt_publish
    hass_setup_switch "detect.ai.vehicle" "AI Vehicle Detection" "car" $MQTT_ADV_CAMERA_SETTING_TOPIC "config"
    mqtt_publish
    hass_setup_switch "detect.ai.animal" "AI Animal Detection" "dog-side" $MQTT_ADV_CAMERA_SETTING_TOPIC "config"
    mqtt_publish
    hass_setup_switch "detect.tracking.enable" "Motion Tracking" "motion" $MQTT_ADV_CAMERA_SETTING_TOPIC "config"
    mqtt_publish
    hass_setup_switch "detect.sound.abnormal" "Sound Detection" "music-note" $MQTT_ADV_CAMERA_SETTING_TOPIC "config"
    mqtt_publish
    hass_setup_switch "detect.sound.babycry" "Baby Crying Detection" "baby-face-outline" $MQTT_ADV_CAMERA_SETTING_TOPIC "config"
    mqtt_publish
    hass_setup_number "detect.sound.threshold" "Sound Detection threshold" "account-voice" $MQTT_ADV_CAMERA_SETTING_TOPIC 30 90 5 "slider" "config"
    mqtt_publish
    hass_setup_switch "camera.led" "Status Led" "led-on" $MQTT_ADV_CAMERA_SETTING_TOPIC "config"
    mqtt_publish
    hass_setup_select "daynight.mode" "Day/Night" "weather-night" $MQTT_ADV_CAMERA_SETTING_TOPIC '"auto","day","night"' "config"
    mqtt_publish
    hass_setup_switch "video.rotate" "Rotate 180" "rotate-right" $MQTT_ADV_CAMERA_SETTING_TOPIC "config"
    mqtt_publish
    REMOVE=""
else
    REMOVE="$NEW_ENTITIES"
fi
# Without camera settings their entities are removed
for ITEM in $REMOVE; do
    hass_topic "${ITEM%%:*}" "${ITEM#*:}"
    $YI_HACK_PREFIX/bin/mqtt-pub -T $HA_QOS $HA_RETAIN -h $HOST $CLIENT_ID $MQTT_TLS $MQTT_CA_CERT $MQTT_CLIENT_CERT $MQTT_CLIENT_KEY -n $TOPIC -m ""
done
