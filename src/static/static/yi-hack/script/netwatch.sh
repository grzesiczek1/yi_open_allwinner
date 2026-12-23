#!/bin/sh
#
# netwatch.sh - watches the WiFi and the Ethernet and restarts them when needed
#
# Started by wifi_start.sh at boot; uses its commands (restart, ip, clear).
# Every 5 s it reads /sys/class/net and /proc/net/route, without starting
# processes; wpa_cli runs only while the WiFi has no carrier.
#
# WiFi (when the cable is not in use):
#   - wpa_supplicant not running: WiFi restarted
#   - not associated: WiFi restarted after 60 s, then after 120, 240, 300 s...
#     (the access point may be off: no reboot for this)
#   - associated again after a disconnection: address set again (DHCP or static)
#   - associated without an address: address set again after 30 and 120 s,
#     WiFi restarted after 240 s
#   - associated with an address but nothing received for 180 s: ping to the
#     gateway; after 3 failures with nothing received, WiFi restarted (then after
#     360, 720, 1440 s... while it doesn't help)
#   - wlan0 gone (USB module lost) for 30 s: reboot. Only if wlan0 was there
#     before, so a camera without WiFi driver does not reboot in a loop
# Ethernet (only if eth0 exists):
#   - link up: address on eth0; once eth0 has it, the address of wlan0 is
#     removed (one default route) and the WiFi is not watched
#   - link up without address for 60 s: address set again
#   - link down: address of eth0 removed, address of wlan0 set again
#
# Log: /tmp/netwatch.log (moved to /tmp/netwatch.log.1 every 500 lines);
# reboots also in /tmp/sd/netwatch_reboot.log

# NW_* only for tests (fake /sys, /proc and commands)
WIFI_START=${NW_WIFI_START:-"sh /tmp/sd/yi-hack/script/wifi_start.sh"}
CTRL=/var/run/wpa_supplicant
WPA_CLI=${NW_WPA_CLI:-/home/base/tools/wpa_cli}
WPA_CONF=${NW_WPA_CONF:-/tmp/wpa_supplicant.conf}
NET=${NW_NET:-/sys/class/net}
ROUTE=${NW_ROUTE:-/proc/net/route}
PROC=${NW_PROC:-/proc}
REBOOT=${NW_REBOOT:-reboot}
LOG=${NW_LOG:-/tmp/netwatch.log}
REBOOT_LOG=${NW_REBOOT_LOG:-/tmp/sd/netwatch_reboot.log}
TICK=${NW_TICK:-5}

PING=${NW_PING:-ping}

LOG_LINES=0

log() {
    { read -r UP REST < /proc/uptime; } 2>/dev/null
    echo "[$UP] $*" >> $LOG
    LOG_LINES=$((LOG_LINES + 1))
    if [ $LOG_LINES -ge 500 ]; then
        mv -f $LOG $LOG.1
        LOG_LINES=0
    fi
}

# VAL: first line of file $1, "" if it can't be read (interface down or gone)
read_val() {
    VAL=""
    { read -r VAL < $1; } 2>/dev/null
}

# HAS_ROUTE: 1 if /proc/net/route has a route on $1 (the interface has an address)
has_route() {
    HAS_ROUTE=0
    while read -r RIF REST; do
        if [ "$RIF" = "$1" ]; then
            HAS_ROUTE=1
            return 0
        fi
    done < $ROUTE
}

# WPA_UP: 1 if a process named wpa_supplicant exists
wpa_running() {
    WPA_UP=0
    for P in $PROC/[0-9]*; do
        { read -r C < $P/comm; } 2>/dev/null || continue
        if [ "$C" = "wpa_supplicant" ]; then
            WPA_UP=1
            return 0
        fi
    done
}

# ASSOC: 1 if wlan0 is associated (carrier, or wpa_cli says COMPLETED: some
# drivers do not report the carrier); wpa_cli is killed if it hangs
wifi_assoc() {
    ASSOC=0
    read_val $NET/wlan0/carrier
    if [ "$VAL" = "1" ]; then
        ASSOC=1
        return 0
    fi
    [ -x $WPA_CLI ] || return 0
    (sleep 3 && killall -9 wpa_cli 2>/dev/null) &
    KILLER=$!
    case "$($WPA_CLI -p $CTRL -i wlan0 status 2>/dev/null)" in
        *wpa_state=COMPLETED*) ASSOC=1 ;;
    esac
    kill $KILLER 2>/dev/null
    wait $KILLER 2>/dev/null
}

