#!/bin/sh

export LD_LIBRARY_PATH=/lib:/usr/lib:/home/lib:/home/qigan/lib:/home/app/locallib:/tmp/sd:/tmp/sd/gdb:/tmp/sd/yi-hack/lib

YI_HACK_PREFIX="/tmp/sd/yi-hack"

PATH=$PATH:$YI_HACK_PREFIX/bin:$YI_HACK_PREFIX/usr/bin
# settings of the page Camera with the names of system.json, without the FTP client
# (credentials)
CONTENT=$(sh $YI_HACK_PREFIX/script/avd_conf.sh page camera | jq -c 'with_entries(select(.key | startswith("ftp_client.") | not))')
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
    CLIENT_ID=' -i '"$MQTT_CLIENT_ID"_adv_$$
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
MQTT_ADV_CAMERA_SETTING_RETAIN=$(get_mqtt_advertise_config camera_setting_retain)
MQTT_ADV_CAMERA_SETTING_QOS=$(get_mqtt_advertise_config camera_setting_qos)
if [ "$MQTT_ADV_CAMERA_SETTING_RETAIN" == "true" ]; then
    RETAIN="-r"
else
    RETAIN=""
fi
if [ "$MQTT_ADV_CAMERA_SETTING_QOS" == "0" ] || [ "$MQTT_ADV_CAMERA_SETTING_QOS" == "1" ] || [ "$MQTT_ADV_CAMERA_SETTING_QOS" == "2" ]; then
    QOS="-q $MQTT_ADV_CAMERA_SETTING_QOS"
else
    QOS=""
fi
TOPIC=$MQTT_PREFIX/$MQTT_ADV_CAMERA_SETTING_TOPIC

$YI_HACK_PREFIX/bin/mqtt-pub -T $QOS $RETAIN -h $HOST $CLIENT_ID $MQTT_TLS $MQTT_CA_CERT $MQTT_CLIENT_CERT $MQTT_CLIENT_KEY -n $TOPIC -m "$CONTENT"
