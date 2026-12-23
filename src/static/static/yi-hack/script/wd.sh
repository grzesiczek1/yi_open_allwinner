#!/bin/sh

YI_HACK_PREFIX="/tmp/sd/yi-hack"
MODEL_SUFFIX=$(cat /tmp/sd/yi-hack/model_suffix)

START_STOP_SCRIPT=$YI_HACK_PREFIX/script/service.sh

#LOG_FILE="/tmp/sd/wd.log"
LOG_FILE="/dev/null"

COUNTER=0
COUNTER_LIMIT=10
INTERVAL=10
AVD_SEEN=no
DISPATCHER_SEEN=no
RECORD_SEEN=no
TALKD_SEEN=no
CPU_SAMPLED=no

# Give the services time to start. The wait is here and not in service.sh, so that
# "rtsp start" and "rtsp stop" see wd.sh during it too
sleep 30

. /tmp/sd/yi-hack/script/avd_get.sh
conf_load system rtsp


# Write a watchdog message to LOG_FILE and, when remote syslog is on, to syslog
log()
{
    echo "$(date +'%Y-%m-%d %H:%M:%S') - $1" >> $LOG_FILE
    if [ "$SYSLOG" == "yes" ]; then
        logger -t wd.sh "$1"
    fi
}

restart_rtsp()
{
    $START_STOP_SCRIPT rtsp start
}

# The WiFi and the Ethernet are watched by netwatch.sh (started by wifi_start.sh).

# The checks below run every 10 s, so they only use shell builtins and read
# /proc and /sys: a healthy loop starts no new process apart from sleep and
# the nc of the RTSP probe.
# Command substitution forks in ash even for functions, so results are
# returned in variables.

# read_switch_on -> CONF_VAL: "no" if the camera is switched off (camera.power
# false in system.json), otherwise "yes". system.json is read with builtins (it is
# written with one key per line by avd, dispatcher and avd_conf.sh); if it can't
# be read the camera is taken as on (the default of camera.power).
read_switch_on()
{
    CONF_VAL="yes"
    SECTION=""
    while read -r L; do
        case "$L" in
            '"camera": {') SECTION=camera ;;
            '}'*) SECTION="" ;;
            '"power": false'*) [ "$SECTION" == "camera" ] && CONF_VAL="no" && return 0 ;;
        esac
    done < $YI_HACK_PREFIX/etc/system.json
    return 0
}

# PID_<NAME> for the processes the watchdog looks after ("" = not running)
scan_processes()
{
    PID_RRTSPSERVER=""
    PID_H264GRABBER=""
    PID_GO2RTC=""
    PID_AVD=""
    PID_MQTTV4=""
    PID_DISPATCHER=""
    PID_RECORD=""
    PID_TALKD=""
    for P in /proc/[0-9]*; do
        { read -r C < $P/comm; } 2>/dev/null || continue
        case "$C" in
            rRTSPServer) PID_RRTSPSERVER=${P#/proc/} ;;
            h264grabber) PID_H264GRABBER=${P#/proc/} ;;
            go2rtc) PID_GO2RTC=${P#/proc/} ;;
            avd) PID_AVD=${P#/proc/} ;;
            mqttv4) PID_MQTTV4=${P#/proc/} ;;
            dispatcher) PID_DISPATCHER=${P#/proc/} ;;
            record) PID_RECORD=${P#/proc/} ;;
            talkd) PID_TALKD=${P#/proc/} ;;
        esac
    done
}

# LISTEN and SOCKET: listening and established TCP sockets on the RTSP port
count_rtsp_sockets()
{
    LISTEN=0
    SOCKET=0
    for F in /proc/net/tcp /proc/net/tcp6; do
        [ -r $F ] || continue
        while read -r SL LOCAL REMOTE STATE REST; do
            case "$LOCAL" in
                *:$RTSP_PORT_HEX)
                    case "$STATE" in
                        0A) LISTEN=$((LISTEN+1)) ;;
                        01) SOCKET=$((SOCKET+1)) ;;
                    esac
                    ;;
            esac
        done < $F
    done
}

# TICKS: CPU time (utime + stime) used so far by process $1, "" if it is gone
proc_ticks()
{
    TICKS=""
    { read -r X X X X X X X X X X X X X U S X < /proc/$1/stat; } 2>/dev/null && TICKS=$((U + S))
}

