#!/bin/sh

# Settings of a page of the web interface (?page=system|camera|onvif|ptz|timelapse|
# mqtt|mqtt_advertise, see etc/settings_keys.json) as a JSON object {"key": value}
# with the names of system.json; ?conf=ptz_presets: the PTZ presets (N: "name,x,y").
# Read with script/avd_conf.sh.

YI_HACK_PREFIX="/tmp/sd/yi-hack"
AVD_CONF=$YI_HACK_PREFIX/script/avd_conf.sh

. $YI_HACK_PREFIX/www/cgi-bin/validate.sh

reply_error()
{
    printf "Content-type: application/json\r\n\r\n"
    printf "{\"error\":\"true\"}"
    exit
}

if ! $(validateQueryString $QUERY_STRING); then
    reply_error
fi

ARG="$(echo $QUERY_STRING | cut -d'=' -f1)"
VAL="$(echo $QUERY_STRING | cut -d'=' -f2)"

if [ "$ARG" == "page" ] && OUT="$($AVD_CONF page "$VAL" 2> /dev/null)"; then
    :
elif [ "$ARG" == "conf" ] && [ "$VAL" == "ptz_presets" ] && OUT="$($AVD_CONF get ptz_presets 2> /dev/null)"; then
    :
else
    reply_error
fi

printf "Content-type: application/json\r\n\r\n"
echo "$OUT"
