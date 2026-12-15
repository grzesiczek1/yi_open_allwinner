#!/bin/sh

# Snapshot JPEG from our avd (avd -s, JPEG encoder of the video engine).
#   res=low|high|WxH   size (WxH up to 1920x1080)
#   watermark=yes|no   date and time: the OSD of avd (time, text or logo)
#   quality=1..99      JPEG quality (default snapshot.quality of system.json)
#   base64=yes|no      base64 output
#   file=NAME          save in /tmp/sd/record/NAME instead of sending it

YI_HACK_PREFIX="/tmp/sd/yi-hack"

. $YI_HACK_PREFIX/www/cgi-bin/validate.sh

if ! $(validateQueryString $QUERY_STRING); then
    printf "Content-type: application/json\r\n\r\n"
    printf "{\n"
    printf "\"%s\":\"%s\"\\n" "error" "true"
    printf "}"
    exit
fi

BASE64="no"
RES="high"
WATERMARK="no"
QUALITY=""
OUTPUT_FILE="none"

for I in 1 2 3 4 5
do
    CONF="$(echo $QUERY_STRING | cut -d'&' -f$I | cut -d'=' -f1)"
    VAL="$(echo $QUERY_STRING | cut -d'&' -f$I | cut -d'=' -f2)"

    if [ "$CONF" == "res" ] ; then
        if [ "$VAL" == "low" ] || [ "$VAL" == "high" ] ; then
            RES=$VAL
        elif echo "$VAL" | grep -qE '^[0-9]{2,4}x[0-9]{2,4}$' ; then
            RES=$VAL
        fi
    elif [ "$CONF" == "watermark" ] ; then
        if [ "$VAL" == "yes" ] || [ "$VAL" == "no" ] ; then
            WATERMARK=$VAL
        fi
    elif [ "$CONF" == "quality" ] ; then
        if echo "$VAL" | grep -qE '^[0-9]{1,2}$' && [ "$VAL" -ge 1 ] ; then
            QUALITY=$VAL
        fi
    elif [ "$CONF" == "base64" ] ; then
        if [ "$VAL" == "yes" ] || [ "$VAL" == "no" ] ; then
            BASE64=$VAL
        fi
    elif [ "$CONF" == "file" ] ; then
        OUTPUT_FILE=$VAL
    fi
done

REDIRECT=""
if $(validateBaseName $OUTPUT_FILE); then
    if [ "$OUTPUT_FILE" != "none" ] ; then
        OUTPUT_DIR=$(cd "$(dirname "/tmp/sd/record/$OUTPUT_FILE")"; pwd)
        OUTPUT_DIR=$(echo "$OUTPUT_DIR" | cut -c1-14)
        if [ "$OUTPUT_DIR" == "/tmp/sd/record" ]; then
            REDIRECT="yes"
        fi
    fi
fi

# JPEG in $1 from avd
grab()
{
    if [ "$WATERMARK" == "yes" ] ; then OSD=on ; else OSD=off ; fi
    LD_LIBRARY_PATH=/lib:/usr/lib $YI_HACK_PREFIX/bin/avd -s "$1" -r $RES -o $OSD ${QUALITY:+-q $QUALITY} 2>/dev/null
}

error()
{
    rm -f $TMP_FILE
    printf "Content-type: application/json\r\n\r\n"
    printf "{\n"
    printf "\"%s\":\"%s\"\\n" "error" "true"
    printf "}"
    exit
}

TMP_FILE=/tmp/snapshot.$$.jpg

if [ "$REDIRECT" == "yes" ] ; then
    if [ "$BASE64" == "no" ] ; then
        grab /tmp/sd/record/$OUTPUT_FILE || error
    elif [ "$BASE64" == "yes" ] ; then
        grab $TMP_FILE || error
        base64 $TMP_FILE > /tmp/sd/record/$OUTPUT_FILE
    fi
    rm -f $TMP_FILE
    printf "Content-type: application/json\r\n\r\n"
    printf "{\n"
    printf "\"%s\":\"%s\"\\n" "error" "false"
    printf "}"
else
    grab $TMP_FILE || error
    if [ "$BASE64" == "no" ] ; then
        printf "Content-type: image/jpeg\r\n\r\n"
        cat $TMP_FILE
    elif [ "$BASE64" == "yes" ] ; then
        printf "Content-type: image/jpeg;base64\r\n\r\n"
        base64 $TMP_FILE
    fi
    rm -f $TMP_FILE
fi
