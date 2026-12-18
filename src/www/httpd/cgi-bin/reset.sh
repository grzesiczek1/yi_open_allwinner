#!/bin/sh

# Reset to the defaults: system.json is replaced by the defaults of the model
# (system_defaults.json from etc/defaults.tar.bz2), then avd_conf.sh sync
# checks the defaults missing and writes hostname. Then dispatcher and avd
# reload system.json.

YI_HACK_PREFIX="/tmp/sd/yi-hack"
AVD_CONF=$YI_HACK_PREFIX/script/avd_conf.sh
LOCKRUN=$YI_HACK_PREFIX/bin/lockrun
ETC=$YI_HACK_PREFIX/etc
TMP_DIR=/tmp/yi-temp-reset

ERR=true
rm -rf $TMP_DIR
mkdir -p $TMP_DIR
if tar jxf $ETC/defaults.tar.bz2 -C $TMP_DIR system_defaults.json > /dev/null 2>&1 && [ -s $TMP_DIR/system_defaults.json ]; then
    # Under the lock of system.json, so a save of dispatcher or avd doesn't overwrite it
    cp $TMP_DIR/system_defaults.json $ETC/system.json.reset &&
        $LOCKRUN $ETC/system.json mv -f $ETC/system.json.reset $ETC/system.json &&
        $AVD_CONF sync && ERR=false
    $AVD_CONF reload
fi
rm -rf $TMP_DIR $ETC/system.json.reset

printf "Content-type: application/json\r\n\r\n"
printf "{\n"
printf "\"%s\":\"%s\"\\n" "error" "$ERR"
printf "}\n"
