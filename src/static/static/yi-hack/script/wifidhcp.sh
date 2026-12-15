killall udhcpc
HN="yi-hack"
YI_HACK_PREFIX="/tmp/sd/yi-hack"

. /tmp/sd/yi-hack/script/avd_get.sh
conf_load network

if [ "$(conf_get network wifi_powersave)" = "false" ] ; then
    iwconfig wlan0 power off > /dev/null 2>&1
fi

STATIC_IP=$(conf_get network static_ip)
STATIC_MASK=$(conf_get network static_mask)
STATIC_GW=$(conf_get network static_gw)
STATIC_DNS1=$(conf_get network static_dns1)
STATIC_DNS2=$(conf_get network static_dns2)

if [ -z $STATIC_IP ] || [ -z $STATIC_MASK ]; then
    if [ -f /tmp/sd/yi-hack/etc/hostname ]; then
        HN=$(cat /tmp/sd/yi-hack/etc/hostname)
    fi
    if [ -f /backup/tools/default.script ]; then
        udhcpc -i wlan0 -b -s /backup/tools/default.script -x hostname:$HN
    elif [ -f /home/app/script/default.script ]; then
        udhcpc -i wlan0 -b -s /home/app/script/default.script -x hostname:$HN
    fi
else
    ifconfig wlan0 $STATIC_IP netmask $STATIC_MASK
    if [ ! -z $STATIC_GW ]; then
        route add -net 0.0.0.0 gw $STATIC_GW
    fi
    if [ ! -z $STATIC_DNS1 ] || [ ! -z $STATIC_DNS2 ]; then
        rm /tmp/resolv.conf
        touch /tmp/resolv.conf
        if [ ! -z $STATIC_DNS1 ]; then
            echo "nameserver $STATIC_DNS1" >> /tmp/resolv.conf
        fi
        if [ ! -z $STATIC_DNS2 ]; then
            echo "nameserver $STATIC_DNS2" >> /tmp/resolv.conf
        fi
    fi
fi
