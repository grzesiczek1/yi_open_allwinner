#!/bin/sh


YI_PREFIX="/home/app"
YI_HACK_PREFIX="/tmp/sd/yi-hack"
YI_HACK_UPGRADE_PATH="/tmp/sd/.fw_upgrade"
START_STOP_SCRIPT=$YI_HACK_PREFIX/script/service.sh

YI_HACK_VER=$(cat /tmp/sd/yi-hack/version)
MODEL_SUFFIX=$(cat /tmp/sd/yi-hack/model_suffix)

HOMEVER=$(cat /home/homever)
HV=${HOMEVER:0:2}
if [ "${HV:1:1}" == "." ]; then
    HV=${HV:0:1}
fi

. /tmp/sd/yi-hack/script/avd_get.sh
conf_load system network_services onvif ftp_client rtsp timelapse


log()
{
    if [ "$SYSLOG" == "yes" ]; then
        logger -t system.sh "$1"
    fi
    if [ "$DEBUG_LOG" == "true" ]; then
        echo $1 >> /tmp/sd/hack_debug.log

        if [ "$2" == "1" ]; then
            echo "" >> /tmp/sd/hack_debug.log
            ps >> /tmp/sd/hack_debug.log
            echo "" >> /tmp/sd/hack_debug.log
            free >> /tmp/sd/hack_debug.log
            echo "" >> /tmp/sd/hack_debug.log
        fi
    fi
}

DEBUG_LOG=$(conf_get system debug_log)
rm -f /tmp/sd/hack_debug.log

log "Starting system.sh"

export PATH=/usr/bin:/usr/sbin:/bin:/sbin:/home/base/tools:/home/app/localbin:/home/base:/tmp/sd/yi-hack/bin:/tmp/sd/yi-hack/sbin:/tmp/sd/yi-hack/usr/bin:/tmp/sd/yi-hack/usr/sbin
export LD_LIBRARY_PATH=/lib:/usr/lib:/home/lib:/home/qigan/lib:/home/app/locallib:/tmp/sd:/tmp/sd/gdb:/tmp/sd/yi-hack/lib

ulimit -s 1024

if [ -d /sys/class/net/eth0/ ]; then
    echo 1500 > /sys/class/net/eth0/mtu
fi
if [ -d /sys/class/net/wlan0/ ]; then
    echo 1500 > /sys/class/net/wlan0/mtu
fi

if conf_true system kernel_tuning ; then
    sysctl -w vm.oom_dump_tasks=0
    sysctl -w vm.vfs_cache_pressure=100
    sysctl -w kernel.randomize_va_space=0
    echo 0 > /sys/block/mmcblk0/queue/iostats
    echo 4 > /sys/block/mmcblk0/queue/iosched/quantum
    echo 80 > /sys/block/mmcblk0/queue/iosched/fifo_expire_sync
    echo 330 > /sys/block/mmcblk0/queue/iosched/fifo_expire_async
    echo 12582912 > /sys/block/mmcblk0/queue/iosched/back_seek_max
    echo 1 > /sys/block/mmcblk0/queue/iosched/back_seek_penalty
    echo 60 > /sys/block/mmcblk0/queue/iosched/slice_sync
    echo 50 > /sys/block/mmcblk0/queue/iosched/slice_async
    echo 2 > /sys/block/mmcblk0/queue/iosched/slice_async_rq
    echo 0 > /sys/block/mmcblk0/queue/iosched/slice_idle
    echo 0 > /sys/block/mmcblk0/queue/iosched/group_idle
    echo 1 > /sys/block/mmcblk0/queue/iosched/low_latency
    echo 300 > /sys/block/mmcblk0/queue/iosched/target_latency
    mount -o remount,noatime /tmp/sd
fi

# Remove core files, if any
rm -f $YI_HACK_PREFIX/bin/core
rm -f $YI_HACK_PREFIX/script/core
rm -f $YI_HACK_PREFIX/www/core
rm -f $YI_HACK_PREFIX/www/cgi-bin/core
rm -f $YI_HACK_PREFIX/core

touch /tmp/httpd.conf

