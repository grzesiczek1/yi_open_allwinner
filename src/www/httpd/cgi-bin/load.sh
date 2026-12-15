#!/bin/sh

# Restore a configuration backup (tar.bz2 made by save.sh): system.json. A
# backup without system.json (old yi-hack, only .conf files) is refused. Then dispatcher and avd reload system.json; the
# sync of the next boot converts a system.json of before and adds the new
# defaults.

YI_HACK_PREFIX="/tmp/sd/yi-hack"
AVD_CONF=$YI_HACK_PREFIX/script/avd_conf.sh
LOCKRUN=$YI_HACK_PREFIX/bin/lockrun

# Files
TMPOUT=/tmp/config.tar.bz2.dl
TMPDIR=/tmp/workdir.tmp
TMPOUTbz2=$TMPDIR/config.tar.bz2

# Cleaning
rm -f $TMPOUT
rm -f $TMPOUTbz2
rm -rf $TMPDIR

mkdir -p $TMPDIR

if [ $CONTENT_LENGTH -gt 10000 ]; then
    exit
fi

if [ "$REQUEST_METHOD" = "POST" ]; then
    cat >$TMPOUT

    # Get the line count
    LINES=$(grep -c "" $TMPOUT)

    touch $TMPOUTbz2
    l=1
    LENSKIP=0

    # Process post data removing head and tail
    while true; do
        if [ $l -eq 1 ]; then
            ROW=`cat $TMPOUT | awk "FNR == $l {print}"`
            BOUNDARY=${#ROW}
            BOUNDARY=$((BOUNDARY+1))
            LENSKIPSTART=$BOUNDARY
            LENSKIPEND=$BOUNDARY
        elif [ $l -le 4 ]; then
            ROW=`cat $TMPOUT | awk "FNR == $l {print}"`
            ROWLEN=${#ROW}
            LENSKIPSTART=$((LENSKIPSTART+ROWLEN+1))
        elif [ \( $l -gt 4 \) -a \( $l -lt $LINES \) ]; then
            ROW=`cat $TMPOUT | awk "FNR == $l {print}"`
        else
            break
        fi
        l=$((l+1))
    done
fi

# Extract tar.bz2 file
LEN=$((CONTENT_LENGTH-LENSKIPSTART-LENSKIPEND+2))
dd if=$TMPOUT of=$TMPOUTbz2 bs=1 skip=$LENSKIPSTART count=$LEN >/dev/null 2>&1
cd $TMPDIR
tar jxvf $TMPOUTbz2 >/dev/null 2>&1
RES=$?

# Verify result of tar.bz2 command and copy files to destination
if [ $RES -eq 0 ]; then
    if [ -f "system.json" ] && jq -e 'type == "object"' system.json > /dev/null 2>&1; then
        # Under the lock of system.json, so a save of dispatcher or avd doesn't overwrite it
        cp system.json $YI_HACK_PREFIX/etc/system.json.restore &&
            $LOCKRUN $YI_HACK_PREFIX/etc/system.json mv -f $YI_HACK_PREFIX/etc/system.json.restore $YI_HACK_PREFIX/etc/system.json
        RES=$?
    else
        RES=1
    fi
fi

# Cleaning
cd ..
rm -rf $TMPDIR
rm -f $TMPOUT
rm -f $TMPOUTbz2

# Print response
printf "Content-type: text/html\r\n\r\n"
if [ $RES -eq 0 ]; then
    printf "Upload completed successfully, restart your camera\r\n"
else
    printf "Upload failed\r\n"
fi

if [ $RES -eq 0 ]; then
    # Apply the camera settings: dispatcher and avd reload system.json
    $AVD_CONF reload
fi