check_rtsp()
{
    read_switch_on
    if [[ "$CONF_VAL" == "yes" ]] ; then
        #  echo "$(date +'%Y-%m-%d %H:%M:%S') - Checking RTSP process..." >> $LOG_FILE
        count_rtsp_sockets
        # CPU: "" if rRTSPServer is not running, otherwise the CPU ticks it
        # used in 1 s (measured only when a client is connected, as before
        # with top -d 1)
        CPU=""
        if [ -n "$PID_RRTSPSERVER" ]; then
            CPU="-"
            if [ $SOCKET -gt 0 ]; then
                proc_ticks $PID_RRTSPSERVER
                T1=$TICKS
                sleep 1
                CPU_SAMPLED=yes
                proc_ticks $PID_RRTSPSERVER
                if [ -n "$T1" ] && [ -n "$TICKS" ]; then
                    CPU=$((TICKS - T1))
                else
                    CPU=""
                fi
            fi
        fi

        # One restart at most per loop: the first failing check restarts the server
        if [ $LISTEN -eq 0 ]; then
            log "Restarting rtsp process"
            killall -q rRTSPServer
            sleep 1
            restart_rtsp
            COUNTER=0
        elif [ "$CPU" == "" ]; then
            log "No running processes, restarting..."
            killall -q rRTSPServer
            sleep 1
            restart_rtsp
            COUNTER=0
        elif [ -z "$(printf "OPTIONS rtsp://127.0.0.1:$RTSP_PORT_NUMBER/ RTSP/1.0\r\nCSeq: 1\r\n\r\n" | $YI_HACK_PREFIX/usr/bin/nc -w 5 127.0.0.1 $RTSP_PORT_NUMBER 2>/dev/null)" ]; then
            log "RTSP not answering, restarting..."
            killall -q rRTSPServer
            sleep 1
            restart_rtsp
            COUNTER=0
        elif [ $SOCKET -gt 0 ]; then
            if [ "$CPU" == "0" ]; then
                COUNTER=$((COUNTER+1))
                log "Detected possible locked process ($COUNTER)"
                if [ $COUNTER -ge $COUNTER_LIMIT ]; then
                    log "Restarting rtsp process"
                    killall -q rRTSPServer
                    sleep 1
                    restart_rtsp
                    COUNTER=0
                fi
            else
                COUNTER=0
            fi
        fi
    else
        echo "Camera is swiched off no rtsp restart needed" >> $LOG_FILE
    fi
}

check_rtsp_go2rtc()
{
    read_switch_on
    if [[ "$CONF_VAL" == "yes" ]] ; then
        #  echo "$(date +'%Y-%m-%d %H:%M:%S') - Checking RTSP process..." >> $LOG_FILE
        count_rtsp_sockets
        CPU1=$PID_H264GRABBER
        CPU2=$PID_GO2RTC

        if [ $LISTEN -eq 0 ]; then
            log "Restarting rtsp process"
            killall -q go2rtc
            killall -q h264grabber
            sleep 1
            restart_rtsp
        elif [ "$CPU1" == "" ] || [ "$CPU2" == "" ]; then
            log "No running processes, restarting..."
            killall -q go2rtc
            killall -q h264grabber
            sleep 1
            restart_rtsp
            COUNTER=0
        fi
    else
        echo "Camera is switched off, rtsp restart not needed" >> $LOG_FILE
    fi
}

check_avd()
{
    #  echo "$(date +'%Y-%m-%d %H:%M:%S') - Checking avd process..." >> $LOG_FILE

    # Method 1: process name from /proc (see scan_processes)
    if [ -n "$PID_AVD" ]; then
        AVD_SEEN=yes
        # Reset failure counter on successful detection
        if [ -f /tmp/avd_fail_count ]; then
            rm -f /tmp/avd_fail_count 2>/dev/null
        fi
        return 0
    fi

    # Method 2: Extended ps as fallback (original method)
    PS_WW=`ps ww | grep avd | grep -v grep | grep -c ^`
    if [ $PS_WW -gt 0 ]; then
        # Reset failure counter on successful detection  
        rm -f /tmp/avd_fail_count 2>/dev/null
        return 0
    fi

    # Never seen since the start of the watchdog: avd does not work on this
    # camera, a reboot every few minutes would not help
    if [ "$AVD_SEEN" == "no" ]; then
        return 0
    fi

    # Failure handling with counter to prevent immediate reboots
    log "avd detection failed"

    # Read current failure count
    if [ -f /tmp/avd_fail_count ]; then
        FAIL_COUNT=$(cat /tmp/avd_fail_count)
    else
        FAIL_COUNT=0
    fi

    # Increment failure count
    FAIL_COUNT=$((FAIL_COUNT + 1))
    echo $FAIL_COUNT > /tmp/avd_fail_count

    log "avd failure count: $FAIL_COUNT/5"

    # Only reboot after 5 consecutive failures (~50 seconds with 10s interval)
    if [ $FAIL_COUNT -ge 5 ]; then
        log "avd failed 5 times consecutively, rebooting..."
        reboot
    fi
}

check_mqtt()
{
    #  echo "$(date +'%Y-%m-%d %H:%M:%S') - Checking mqttv4 process..." >> $LOG_FILE

    if [ -z "$PID_MQTTV4" ]; then
        log "check_mqtt failed, restart it!"
        $START_STOP_SCRIPT mqtt start
    fi
}

# Start daemon $1 again, at most once a minute: one that exits at once must not loop
respawn()
{
    read -r NOW X < /proc/uptime
    NOW=${NOW%.*}
    eval NEXT=\${NEXT_$1:-0}
    if [ $NOW -ge $NEXT ]; then
        eval NEXT_$1=$((NOW + 60))
        log "$1 is not running, restart it!"
        $START_STOP_SCRIPT $1 respawn
    fi
}

# dispatcher, record and talkd: started again if they were running and are gone.
# Never seen running: they do not work on this camera, leave them alone.
# "service.sh record stop" leaves /tmp/record.stopped, so that record stays stopped.
check_daemons()
{
    if [ -n "$PID_DISPATCHER" ]; then
        DISPATCHER_SEEN=yes
    elif [ "$DISPATCHER_SEEN" == "yes" ]; then
        respawn dispatcher
    fi

    if [ -n "$PID_RECORD" ]; then
        RECORD_SEEN=yes
    elif [ "$RECORD_SEEN" == "yes" ] && [ ! -f /tmp/record.stopped ]; then
        respawn record
    fi

    if [ -n "$PID_TALKD" ]; then
        TALKD_SEEN=yes
    elif [ "$TALKD_SEEN" == "yes" ]; then
        respawn talkd
    fi
}

if ! conf_true rtsp enable ; then
    exit
fi

case $(conf_get rtsp port) in
    ''|*[!0-9]*) RTSP_PORT=554 ;;
    *) RTSP_PORT=$(conf_get rtsp port) ;;