if [ -f $YI_HACK_UPGRADE_PATH/yi-hack/fw_upgrade_in_progress ]; then
    log "Upgrade in progress"
    echo "#!/bin/sh" > /tmp/fw_upgrade_2p.sh
    echo "# Complete fw upgrade and restore configuration" >> /tmp/fw_upgrade_2p.sh
    echo "sleep 1" >> /tmp/fw_upgrade_2p.sh
    echo "NAME=$(cat $YI_HACK_PREFIX/name)" >> /tmp/fw_upgrade_2p.sh
    echo "if [ \"$NAME\" != \"yi_open_allwinner\" ]; then" >> /tmp/fw_upgrade_2p.sh
    echo "    rm -rf $YI_HACK_PREFIX.bak" >> /tmp/fw_upgrade_2p.sh
    echo "    mv $YI_HACK_PREFIX $YI_HACK_PREFIX.bak" >> /tmp/fw_upgrade_2p.sh
    echo "    rm -f /tmp/sd/lower_half_init.sh.bak" >> /tmp/fw_upgrade_2p.sh
    echo "    mv /tmp/sd/lower_half_init.sh lower_half_init.sh.bak" >> /tmp/fw_upgrade_2p.sh
    echo "fi" >> /tmp/fw_upgrade_2p.sh
    echo "cd $YI_HACK_UPGRADE_PATH" >> /tmp/fw_upgrade_2p.sh
    echo "cp -rf * .." >> /tmp/fw_upgrade_2p.sh
    echo "cd .." >> /tmp/fw_upgrade_2p.sh
    echo "rm -rf $YI_HACK_UPGRADE_PATH" >> /tmp/fw_upgrade_2p.sh
    echo "rm $YI_HACK_PREFIX/fw_upgrade_in_progress" >> /tmp/fw_upgrade_2p.sh
    echo "sync" >> /tmp/fw_upgrade_2p.sh
    echo "sync" >> /tmp/fw_upgrade_2p.sh
    echo "sync" >> /tmp/fw_upgrade_2p.sh
    echo "reboot" >> /tmp/fw_upgrade_2p.sh
    sh /tmp/fw_upgrade_2p.sh
    exit
fi

# All the settings are in etc/system.json: the defaults missing there (first
# start, new yi-hack options) are added;
# then the settings are read again (conf_load, avd_get.sh)
$YI_HACK_PREFIX/script/avd_conf.sh sync
conf_load system network_services onvif ftp_client rtsp timelapse

