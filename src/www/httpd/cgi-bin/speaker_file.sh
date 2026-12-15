#!/bin/sh

# Play a file stored in FILE_PATH by name (body = the name) through talkd: WAV,
# PCM s16le 16 kHz mono, G.711 (.alaw, .ulaw) or AAC. ?voldb=N (dB).

export PATH=/usr/bin:/usr/sbin:/bin:/sbin:/home/base/tools:/home/app/localbin:/home/base:/tmp/sd/yi-hack/bin:/tmp/sd/yi-hack/sbin:/tmp/sd/yi-hack/usr/bin:/tmp/sd/yi-hack/usr/sbin
# libasound of the firmware for talkd
export LD_LIBRARY_PATH=/lib:/usr/lib

YI_HACK_PREFIX="/tmp/sd/yi-hack"
FILE_PATH="/tmp/sd/audio/"
TALKD_SOCKET="/tmp/talkd.sock"

. $YI_HACK_PREFIX/www/cgi-bin/validate.sh

if ! $(validateQueryString $QUERY_STRING); then
    printf "Content-type: application/json\r\n\r\n"
    printf "{\n"
    printf "\"%s\":\"%s\"\\n" "error" "true"
    printf "}"
    exit
fi

VOLDB="1"

for I in 1 2
do
    PARAM="$(echo $QUERY_STRING | cut -d'&' -f$I | cut -d'=' -f1)"
    VALUE="$(echo $QUERY_STRING | cut -d'&' -f$I | cut -d'=' -f2)"

    if [ "$PARAM" == "voldb" ] ; then
        VOLDB="$VALUE"
    fi
done

if ! $(validateNumber $VOLDB); then
    printf "{\n"
    printf "\"%s\":\"%s\",\\n" "error" "true"
    printf "\"%s\":\"%s\"\\n" "description" "Invalid volume"
    printf "}"
    exit
fi

# gain of talkd in % (1-800) from the dB
GAIN=$(awk -v d="$VOLDB" 'BEGIN { g = int(100 * exp(d / 20 * log(10)) + 0.5); print (g < 1 ? 1 : (g > 800 ? 800 : g)) }')

read -r POST_DATA

printf "Content-type: application/json\r\n\r\n"

if [ -f $FILE_PATH$POST_DATA ] && [ -S $TALKD_SOCKET ]; then
    # talkd reads the file and mixes it with the other sounds; wait for the end
    talkd -f $FILE_PATH$POST_DATA -g $GAIN > /dev/null 2>&1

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
    if [ ! -f $FILE_PATH$POST_DATA ]; then
        printf "{\n"
        printf "\"%s\":\"%s\",\\n" "error" "true"
        printf "\"%s\":\"%s\"\\n" "description" "File not found"
        printf "}"
    elif [ ! -S $TALKD_SOCKET ]; then
        printf "{\n"
        printf "\"%s\":\"%s\",\\n" "error" "true"
        printf "\"%s\":\"%s\"\\n" "description" "Audio input disabled"
        printf "}"
    fi
fi
