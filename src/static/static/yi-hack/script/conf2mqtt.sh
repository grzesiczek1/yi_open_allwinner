#!/bin/sh

export LD_LIBRARY_PATH=/lib:/usr/lib:/home/lib:/home/qigan/lib:/home/app/locallib:/tmp/sd:/tmp/sd/gdb:/tmp/sd/yi-hack/lib

YI_HACK_PREFIX="/tmp/sd/yi-hack"
AVD_CONF="$YI_HACK_PREFIX/script/avd_conf.sh"

# MQTT settings of system.json (section mqtt, new names)
. $YI_HACK_PREFIX/script/avd_get.sh
conf_load mqtt
MQTT_IP=$(conf_get mqtt ip)
MQTT_PORT=$(conf_get mqtt port)
MQTT_TLS=$(conf_get mqtt tls)
MQTT_USER=$(conf_get mqtt user)
MQTT_PASSWORD=$(conf_get mqtt password)
MQTT_CLIENT_ID=$(conf_get mqtt client_id)
MQTT_PREFIX=$(conf_get mqtt prefix)

if [ -z "$MQTT_IP" ]; then
    exit
fi
if [ -z "$MQTT_PORT" ]; then
    exit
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

if [ ! -z "$MQTT_USER" ]; then
    MQTT_USER="-u $MQTT_USER"
fi

if [ ! -z "$MQTT_PASSWORD" ]; then
    MQTT_PASSWORD="-w $MQTT_PASSWORD"
fi
if [ ! -z "$MQTT_CLIENT_ID" ]; then
    MQTT_CLIENT_ID="-i $MQTT_CLIENT_ID"_conf2mqtt
fi

# settings of the page $1 (default camera, see etc/settings_keys.json) with the
# names of system.json, one message per key on <prefix>/stat/<page>/<key>; not the
# credentials (users and passwords)
PAGE="${1:-camera}"
case "$PAGE" in
    ''|*[!a-z_]*) exit ;;
esac
sh $AVD_CONF page "$PAGE" 2> /dev/null | jq -r 'to_entries[] | select(.key | test("password|user") | not) | "\(.key)=\(.value | tostring | gsub("\n"; "\\n"))"' |
while IFS='=' read -r key val ; do
    $YI_HACK_PREFIX/bin/mqtt-pub -T -h "$MQTT_IP" -p "$MQTT_PORT" $MQTT_CLIENT_ID $MQTT_USER $MQTT_PASSWORD $MQTT_TLS $MQTT_CA_CERT $MQTT_CLIENT_CERT $MQTT_CLIENT_KEY -n "$MQTT_PREFIX/stat/$PAGE/$key" -m "$val" -r
    sleep 0.1
done
