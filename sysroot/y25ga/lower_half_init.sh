#!/bin/sh
#
# Steps:
#   1. cpld_periph.ko (LEDs, IR, IR-cut)
#   2. sensor, detected like the stock rmm: on the i2c bus "twi", a byte read at
#      each address of the table, the first one that answers. The sensor is
#      powered by the sensor_power of init.sh (1.2 V 27 MHz) during the detection.
#        sp2305_mipi  0x78 (0x3c, reg 0x00)  1.8 V  27 MHz
#        gc2053_mipi  0x6e (0x37, reg 0x17)  1.2 V  24 MHz
#        sc2232_mipi  0x60 (0x30, reg 0x00)  1.2 V  27 MHz
#      No answer: sp2305. Then sensor_power again with the DVDD and MCLK of the
#      sensor, its driver, vin_v4l2 with ccm0 and i2c0_addr.
#      vin_v4l2 must be loaded only once (rmmod + insmod: kernel oops) and before avd
#   3. ISP tuning of the sensor: etc/isp/<sensor>/day.bin and night.bin copied to
#      etc/isp, where libisp reads them (YI_ISP_DIR), only when they differ
#   4. WiFi: wifi_start.sh
#   5. debug.sh, telnetd (system.sh kills it when disabled) and system.sh (SD)

# protect against running this script twice and starting up a bunch of duplicate processes
if [ -f /tmp/init_started ]; then
    exit
fi
touch /tmp/init_started

KO=/home/qigan/ko
BB=/tmp/sd/yi-hack/bin/busybox
ISP=/tmp/sd/yi-hack/etc/isp

echo "--------------------------insmod cpld--------------------------"
insmod /home/app/localko/cpld_periph.ko

echo "--------------------------insmod sensor--------------------------"
# probe ADDR7 REG: 0 if the device at ADDR7 answers the read of REG on the bus "twi"
probe()
{
    $BB i2ctransfer -f -y $BUS w1@$1 $2 r1 > /dev/null 2>&1
}

BUS=
for D in /sys/class/i2c-dev/i2c-*; do
    if grep -q twi $D/device/name 2> /dev/null; then
        BUS=${D##*-}
        break
    fi
done

SENSOR=
if [ -n "$BUS" ]; then
    for T in 1 2 3 4 5; do
        if probe 0x3c 0x00; then
            SENSOR=sp2305_mipi; ADDR=0x78; DVDD=1800000; MCLK=27000000
        elif probe 0x37 0x17; then
            SENSOR=gc2053_mipi; ADDR=0x6e; DVDD=1200000; MCLK=24000000
        elif probe 0x30 0x00; then
            SENSOR=sc2232_mipi; ADDR=0x60; DVDD=1200000; MCLK=27000000
        fi
        [ -n "$SENSOR" ] && break
        $BB sleep 0.1
    done
fi
if [ -n "$SENSOR" ]; then
    echo "sensor $SENSOR on i2c-$BUS"
else
    echo "sensor not detected (i2c bus ${BUS:-not found}), sp2305_mipi"
    SENSOR=sp2305_mipi; ADDR=0x78; DVDD=1800000; MCLK=27000000
fi

rmmod sensor_power
insmod $KO/sensor_power.ko dvdd0_vol="$DVDD" mclk0="$MCLK"
insmod $KO/$SENSOR.ko
insmod $KO/vin_v4l2.ko ccm0="$SENSOR" i2c0_addr="$ADDR"

echo "--------------------------isp tuning--------------------------"
for F in day night; do
    if [ -f $ISP/$SENSOR/$F.bin ] && [ "$(md5sum < $ISP/$SENSOR/$F.bin)" != "$(md5sum < $ISP/$F.bin 2> /dev/null)" ]; then
        echo "$ISP/$F.bin: tuning of $SENSOR"
        cp -f $ISP/$SENSOR/$F.bin $ISP/$F.bin.tmp && mv -f $ISP/$F.bin.tmp $ISP/$F.bin && sync
    fi
done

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
