#!/bin/sh

# Configuration backup: system.json (all the settings, PTZ presets included)
# and hostname.

printf "Content-type: application/octet-stream\r\n\r\n"

YI_HACK_PREFIX="/tmp/sd/yi-hack"
TMP_DIR="/tmp/yi-temp-save"

rm -rf $TMP_DIR
mkdir $TMP_DIR
cd $TMP_DIR
if [ -f $YI_HACK_PREFIX/etc/system.json ]; then
    cp $YI_HACK_PREFIX/etc/system.json .
fi
if [ -f $YI_HACK_PREFIX/etc/hostname ]; then
    cp $YI_HACK_PREFIX/etc/hostname .
fi
tar cvf config.tar * > /dev/null
bzip2 config.tar
cat $TMP_DIR/config.tar.bz2
cd /tmp
rm -rf $TMP_DIR
