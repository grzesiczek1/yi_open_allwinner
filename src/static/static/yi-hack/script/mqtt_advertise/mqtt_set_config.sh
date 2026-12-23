#!/bin/sh

# Camera settings from MQTT (<prefix>/<camera setting topic>/<key>/set, key with
# the names of system.json: yicam/camera_setting/camera.power/set true). The values
# are checked and saved with avd_conf.sh setkey (the keys of etc/settings_keys.json),
# which makes dispatcher and avd apply them; then mqtt_adv_config.sh publishes the
# new state. <prefix>/<camera setting topic>/ptz_preset/set N: go to the preset N.

export LD_LIBRARY_PATH=/lib:/usr/lib:/home/lib:/home/qigan/lib:/home/app/locallib:/tmp/sd:/tmp/sd/gdb:/tmp/sd/yi-hack/lib

YI_HACK_PREFIX="/tmp/sd/yi-hack"

CONFIG_SET="script/mqtt_advertise/mqtt_adv_config.sh"
AVD_CONF="$YI_HACK_PREFIX/script/avd_conf.sh"

PATH=$PATH:$YI_HACK_PREFIX/bin:$YI_HACK_PREFIX/usr/bin
LD_LIBRARY_PATH=$YI_HACK_PREFIX/lib:$LD_LIBRARY_PATH

. /tmp/sd/yi-hack/script/avd_get.sh
conf_load mqtt mqtt_advertise

get_config()
{
    conf_get mqtt $1
}

get_mqtt_advertise_config()
{
    conf_get mqtt_advertise $1
}

MQTT_IP=$(get_config ip)
MQTT_PORT=$(get_config port)
MQTT_USER=$(get_config user)
MQTT_PASSWORD=$(get_config password)
MQTT_CLIENT_ID=$(get_config client_id)
MQTT_TLS=$(get_config tls)
MQTT_CA_CERT=$(get_config ca_cert)
MQTT_CLIENT_CERT=$(get_config client_cert)
MQTT_CLIENT_KEY=$(get_config client_key)

HOST=$MQTT_IP
if [ ! -z $MQTT_PORT ]; then
    HOST=$HOST' -p '$MQTT_PORT
fi
if [ ! -z $MQTT_USER ]; then
    HOST=$HOST' -u '$MQTT_USER' -w '$MQTT_PASSWORD
fi
if [ ! -z $MQTT_CLIENT_ID ]; then
    CLIENT_ID=' -i '"$MQTT_CLIENT_ID"_adv_sub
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
MQTT_ADV_CAMERA_SETTING_TOPIC=$(get_mqtt_advertise_config camera_setting_topic)
TOPIC=$MQTT_PREFIX'/'$MQTT_ADV_CAMERA_SETTING_TOPIC'/+/set'

while :; do
$YI_HACK_PREFIX/bin/mqtt-sub -T -v -h $HOST $CLIENT_ID $MQTT_TLS $MQTT_CA_CERT $MQTT_CLIENT_CERT $MQTT_CLIENT_KEY -n $TOPIC | while read -r SUBSCRIBED; do
    CONF=$(echo $SUBSCRIBED | awk '{print $1}' | awk -F / '{ print tolower($(NF-1)) }')
    VAL=$(echo $SUBSCRIBED | awk '{print $2}')
    case "$CONF" in
        ''|*[!a-z0-9_.]*) continue ;;
    esac
    if [ "$CONF" == "ptz_preset" ] ; then
        # An action, not a setting
        case "$VAL" in
            [0-7]) ipc_cmd -p $VAL & ;;
        esac
    else
        # Settings: checked and saved in system.json (avd_conf.sh makes dispatcher and
        # avd reload, and they apply them)
        $AVD_CONF setkey "$CONF" "$VAL" > /dev/null
    fi
    $YI_HACK_PREFIX/$CONFIG_SET
done

# program exited, wait and retry
sleep 4
done
