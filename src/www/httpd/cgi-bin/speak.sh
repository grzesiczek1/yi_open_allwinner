#!/bin/sh

# Text to speech (nanotts, PCM 16 kHz mono) played through talkd.
# ?lang=xx-XX and ?vol=N (multiplier, 0.0-5.0) or ?voldb=N (dB); the body is the text.

export PATH=/usr/bin:/usr/sbin:/bin:/sbin:/home/base/tools:/home/app/localbin:/home/base:/tmp/sd/yi-hack/bin:/tmp/sd/yi-hack/sbin:/tmp/sd/yi-hack/usr/bin:/tmp/sd/yi-hack/usr/sbin
export LD_LIBRARY_PATH=/lib:/usr/lib:/home/lib:/home/qigan/lib:/home/app/locallib:/tmp/sd:/tmp/sd/gdb:/tmp/sd/yi-hack/lib

YI_HACK_PREFIX="/tmp/sd/yi-hack"
TALKD_SOCKET="/tmp/talkd.sock"

. $YI_HACK_PREFIX/www/cgi-bin/validate.sh

if ! $(validateQueryString $QUERY_STRING); then
    printf "Content-type: application/json\r\n\r\n"
    printf "{\n"
    printf "\"%s\":\"%s\"\\n" "error" "true"
    printf "}"
    exit
fi

LANG="en-US"
VOL="1"
VOLDB="0"
IS_DB="0"

for I in 1 2
do
    PARAM="$(echo $QUERY_STRING | cut -d'&' -f$I | cut -d'=' -f1)"
    VALUE="$(echo $QUERY_STRING | cut -d'&' -f$I | cut -d'=' -f2)"

    if [ "$PARAM" == "lang" ] ; then
        LANG="$VALUE"
    elif [ "$PARAM" == "vol" ] ; then
        VOL="$VALUE"
        IS_DB="0"
    elif [ "$PARAM" == "voldb" ] ; then
        VOLDB="$VALUE"
        IS_DB="1"
    fi
done

if ! $(validateLang $LANG); then
    printf "{\n"
    printf "\"%s\":\"%s\",\\n" "error" "true"
    printf "\"%s\":\"%s\"\\n" "description" "Invalid language"
    printf "}"
    exit
fi
if ! $(validateNumber $VOL); then
    printf "{\n"
    printf "\"%s\":\"%s\",\\n" "error" "true"
    printf "\"%s\":\"%s\"\\n" "description" "Invalid volume"
    printf "}"
    exit
fi
if ! $(validateNumber $VOLDB); then
    printf "{\n"
    printf "\"%s\":\"%s\",\\n" "error" "true"
    printf "\"%s\":\"%s\"\\n" "description" "Invalid volume (dB)"
    printf "}"
    exit
fi

# gain of talkd in % (1-800) from the multiplier or the dB
if [ "$IS_DB" == "1" ]; then
    GAIN=$(awk -v d="$VOLDB" 'BEGIN { g = int(100 * exp(d / 20 * log(10)) + 0.5); print (g < 1 ? 1 : (g > 800 ? 800 : g)) }')
else
    GAIN=$(awk -v v="$VOL" 'BEGIN { g = int(100 * v + 0.5); print (g < 1 ? 1 : (g > 800 ? 800 : g)) }')
fi

read -r POST_DATA

printf "Content-type: application/json\r\n\r\n"

if [ -f /tmp/sd/yi-hack/bin/nanotts ] && [ -S $TALKD_SOCKET ]; then
    # straight to talkd, which mixes it with the other sounds; wait for the end
    echo "$POST_DATA" | /tmp/sd/yi-hack/bin/nanotts -l /tmp/sd/yi-hack/usr/share/pico/lang -v $LANG -c | \
        LD_LIBRARY_PATH=/lib:/usr/lib talkd -i "codec=pcm gain=$GAIN name=tts" > /dev/null 2>&1

    if [ $? -eq 0 ]; then
        printf "{\n"
        printf "\"%s\":\"%s\",\\n" "error" "false"
        printf "\"%s\":\"%s\"\\n" "description" "$POST_DATA"
        printf "}"
    else
        printf "{\n"
        printf "\"%s\":\"%s\",\\n" "error" "true"
        printf "\"%s\":\"%s\"\\n" "description" "Speaker busy"
        printf "}"
    fi
else
    if [ ! -f /tmp/sd/yi-hack/bin/nanotts ]; then
        printf "{\n"
        printf "\"%s\":\"%s\",\\n" "error" "true"
        printf "\"%s\":\"%s\"\\n" "description" "TTS engine not found"
        printf "}"
    elif [ ! -S $TALKD_SOCKET ]; then
        printf "{\n"
        printf "\"%s\":\"%s\",\\n" "error" "true"
        printf "\"%s\":\"%s\"\\n" "description" "Audio input disabled"
        printf "}"
    fi
fi