# Make /etc writable
log "Make /etc writable"
mkdir -p /tmp/etc
cp -R /etc/* /tmp/etc
mount --bind /tmp/etc /etc

hostname -F $YI_HACK_PREFIX/etc/hostname

# Remote syslog: forward the messages of syslog() callers and of the kernel
SYSLOG_SERVER=$(conf_get system syslog_server)
if [ ! -z "$SYSLOG_SERVER" ]; then
    case "$SYSLOG_SERVER" in
        *[!A-Za-z0-9.:_-]*)
            log "Invalid SYSLOG_SERVER, syslogd not started"
            ;;
        *)
            log "Starting syslogd, remote server $SYSLOG_SERVER"
            # Network only: no local log file in RAM (the kernel has no SysV IPC for -C)
            $YI_HACK_PREFIX/sbin/syslogd -R "$SYSLOG_SERVER"
            $YI_HACK_PREFIX/sbin/klogd
            SYSLOG=yes
            log "syslogd started"
            ;;
    esac
fi

TZ_TMP=$(conf_get system timezone)

if conf_true system swap_file ; then
    SD_PRESENT=$(mount | grep mmc | grep "/tmp/sd " | grep -c ^)
    if [[ $SD_PRESENT -eq 1 ]]; then
        log "Activating swap file"
        SWAP_SWAPPINESS=$(conf_get system swap_swappiness)
        log "Set swappiness to $SWAP_SWAPPINESS"
        sysctl -w "vm.swappiness=$SWAP_SWAPPINESS"
        if [[ -f /tmp/sd/swapfile ]]; then
            swapon /tmp/sd/swapfile
        else
            dd if=/dev/zero of=/tmp/sd/swapfile bs=1M count=64
            chmod 0600 /tmp/sd/swapfile
            mkswap /tmp/sd/swapfile
            swapon /tmp/sd/swapfile
        fi
    fi
fi

if [ -n "$(conf_get system username)" ] ; then
    log "Setting username and password"
    USERNAME=$(conf_get system username)
    PASSWORD=$(conf_get system password)
    RTSP_USERPWD=$USERNAME:$PASSWORD@
    ONVIF_USERPWD="user=$USERNAME\npassword=$PASSWORD"
    echo "/onvif::" > /tmp/httpd.conf
    echo "/:$USERNAME:$PASSWORD" >> /tmp/httpd.conf
    chmod 0600 /tmp/httpd.conf
fi

if [ -n "$(conf_get system ssh_password)" ] ; then
    log "Setting SSH password"
    SSH_PASSWORD=$(conf_get system ssh_password)
    PASSWORD_MD5="$(echo "${SSH_PASSWORD}" | mkpasswd --method=MD5 --stdin)"
    sed -i 's|^root::|root:x:|g' /etc/passwd
    sed -i 's|:/root:|:/tmp/sd/yi-hack:|g' /etc/passwd
    sed -i 's|^root::|root:'${PASSWORD_MD5}':|g' /etc/shadow
    chmod 0600 /etc/passwd
    chmod 0600 /etc/shadow
else
    sed -i 's|:/root:|:/tmp/sd/yi-hack:|g' /etc/passwd
    chmod 0600 /etc/passwd
    chmod 0600 /etc/shadow
fi

case $(conf_get rtsp port) in
    ''|*[!0-9]*) RTSP_PORT=554 ;;
    *) RTSP_PORT=$(conf_get rtsp port) ;;
esac
case $(conf_get network_services httpd_port) in
    ''|*[!0-9]*) HTTPD_PORT=80 ;;
    *) HTTPD_PORT=$(conf_get network_services httpd_port) ;;
esac

#log "Restoring force night mode"
#$YI_HACK_PREFIX/script/force_night.sh boot > /dev/null 2>&1 &

export TZ=$TZ_TMP

# dispatcher (messages, PTZ, LEDs, schedules), avd (video, audio, motion), talkd (speaker),
# record (recordings on the SD card, record.mode: motion, always or off):
# all configured by $YI_HACK_PREFIX/etc/system.json; started after TZ, so they use the time zone of the settings (system.TIMEZONE)
LD_LIBRARY_PATH=/lib:/usr/lib $YI_HACK_PREFIX/bin/dispatcher > /tmp/dispatcher.log 2>&1 &
sleep 1
LD_LIBRARY_PATH=/lib:/usr/lib $YI_HACK_PREFIX/bin/avd > /tmp/avd.log 2>&1 &
LD_LIBRARY_PATH=/lib:/usr/lib $YI_HACK_PREFIX/bin/talkd > /tmp/talkd.log 2>&1 &
LD_LIBRARY_PATH=/lib:/usr/lib $YI_HACK_PREFIX/bin/record > /tmp/record.log 2>&1 &
log "Processes started successfully" 1

if conf_true network_services httpd ; then
    log "Starting http"
    mkdir -p /tmp/sd/record
    mkdir -p /tmp/sd/yi-hack/www/record
    mount --bind /tmp/sd/record /tmp/sd/yi-hack/www/record
    httpd -p $HTTPD_PORT -h $YI_HACK_PREFIX/www/ -c /tmp/httpd.conf
fi

if ! conf_true network_services telnetd ; then
    killall telnetd
fi

if conf_true network_services ftpd ; then
    log "Starting ftp"
    $START_STOP_SCRIPT ftpd start
fi

if conf_true network_services sshd ; then
    log "Starting sshd"
    mkdir -p $YI_HACK_PREFIX/etc/dropbear
    if [ ! -f $YI_HACK_PREFIX/etc/dropbear/dropbear_ecdsa_host_key ]; then
        dropbearkey -t ecdsa -f /tmp/dropbear_ecdsa_host_key
        mv /tmp/dropbear_ecdsa_host_key $YI_HACK_PREFIX/etc/dropbear/
    fi
    # Restore keys
#    mkdir -p /etc/dropbear
#    cp -f $SONOFF_HACK_PREFIX/etc/dropbear/* /etc/dropbear/
    chmod 0600 $YI_HACK_PREFIX/etc/dropbear/*
    dropbear -R -B -p 0.0.0.0:22
fi

if conf_true network_services ntpd ; then
    log "Starting ntp"
    # Wait until all the other processes have been initialized
    sleep 5 && ntpd -p $(conf_get network_services ntp_server) &
fi

log "Starting mqtt services"
$START_STOP_SCRIPT mqtt start
if conf_true network_services mqtt ; then
    $START_STOP_SCRIPT mqtt-config start
    $YI_HACK_PREFIX/script/conf2mqtt.sh &
fi

sleep 5

if [[ $RTSP_PORT != "554" ]] ; then
    D_RTSP_PORT=:$RTSP_PORT
fi

if [[ $HTTPD_PORT != "80" ]] ; then
    D_HTTPD_PORT=:$HTTPD_PORT
fi

if conf_true rtsp enable ; then
    log "Starting rtsp"
    $START_STOP_SCRIPT rtsp start
fi

if conf_true onvif enable ; then
    log "Starting onvif"
    $START_STOP_SCRIPT onvif start

    if conf_true onvif wsdd ; then
        $START_STOP_SCRIPT wsdd start
    fi
fi

if conf_true network_services httpd ; then
    mkdir -p /tmp/mdns.d
    echo -e "type _http._tcp\nport $HTTPD_PORT\n" > /tmp/mdns.d/http.service
fi
if conf_true network_services sshd ; then
    mkdir -p /tmp/mdns.d
    echo -e "type _ssh._tcp\nport 22\n" > /tmp/mdns.d/ssh.service
fi
if conf_true network_services mdnsd ; then
    MAC_ADDR=$(ifconfig eth0 | awk '/HWaddr/{print substr($5,1)}')
    if [ -z $MAC_ADDR ]; then
        MAC_ADDR=$(ifconfig wlan0 | awk '/HWaddr/{print substr($5,1)}')
    fi
    mkdir -p /tmp/mdns.d
    echo -e "type _yi-hack._tcp\nport $HTTPD_PORT\ntxt mac=$MAC_ADDR\n" > /tmp/mdns.d/yi-hack.service
    /tmp/sd/yi-hack/sbin/mdnsd /tmp/mdns.d
fi

log "Starting crontab"
# Add crontab
CRONTAB=$(conf_get system crontab)
mkdir -p /var/spool/cron/crontabs/
if [ ! -z "$CRONTAB" ]; then
    echo -e "$CRONTAB" > /var/spool/cron/crontabs/root
fi
# No thumb.sh cron: record writes the JPEG of each event (record/RECORD.md); no
# clean_records.sh cron: record deletes the oldest recordings (record.min_free)
if conf_true ftp_client upload ; then
    echo "* * * * * sleep 40; /tmp/sd/yi-hack/script/ftppush.sh cron" >> /var/spool/cron/crontabs/root
fi
if conf_true timelapse enable ; then
    DT=$(conf_get timelapse dt)
    OFF=""
    CRDT=""
    if [ "$DT" == "1" ]; then
        CRDT="* * * * *"
    elif [ "$DT" == "2" ] || [ "$DT" == "3" ] || [ "$DT" == "4" ] || [ "$DT" == "5" ] || [ "$DT" == "6" ] || [ "$DT" == "10" ] || [ "$DT" == "15" ] || [ "$DT" == "20" ] || [ "$DT" == "30" ]; then
        CRDT="*/$DT * * * *"
    elif [ "$DT" == "60" ]; then
        CRDT="0 * * * *"
    elif [ "$DT" == "120" ] || [ "$DT" == "180" ] || [ "$DT" == "240" ] || [ "$DT" == "360" ]; then
        DTF=$(($DT/60))
        CRDT="* */$DTF * * *"
    elif [ "$DT" == "1440" ]; then
        CRDT="0 0 * * *"
    elif [ "${DT:0:4}" == "1440" ]; then
        if [ "${DT:4:1}" == "+" ]; then
            OFF="${DT:5:10}"
            if [ ! -z $OFF ]; then
                case $OFF in
                    ''|*[!0-9]* )
                        OFF_OK=0;;
                    * )
                        OFF_OK=1;;
                esac
                if [ "$OFF_OK" == "1" ] && [ $OFF -le 1440 ]; then
                    OFF_H=$(($OFF/60))
                    OFF_M=$(($OFF%60))
                    CRDT="$OFF_M $OFF_H * * *"
                fi
            fi
        fi
    fi
    if conf_true timelapse ftp ; then
        echo "$CRDT sleep 30; /tmp/sd/yi-hack/script/time_lapse.sh yes" >> /var/spool/cron/crontabs/root
    else
        if [ ! -z "$CRDT" ]; then
            echo "$CRDT sleep 30; /tmp/sd/yi-hack/script/time_lapse.sh no" >> /var/spool/cron/crontabs/root
        fi
        VDT=$(conf_get timelapse vdt)
        if [ ! -z "$VDT" ]; then
            echo "$(conf_get timelapse vdt) /tmp/sd/yi-hack/script/create_avi.sh /tmp/sd/record/timelapse 1920x1080 5" >> /var/spool/cron/crontabs/root
        fi
    fi
