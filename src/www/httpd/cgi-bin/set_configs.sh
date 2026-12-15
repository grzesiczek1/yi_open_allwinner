#!/bin/sh

# Save the settings of a page of the web interface (?page=system|camera|onvif|ptz|
# timelapse|mqtt|mqtt_advertise; POST: JSON object {"key": value} with the names of
# system.json, see etc/settings_keys.json). script/avd_conf.sh checks and converts
# every value, saves the valid ones and applies them (SIGHUP to avd, dispatcher and
# record for the keys applied at once, hostname). Reply: {"error": "false",
# "rejected": [keys not saved]}. The PTZ presets are changed by cgi-bin/preset.sh.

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
PAGE="$(echo $QUERY_STRING | cut -d'=' -f2)"
if [ "$ARG" != "page" ] || [ "$PAGE" == "ptz_presets" ]; then
    reply_error
fi

# one line: JSON.stringify of the page (newlines of the values as \n)
read -r POST_DATA
if ! OUT="$(printf '%s\n' "$POST_DATA" | $AVD_CONF set "$PAGE" 2> /dev/null)"; then
    reply_error
fi

printf "Content-type: application/json\r\n\r\n"
echo "$OUT" | jq -c '{error: "false"} + .'
