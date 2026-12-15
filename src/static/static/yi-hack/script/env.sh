#!/bin/sh


YI_HACK_PREFIX="/tmp/sd/yi-hack"

export PATH=/usr/bin:/usr/sbin:/bin:/sbin:/home/base/tools:/home/app/localbin:/home/base:/tmp/sd/yi-hack/bin:/tmp/sd/yi-hack/sbin:/tmp/sd/yi-hack/usr/bin:/tmp/sd/yi-hack/usr/sbin
export LD_LIBRARY_PATH=/lib:/usr/lib:/home/lib:/home/qigan/lib:/home/app/locallib:/tmp/sd:/tmp/sd/gdb:/tmp/sd/yi-hack/lib

. /tmp/sd/yi-hack/script/avd_get.sh
conf_load system


TZ_CONF=$(conf_get system timezone)

if [ ! -z "$TZ_CONF" ]; then
    export TZ=$TZ_CONF
fi
