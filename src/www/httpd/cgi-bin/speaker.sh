#!/bin/sh

# Play the audio in the body of the request (WAV or PCM s16le 16 kHz mono, also as a
# multipart upload) through talkd. ?vol=N (multiplier, 0.0-5.0) or ?voldb=N (dB).

export PATH=/usr/bin:/usr/sbin:/bin:/sbin:/home/base/tools:/home/app/localbin:/home/base:/tmp/sd/yi-hack/bin:/tmp/sd/yi-hack/sbin:/tmp/sd/yi-hack/usr/bin:/tmp/sd/yi-hack/usr/sbin
# libasound of the firmware for talkd
export LD_LIBRARY_PATH=/lib:/usr/lib

YI_HACK_PREFIX="/tmp/sd/yi-hack"
TALKD_SOCKET="/tmp/talkd.sock"

. $YI_HACK_PREFIX/www/cgi-bin/validate.sh

if ! $(validateQueryString $QUERY_STRING); then
    printf "Content-type: application/json\r\n\r\n"
    printf "{\n"
    printf "\"%s\":\"%s\",\\n" "error" "true"
    printf "\"%s\":\"%s\"\\n" "description" "Wrong parameter"
    printf "}"
    exit
fi

VOL="1"
VOLDB="0"
IS_DB="0"

PARAM="$(echo $QUERY_STRING | cut -d'&' -f1 | cut -d'=' -f1)"
VALUE="$(echo $QUERY_STRING | cut -d'&' -f1 | cut -d'=' -f2)"

if [ "$PARAM" == "vol" ] ; then
    VOL="$VALUE"

    if ! $(validateNumber $VOL); then
        printf "{\n"
        printf "\"%s\":\"%s\",\\n" "error" "true"
        printf "\"%s\":\"%s\"\\n" "description" "Invalid volume"
        printf "}"
        exit
    fi
    IS_DB=0
fi

if [ "$PARAM" == "voldb" ] ; then
    VOLDB="$VALUE"

    if ! $(validateNumber $VOLDB); then
        printf "{\n"
        printf "\"%s\":\"%s\",\\n" "error" "true"
        printf "\"%s\":\"%s\"\\n" "description" "Invalid volume (dB)"
        printf "}"
        exit
    fi
    IS_DB=1
fi

# gain of talkd in % (1-800) from the multiplier or the dB
if [ "$IS_DB" == "1" ]; then
    GAIN=$(awk -v d="$VOLDB" 'BEGIN { g = int(100 * exp(d / 20 * log(10)) + 0.5); print (g < 1 ? 1 : (g > 800 ? 800 : g)) }')
else
    GAIN=$(awk -v v="$VOL" 'BEGIN { g = int(100 * v + 0.5); print (g < 1 ? 1 : (g > 800 ? 800 : g)) }')
fi

printf "Content-type: application/json\r\n\r\n"

if [ ! -S $TALKD_SOCKET ]; then
    printf "{\n"
    printf "\"%s\":\"%s\",\\n" "error" "true"
    printf "\"%s\":\"%s\"\\n" "description" "Audio input is not available"
    printf "}"
    exit
fi

# The body is the audio or a multipart upload (the web page): keep only the file
body_to_file() {
    cat - > $1.tmp

    # multipart/form-data starts with the boundary line "--..."
    if [ "$(dd if=$1.tmp bs=2 count=1 2> /dev/null)" == "--" ]; then
        cat $1.tmp | sed '1,/Content-Type:/d' | tail -c +3 | tail -n +1 | sed '$ d' > $1
        LEN=$(ls -la $1 | awk '{print $5}')
        dd if=/dev/null of=$1 obs=$((LEN-2)) seek=1 2> /dev/null
        rm $1.tmp
    else
        mv $1.tmp $1
    fi
}

# Check if sd is mounted
mount | grep /tmp/sd > /dev/null
if [ $? -eq 0 ]; then
    # If yes, create temp file in /tmp/sd and don't wait for completion
    TMP_FILE="/tmp/sd/speaker.$$.pcm"
    body_to_file $TMP_FILE

    # talkd recognizes a WAV file (RIFF), otherwise PCM 16 kHz mono. The job doesn't
    # keep the output of the CGI: httpd answers at once.
    (talkd -f $TMP_FILE -g $GAIN; rm -f $TMP_FILE) > /dev/null 2>&1 &

    printf "{\n"
    printf "\"%s\":\"%s\",\\n" "error" "false"
    printf "\"%s\":\"%s\"\\n" "description" ""
    printf "}"
else
    # If not, create temp file in /tmp, wait for completion and remove the file
    # But limit the size to 512000 bytes = 16 seconds
    if [ -z "$CONTENT_LENGTH" ]; then
        CONTENT_LENGTH=0
    fi
    if [ "$CONTENT_LENGTH" -le "512000" ]; then
        TMP_FILE="/tmp/speaker.$$.pcm"
        body_to_file $TMP_FILE

        talkd -f $TMP_FILE -g $GAIN > /dev/null 2>&1
        rm -f $TMP_FILE

        printf "{\n"
        printf "\"%s\":\"%s\",\\n" "error" "false"
        printf "\"%s\":\"%s\"\\n" "description" ""
        printf "}"
    else
        printf "{\n"
        printf "\"%s\":\"%s\",\\n" "error" "true"
        printf "\"%s\":\"%s\"\\n" "description" "File is too big"
        printf "}"
    fi
fi
