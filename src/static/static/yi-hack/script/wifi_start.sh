#!/bin/sh
#
# wifi_start.sh - starts the WiFi of the Yi Allwinner v2 cameras
#
# Configuration, the first one found:
#   1. /tmp/sd/yi-hack/etc/wpa_supplicant.conf   a standard wpa_supplicant file
#      (several networks, other security); ctrl_interface is added if missing
#   2. SSID and key in mtdblock6 or mtdblock7 (offsets 28 and 92, 64 bytes each),
#      the source of dispatcher, also written by the WiFi page of yi-hack
#      (configure_wifi.sh); only read here
#   3. /backup/wpa_supplicant.conf, the last configuration saved by Yi
#
# Address: the static IP of the "network" section of system.json, or DHCP with
# udhcpc in the background (it keeps trying and renews the lease; one per
# interface, pid in /var/run/udhcpc.<interface>.pid); hostname from etc/hostname.
#
# Usage:
#   wifi_start.sh               boot: starts the WiFi (nothing if wpa_supplicant is
#                               already running), then netwatch.sh, which watches
#                               the WiFi and the Ethernet and uses the commands below
#   wifi_start.sh restart       stops wpa_supplicant and the DHCP of wlan0, starts again
#   wifi_start.sh ip IFACE      sets the address of IFACE again (wlan0 or eth0)
#   wifi_start.sh clear IFACE   removes the address of IFACE and stops its DHCP
#
# Log without credentials: /tmp/wifi_start.log
#
# Install: /tmp/sd/yi-hack/script/wifi_start.sh, called by /tmp/sd/lower_half_init.sh
# after the WiFi driver is loaded:   sh /tmp/sd/yi-hack/script/wifi_start.sh

IFACE=wlan0
CONF=/tmp/wpa_supplicant.conf
CTRL=/var/run/wpa_supplicant
USER_CONF=/tmp/sd/yi-hack/etc/wpa_supplicant.conf
YI_CONF=/backup/wpa_supplicant.conf
MTD6=/dev/mtdblock6
MTD7=/dev/mtdblock7
MTD=/dev/mtdblock7
WPA_CLI=/home/base/tools/wpa_cli
LOG=/tmp/wifi_start.log
ASSOC_WAIT=30
NETWATCH=/tmp/sd/yi-hack/script/netwatch.sh

log() {
    # uptime: at boot the clock is not set yet (NTP starts later)
    echo "[$(cut -d' ' -f1 /proc/uptime)] $*" >> $LOG
    echo "wifi_start: $*"
}

running() {
    ps | grep -v grep | grep -q "$1"
}

# stop_dhcp IF: stops the udhcpc of IF
stop_dhcp() {
    PIDF=/var/run/udhcpc.$1.pid
    if [ -s $PIDF ]; then
        kill $(cat $PIDF) 2>/dev/null
        rm -f $PIDF
    fi
}

# ip_setup IF: power save off if asked (wlan0), then the static IP or DHCP
ip_setup() {
    IF=$1
    . /tmp/sd/yi-hack/script/avd_get.sh
    conf_load network

    if [ "$IF" = "wlan0" ] && [ "$(conf_get network wifi_powersave)" = "false" ]; then
        iwconfig $IF power off > /dev/null 2>&1
    fi

    STATIC_IP=$(conf_get network static_ip)
    STATIC_MASK=$(conf_get network static_mask)
    STATIC_GW=$(conf_get network static_gw)
    STATIC_DNS1=$(conf_get network static_dns1)
    STATIC_DNS2=$(conf_get network static_dns2)

    stop_dhcp $IF
    if [ -z "$STATIC_IP" ] || [ -z "$STATIC_MASK" ]; then
        HN=yi-hack
        if [ -f /tmp/sd/yi-hack/etc/hostname ]; then
            HN=$(cat /tmp/sd/yi-hack/etc/hostname)
        fi
        if [ -f /backup/tools/default.script ]; then
            SCRIPT=/backup/tools/default.script
        else
            SCRIPT=/home/app/script/default.script
        fi
        if [ -f $SCRIPT ]; then
            udhcpc -i $IF -b -p /var/run/udhcpc.$IF.pid -s $SCRIPT -x hostname:"$HN"
            log "$IF: DHCP (hostname $HN)"
        else
            log "$IF: no udhcpc script (default.script), no address"
        fi
    else
        ifconfig $IF "$STATIC_IP" netmask "$STATIC_MASK"
        if [ -n "$STATIC_GW" ]; then
            route add default gw "$STATIC_GW" dev $IF
        fi
        if [ -n "$STATIC_DNS1" ] || [ -n "$STATIC_DNS2" ]; then
            rm -f /tmp/resolv.conf
            touch /tmp/resolv.conf
            [ -n "$STATIC_DNS1" ] && echo "nameserver $STATIC_DNS1" >> /tmp/resolv.conf
            [ -n "$STATIC_DNS2" ] && echo "nameserver $STATIC_DNS2" >> /tmp/resolv.conf
        fi
        log "$IF: static IP $STATIC_IP"
    fi
}