wifi_restart() {
    log "WiFi restart ($1)"
    $WIFI_START restart > /dev/null 2>&1
    T_NOASSOC=0
    T_NOIP=0
    WAS_ASSOC=1
    RX_LAST=""
}

# RX_DEAD: 1 if wlan0 has received nothing for RX_LIMIT s and the gateway did not
# answer 3 pings, one per check. A quiet network is not a fault: also the ARP reply of
# a gateway that ignores ping moves rx_packets, but it can come 5 s after the ping
check_rx()
{
    RX_DEAD=0
    # The previous loop did not get here (link down, no address, Ethernet): start again
    [ $RX_PREV -eq 0 ] && RX_LAST=""
    RX_NOW=1
    read_val $NET/wlan0/statistics/rx_packets
    # 0: this driver does not count
    if [ -z "$VAL" ] || [ "$VAL" = "0" ] || [ "$VAL" != "$RX_LAST" ]; then
        [ -n "$RX_LAST" ] && [ -n "$VAL" ] && RX_LIMIT=180
        RX_LAST=$VAL
        T_NORX=0
        RX_FAILED=0
        return 0
    fi
    T_NORX=$((T_NORX + TICK))
    [ $T_NORX -ge $RX_LIMIT ] || return 0
    find_gw
    if [ -n "$GW" ]; then
        # another gateway: the pings to the old one do not count
        [ "$GW" = "$RX_GW" ] || RX_FAILED=0
        RX_GW=$GW
        if [ $RX_FAILED -ge 3 ]; then
            RX_DEAD=1
            return 0
        fi
        case "$($PING -q -c 1 -W 2 $GW 2>/dev/null)" in
            *" 0 packets received"*)
                RX_FAILED=$((RX_FAILED + 1))
                return 0
                ;;
        esac
    fi
    # Answered, or the ping could not be sent: no reason to restart
    T_NORX=0
    RX_FAILED=0
}

