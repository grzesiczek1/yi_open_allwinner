#!/bin/sh
#
# Steps:
#   1. cpld_periph.ko (LEDs, IR, IR-cut)
#   2. sensor: sensor_power again with DVDD 1.8 V, sp2305_mipi (i2c-1, 0x78),
#      vin_v4l2 with ccm0 and i2c0_addr.
#      The stock fw detects the sensor on the i2c (sp2305 0x78 1.8 V 27 MHz, gc2053 0x6e
#      1.2 V 24 MHz, sc2232 0x60 1.2 V 27 MHz).
#      yi-open-allwinner supports only the sp2305.
#      vin_v4l2 must be loaded only once (rmmod + insmod: kernel oops) and before avd
#   3. WiFi: wifi_start.sh
#   4. debug.sh, telnetd (system.sh kills it when disabled) and system.sh (SD)

# protect against running this script twice and starting up a bunch of duplicate processes
if [ -f /tmp/init_started ]; then
    exit
fi
touch /tmp/init_started

KO=/home/qigan/ko

echo "--------------------------insmod cpld--------------------------"
insmod /home/app/localko/cpld_periph.ko

echo "--------------------------insmod sensor--------------------------"
rmmod sensor_power
insmod $KO/sensor_power.ko dvdd0_vol="1800000" mclk0="27000000"
insmod $KO/sp2305_mipi.ko
insmod $KO/vin_v4l2.ko ccm0="sp2305_mipi" i2c0_addr="0x78"

echo "--------------------------wifi--------------------------"
sh /tmp/sd/yi-hack/script/wifi_start.sh

echo "--------------------------yi-hack--------------------------"
if [ -f /tmp/sd/debug.sh ]; then
    echo "calling /tmp/sd/debug.sh"
    chmod 777 /tmp/sd/debug.sh
    sh /tmp/sd/debug.sh &
fi

/usr/sbin/telnetd &
chmod 755 /tmp/sd/yi-hack/script/system.sh
sh /tmp/sd/yi-hack/script/system.sh &
