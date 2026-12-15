#!/bin/sh

# Force night mode with our avd: daynight.mode "night" in system.json, saved with
# avd_conf.sh, which makes avd reload it. Off goes back to the automatic day/night
# ("auto"). The mode is kept after a reboot, so "boot" has nothing to do.
#
# Usage: force_night.sh on|off|status|supported|boot

YI_HACK_PREFIX="/tmp/sd/yi-hack"
AVD_CONF="$YI_HACK_PREFIX/script/avd_conf.sh"

export PATH=$PATH:$YI_HACK_PREFIX/bin:$YI_HACK_PREFIX/usr/bin

state()
{
    if [ "$(sh $AVD_CONF page camera | jq -r '.["daynight.mode"]')" == "night" ]; then
        echo on
    else
        echo off
    fi
}

case "$1" in
    on)
        sh $AVD_CONF setkey daynight.mode night > /dev/null
        state
        ;;
    off)
        sh $AVD_CONF setkey daynight.mode auto > /dev/null
        state
        ;;
    status)
        state
        ;;
    supported)
        echo "yes"
        ;;
    boot)
        ;;
    *)
        echo "Usage: $0 on|off|status|supported|boot"
        exit 1
        ;;
esac