# ip_clear IF: no DHCP and no address on IF (the routes of IF go with it)
ip_clear() {
    stop_dhcp $1
    ifconfig $1 0.0.0.0 2>/dev/null
    log "$1: address removed"
}

# wifi_up: configuration, wpa_supplicant, association, address
wifi_up() {
    if [ "$(cat /proc/mtd | grep mtd6 | grep conf | grep -c ^)" == "1" ]; then
        # Allwinner
        MTD=$MTD6
    else
        # Allwinner-v2
        MTD=$MTD7
    fi
    # the driver is loaded by lower_half_init.sh: wait for the interface
    i=0
    while [ ! -d /sys/class/net/$IFACE ] && [ $i -lt 20 ]; do
        sleep 1
        i=$((i + 1))
    done
    if [ ! -d /sys/class/net/$IFACE ]; then
        log "no $IFACE (WiFi driver not loaded?)"
        return 1
    fi

    # configuration: readable by root only, it holds the key
    umask 077
    rm -f $CONF
    if [ -s $USER_CONF ]; then
        if ! grep -q "^ctrl_interface=" $USER_CONF; then
            echo "ctrl_interface=$CTRL" > $CONF
        fi
        cat $USER_CONF >> $CONF
        log "configuration: $USER_CONF"
    else
        SSID=$(dd bs=1 skip=28 count=64 if=$MTD 2>/dev/null | tr -d '\0')
        KEY=$(dd bs=1 skip=92 count=64 if=$MTD 2>/dev/null | tr -d '\0')
        if [ -n "$SSID" ]; then
            {
                echo "ctrl_interface=$CTRL"
                echo "ap_scan=1"
                echo "network={"
                echo "ssid=\"$SSID\""
                echo "scan_ssid=1"
                if [ -n "$KEY" ]; then
                    echo "key_mgmt=WPA-PSK"
                    echo "psk=\"$KEY\""
                else
                    echo "key_mgmt=NONE"
                fi
                echo "}"
            } > $CONF
            log "configuration: $MTD (network of the Yi configuration)"
        elif [ -s $YI_CONF ]; then
            cp $YI_CONF $CONF
            log "configuration: $YI_CONF"
        else
            log "no WiFi configuration (put a wpa_supplicant.conf in /tmp/sd/yi-hack/etc/)"
            return 1
        fi
    fi
    SSID=
    KEY=
    chmod 600 $CONF
    umask 022

    # the Yi scripts: interface up + wpa_supplicant (nl80211, $CTRL); the y20ga
    # has no /backup: its copy is in /home/app/script
    if [ -f /backup/tools/wificonnect.sh ]; then
        sh /backup/tools/wificonnect.sh
    else
        sh /home/app/script/wificonnect.sh
    fi

    # wait for the association
    i=0
    while [ $i -lt $ASSOC_WAIT ]; do
        if $WPA_CLI -p $CTRL -i $IFACE status 2>/dev/null | grep -q "wpa_state=COMPLETED"; then
            break
        fi
        sleep 1
        i=$((i + 1))
    done
    if [ $i -lt $ASSOC_WAIT ]; then
        log "associated after ${i}s"
    else
        log "not associated after ${ASSOC_WAIT}s, wpa_supplicant keeps trying"
    fi

    ip_setup $IFACE
    sleep 3
    log "address: $(ifconfig $IFACE | sed -n 's/.*inet addr:\([0-9.]*\).*/\1/p')"
}

# wifi_down: no DHCP, no wpa_supplicant, no address on wlan0
wifi_down() {
    stop_dhcp $IFACE
    killall wpa_supplicant 2>/dev/null
    i=0
    while running wpa_supplicant && [ $i -lt 5 ]; do
        sleep 1
        i=$((i + 1))
    done
    running wpa_supplicant && killall -9 wpa_supplicant 2>/dev/null
    rm -f $CTRL/$IFACE
    ifconfig $IFACE 0.0.0.0 2>/dev/null
}

case "$1" in
    "")
        if running wpa_supplicant; then
            log "wpa_supplicant already running, WiFi not started"
        else
            wifi_up
        fi
        if [ -f $NETWATCH ] && ! running netwatch.sh; then
            sh $NETWATCH > /dev/null 2>&1 &
            log "netwatch.sh started"
        fi
        ;;
    restart)
        log "WiFi restart"
        wifi_down
        wifi_up
        ;;
    ip)
        [ -n "$2" ] && ip_setup $2
        ;;
    clear)
        [ -n "$2" ] && ip_clear $2
        ;;
    *)
        echo "usage: $0 [restart | ip IFACE | clear IFACE]" >&2
        exit 1
        ;;
esac
exit 0