fi
$YI_HACK_PREFIX/usr/sbin/crond -c /var/spool/cron/crontabs/

# Add MQTT Advertise
if [ -f "$YI_HACK_PREFIX/script/mqtt_advertise/startup.sh" ]; then
    $YI_HACK_PREFIX/script/mqtt_advertise/startup.sh
fi

# Add library path for linker
echo "/lib:/usr/lib:/tmp/sd/yi-hack/lib" > /etc/ld-musl-armhf.path

# Add custom binaries to PATH
echo "" >> /etc/profile
echo "# Custom yi-hack binaries" >> /etc/profile
echo "PATH=/tmp/sd/yi-hack/bin:/tmp/sd/yi-hack/sbin:/tmp/sd/yi-hack/usr/bin:\$PATH" >> /etc/profile

# Remove log files written to SD on boot containing the WiFi password
#rm -f "/tmp/sd/log/log_first_login.tar.gz"
#rm -f "/tmp/sd/log/log_login.tar.gz"
#rm -f "/tmp/sd/log/log_p2p_clr.tar.gz"
#rm -f "/tmp/sd/log/log_wifi_connected.tar.gz"

unset TZ

log "Starting custom startup.sh"
if [ -f "/tmp/sd/yi-hack/startup.sh" ]; then
    /tmp/sd/yi-hack/startup.sh
fi

log "system.sh completed" 1