# GW: default gateway on wlan0, "" if none (little endian hex in /proc/net/route)
find_gw() {
    GW=""
    while read -r RIF DEST GWHEX REST; do
        if [ "$RIF" = "wlan0" ] && [ "$DEST" = "00000000" ] && [ "$GWHEX" != "00000000" ]; then
            A=${GWHEX%??????}
            B=${GWHEX#??}; B=${B%????}
            C=${GWHEX#????}; C=${C%??}
            D=${GWHEX#??????}
            GW=$((0x$D)).$((0x$C)).$((0x$B)).$((0x$A))
            return 0
        fi
    done < $ROUTE
}

# --- state ---
SEEN_WLAN=0        # wlan0 seen at least once
T_NOWLAN=0         # s without wlan0
T_NOASSOC=0        # s without association
WAIT_ASSOC=60      # s without association before a restart (doubles up to 300)
WAS_ASSOC=1        # associated at the previous check (1 at start: no "associated again")
T_NOIP=0           # s associated without address
T_NORX=0           # s with an address and nothing received
RX_LAST=""         # rx_packets of wlan0 at the previous check
RX_NOW=0           # check_rx ran in this loop, RX_PREV: in the previous one
RX_FAILED=0        # pings without answer
RX_GW=""           # gateway of the last ping
RX_LIMIT=180       # s without reception before a restart (doubles up to 1440)
ETH=0              # eth0 exists
ETH_LINK=0         # eth0 link up at the previous check
ETH_IP=0           # eth0 has an address
T_ETH_NOIP=0       # s with link up and no address

if [ -d $NET/eth0 ]; then
    ETH=1
    # the carrier can only be read with the interface up
    ifconfig eth0 up 2>/dev/null
fi

log "started (eth0: $ETH)"

while true; do
    sleep $TICK
    RX_PREV=$RX_NOW
    RX_NOW=0

    # --- Ethernet ---
    ETH_IP=0
    if [ $ETH -eq 1 ]; then
        read_val $NET/eth0/carrier
        if [ "$VAL" = "1" ]; then
            if [ $ETH_LINK -eq 0 ]; then
                log "eth0: link up"
                ETH_LINK=1
                T_ETH_NOIP=0
                $WIFI_START ip eth0 > /dev/null 2>&1
            fi
            has_route eth0
            if [ $HAS_ROUTE -eq 1 ]; then
                ETH_IP=1
                T_ETH_NOIP=0
                has_route wlan0
                if [ $HAS_ROUTE -eq 1 ]; then
                    log "eth0 has an address: WiFi address removed"
                    $WIFI_START clear wlan0 > /dev/null 2>&1
                fi
            else
                T_ETH_NOIP=$((T_ETH_NOIP + TICK))
                if [ $T_ETH_NOIP -ge 60 ]; then
                    log "eth0: no address after ${T_ETH_NOIP}s, again"
                    $WIFI_START ip eth0 > /dev/null 2>&1
                    T_ETH_NOIP=0
                fi
            fi
        elif [ $ETH_LINK -eq 1 ]; then
            log "eth0: link down"
            ETH_LINK=0
            $WIFI_START clear eth0 > /dev/null 2>&1
            if [ -d $NET/wlan0 ]; then
                $WIFI_START ip wlan0 > /dev/null 2>&1
                T_NOIP=0
            fi
        fi
    fi
    # on the cable: the WiFi is not watched
    [ $ETH_IP -eq 1 ] && continue

    # --- WiFi ---
    if [ ! -d $NET/wlan0 ]; then
        [ $SEEN_WLAN -eq 1 ] || continue
        T_NOWLAN=$((T_NOWLAN + TICK))
        log "no wlan0 for ${T_NOWLAN}s"
        if [ $T_NOWLAN -ge 30 ]; then
            log "wlan0 gone: reboot"
            echo "$(date) - netwatch: wlan0 gone, reboot" >> $REBOOT_LOG
            sync
            $REBOOT
        fi
        continue
    fi
    SEEN_WLAN=1
    T_NOWLAN=0

    # no WiFi configuration (wifi_start.sh found none): nothing to watch
    [ -s $WPA_CONF ] || continue

    wpa_running
    if [ $WPA_UP -eq 0 ]; then
        wifi_restart "wpa_supplicant not running"
        continue
    fi

    wifi_assoc
    if [ $ASSOC -eq 0 ]; then
        if [ $WAS_ASSOC -eq 1 ]; then
            log "WiFi: not associated"
        fi
        WAS_ASSOC=0
        T_NOIP=0
        T_NOASSOC=$((T_NOASSOC + TICK))
        if [ $T_NOASSOC -ge $WAIT_ASSOC ]; then
            wifi_restart "not associated for ${T_NOASSOC}s"
            WAIT_ASSOC=$((WAIT_ASSOC * 2))
            [ $WAIT_ASSOC -gt 300 ] && WAIT_ASSOC=300
        fi
        continue
    fi

    if [ $WAS_ASSOC -eq 0 ]; then
        # possibly another access point or network: new lease
        log "WiFi: associated again, address set again"
        $WIFI_START ip wlan0 > /dev/null 2>&1
        WAS_ASSOC=1
        T_NOIP=0
    fi
    T_NOASSOC=0
    WAIT_ASSOC=60

    has_route wlan0
    if [ $HAS_ROUTE -eq 1 ]; then
        if [ $T_NOIP -gt 0 ]; then
            log "WiFi: address after ${T_NOIP}s"
        fi
        T_NOIP=0
        check_rx
        if [ $RX_DEAD -eq 1 ]; then
            wifi_restart "nothing received for ${T_NORX}s"
            RX_LIMIT=$((RX_LIMIT * 2))
            [ $RX_LIMIT -gt 1440 ] && RX_LIMIT=1440
        fi
        continue
    fi
    T_NOIP=$((T_NOIP + TICK))
    if [ $T_NOIP -eq 30 ] || [ $T_NOIP -eq 120 ]; then
        log "WiFi: associated without address for ${T_NOIP}s, address set again"
        $WIFI_START ip wlan0 > /dev/null 2>&1
    elif [ $T_NOIP -ge 240 ]; then
        wifi_restart "associated without address for ${T_NOIP}s"
    fi
done
