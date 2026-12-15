#!/bin/sh
#
# ptz_presets.sh - the PTZ presets (web page, ONVIF, MQTT)
#
# The positions are those of dispatcher (ptz.preset_0..7 of system.json, "x,y";
# ipc_cmd -P adds the current position in the first free slot, -R deletes); the
# names are in the section ptz_presets of system.json (avd_conf.sh set
# ptz_presets). get_presets prints N=name,x,y for N = 0..7 (empty = no preset),
# as the old etc/ptz_presets.conf.
#
# Usage: ptz_presets.sh -a get_presets|go_preset|add_preset|del_preset|set_home_position
#                       [-n NUM|all] [-m NAME]

YI_HACK_PREFIX="/tmp/sd/yi-hack"
AVD_CONF=$YI_HACK_PREFIX/script/avd_conf.sh
export PATH="$PATH:$YI_HACK_PREFIX/bin"

# presets: N=name,x,y lines
presets()
{
    sh $AVD_CONF list ptz_presets
}

# first_free [NUM]: first slot without a position (NUM counted as free), 8 = none
first_free()
{
    presets | while IFS='=' read -r N V; do
        if [ -z "$V" ] || [ "$N" = "$1" ]; then
            echo "$N"
            break
        fi
    done | { read -r F; echo "${F:-8}"; }
}

# set_name NUM NAME: name of the preset NUM ("" deletes)
set_name()
{
    jq -cn --arg k "$1" --arg v "$2" '{($k): $v}' | sh $AVD_CONF set ptz_presets > /dev/null
}

# wait_saved NUM: dispatcher saves system.json within a second of a change
wait_saved()
{
    for T in 1 2 3; do
        presets | grep -q "^$1=..*" && return 0
        sleep 1
    done
    return 1
}

ACTION="none"
NUM=-1
NAME=""

while [ $# -gt 0 ]; do
    case $1 in
        -a|--action) ACTION="$2"; shift 2 ;;
        -n|--number) NUM="$2"; shift 2 ;;
        -m|--name) NAME="$2"; shift 2 ;;
        -*) echo "Unknown option $1"; exit 1 ;;
        *) shift ;;
    esac
done

case "$ACTION" in
    get_presets)
        presets ;;
    go_preset)
        case "$NUM" in
            [0-7]) ipc_cmd -p $NUM ;;
            *) echo "Preset number out of range" ;;
        esac ;;
    add_preset)
        # NUM given (ONVIF): that preset is replaced
        case "$NUM" in
            -1|[0-7]) ;;
            *) echo "Preset number out of range"; exit ;;
        esac
        POS=$(ipc_cmd -g)
        case "$POS" in
            *[0-9],*[0-9]*) ;;
            *) echo "Error getting PTZ position"; exit ;;
        esac
        if [ -n "$NAME" ] && presets | grep -v "^$NUM=" | grep -q "^[0-7]=$NAME,"; then
            echo "Preset already exists"
            exit
        fi
        F=$(first_free $NUM)
        if [ "$F" -gt 7 ]; then
            echo "No free preset available"
            exit
        fi
        if [ "$NUM" != "-1" ]; then
            ipc_cmd -R $NUM
            sleep 1
        fi
        ipc_cmd -P "${NAME:-preset}"
        set_name $F "$NAME"
        wait_saved $F ;;
    del_preset)
        if [ "$NUM" = "all" ]; then
            ipc_cmd -R all
            echo '{"0":"","1":"","2":"","3":"","4":"","5":"","6":"","7":""}' | sh $AVD_CONF set ptz_presets > /dev/null
        else
            case "$NUM" in
                [0-7]) ipc_cmd -R $NUM; set_name $NUM "" ;;
                *) echo "Preset number out of range" ;;
            esac
        fi ;;
    set_home_position)
        # ipc_cmd -H: preset 0 deleted and added again at the current position
        ipc_cmd -H
        set_name 0 Home
        wait_saved 0 ;;
    *)
        echo "Invalid action received" ;;
esac
