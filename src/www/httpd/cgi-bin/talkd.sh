#!/bin/sh

# Speaker through talkd, for the httpd of yi-hack (port 80, its authentication)
#
#   POST /cgi-bin/talkd.sh?action=play[&codec=auto|pcm|alaw|ulaw|aac|wav][&rate=N][&ch=N][&gain=N][&name=X]
#        [&prebuf=MS][&linger=MS]
#        body = audio (WAV, AAC, G.711, PCM s16le); answers when the body is received.
#        name=X (letters, digits, - and _): a piece sent while the stream X is
#        still playing continues it (the talk button of the live page); prebuf:
#        audio buffered before it plays, linger: wait for the next piece.
#   GET  /cgi-bin/talkd.sh?action=file&path=/path/file[&gain=N]     play a file of the camera
#   GET  /cgi-bin/talkd.sh?action=stop
#   GET  /cgi-bin/talkd.sh?action=volume[&set=N]
#   GET  /cgi-bin/talkd.sh?action=status
#
# The body goes straight from httpd (stdin) to the talkd socket: no temporary file.

export PATH=/usr/bin:/usr/sbin:/bin:/sbin:/tmp/sd/yi-hack/bin:/tmp/sd/yi-hack/sbin
# libasound of the firmware, not the modified one of yi-hack/lib
export LD_LIBRARY_PATH=/lib:/usr/lib

YI_HACK_PREFIX="/tmp/sd/yi-hack"
TALKD="${TALKD:-$YI_HACK_PREFIX/bin/talkd}"
[ -x "$TALKD" ] || TALKD=/tmp/sd/talkd/talkd

. $YI_HACK_PREFIX/www/cgi-bin/validate.sh

reply() {
    printf "Content-type: application/json\r\n\r\n"
    printf "%s\n" "$1"
}

error() {
    reply "{\"error\":true,\"description\":\"$1\"}"
    exit
}

# value of a query parameter, URL decoded
# (shell builtins only: the talk button of the live page calls play several
# times per second, every fork costs time on the cam)
param() {
    local IFS='&' kv v
    for kv in $QUERY_STRING; do
        case "$kv" in
            "$1="*)
                v="${kv#*=}"
                case "$v" in
                    *[%+]*) v=$(printf '%b' "$(echo "$v" | sed 's/+/ /g; s/%\([0-9A-Fa-f][0-9A-Fa-f]\)/\\x\1/g')");;
                esac
                printf '%s' "$v"
                return
                ;;
        esac
    done
}

number() {
    case "$1" in
        ''|*[!0-9]*) return 1;;
        *) return 0;;
    esac
}

if ! $(validateQueryString $QUERY_STRING); then
    error "Wrong parameter"
fi

ACTION=$(param action)
GAIN=$(param gain)
[ -z "$GAIN" ] && GAIN=100
number "$GAIN" || error "Invalid gain"

case "$ACTION" in
play)
    [ "$REQUEST_METHOD" = "POST" ] || error "Use POST with the audio in the body"
    CODEC=$(param codec)
    RATE=$(param rate)
    CH=$(param ch)
    NAME=$(param name)
    PREBUF=$(param prebuf)
    LINGER=$(param linger)
    [ -z "$PREBUF" ] || number "$PREBUF" || error "Invalid prebuf"
    [ -z "$LINGER" ] || number "$LINGER" || error "Invalid linger"
    case "$NAME" in
        *[!A-Za-z0-9_-]*) error "Invalid name";;
    esac
    case "$CODEC" in
        ''|auto|pcm|alaw|ulaw|aac|wav) ;;
        *) error "Invalid codec";;
    esac
    [ -z "$RATE" ] || number "$RATE" || error "Invalid rate"
    [ -z "$CH" ] || number "$CH" || error "Invalid channels"
    OPTS="codec=${CODEC:-auto} gain=$GAIN name=${NAME:-web}"
    [ -n "$RATE" ] && OPTS="$OPTS rate=$RATE"
    [ -n "$CH" ] && OPTS="$OPTS ch=$CH"
    [ -n "$PREBUF" ] && OPTS="$OPTS prebuf=$PREBUF"
    [ -n "$LINGER" ] && OPTS="$OPTS linger=$LINGER"
    OUT=$("$TALKD" -i "$OPTS" -n 2>&1)
    ;;
file)
    FILE=$(param path)
    [ -f "$FILE" ] || error "File not found"
    OUT=$("$TALKD" -f "$FILE" -g "$GAIN" -n 2>&1)
    ;;
stop)
    OUT=$("$TALKD" -s 2>&1)
    ;;
volume)
    SET=$(param set)
    if [ -n "$SET" ]; then
        number "$SET" || error "Invalid volume"
        OUT=$("$TALKD" -v "$SET" 2>&1)
    else
        OUT=$("$TALKD" -v 2>&1)
    fi
    ;;
status)
    OUT=$("$TALKD" -S 2>&1)
    case "$OUT" in
        OK\ \{*) reply "${OUT#OK }"; exit;;
    esac
    ;;
*)
    error "Unknown action"
    ;;
esac

case "$OUT" in
    OK*)
        V="${OUT%%
*}"                             # first line
        V="${V#OK}"
        V="${V# }"
        V="${V%% *}"
        if [ "$ACTION" = "volume" ]; then
            reply "{\"error\":false,\"volume\":$V}"
        elif [ -n "$V" ] && [ "$V" != "OK" ]; then
            reply "{\"error\":false,\"id\":$V}"
        else
            reply "{\"error\":false}"
        fi
        ;;
    *)
        error "$(echo "$OUT" | sed -n '1p' | sed 's/"/\x27/g')"
        ;;
esac