esac

if [ ! -z $RTSP_PORT ]; then
    RTSP_PORT_NUMBER=$RTSP_PORT
fi
# Local port as in /proc/net/tcp (4 hex digits, upper case)
RTSP_PORT_HEX=$(printf "%04X" $RTSP_PORT_NUMBER)

RTSP_ALT=$(conf_get rtsp alt)

# Remote syslog is on when system.sh started syslogd (SYSLOG_SERVER set)
SYSLOG=no
if [ ! -z "$(conf_get system syslog_server)" ] && [ -S /dev/log ]; then
    SYSLOG=yes
fi

log "Starting RTSP watchdog..."

while true
do
    scan_processes
    CPU_SAMPLED=no
    if [[ "$RTSP_ALT" == "standard" ]] ; then
        check_rtsp
    else
        check_rtsp_go2rtc
    fi
    check_avd
    check_mqtt
    check_daemons

    echo 1500 > /sys/class/net/eth0/mtu
    echo 1500 > /sys/class/net/wlan0/mtu

    if [ $COUNTER -eq 0 ]; then
        sleep $INTERVAL
    elif [ "$CPU_SAMPLED" != "yes" ]; then
        # Checking a possibly locked rRTSPServer: loop again soon, but not
        # without a pause. top used to take this time; the CPU sample takes
        # it while a client is connected, this covers the loops without one.
        sleep 1
    fi
done
