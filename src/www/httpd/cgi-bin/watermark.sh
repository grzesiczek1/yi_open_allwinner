#!/bin/sh

# Image of the custom watermark (osd.logo of avd).
#   GET:  the image (PNG), 404 if there is none
#   POST: body = the image, PNG of at most 640x320 (the page converts and scales
#         it in the browser). Saved as etc/watermark/custom.png, osd.logo set to
#         it, then avd reloads: with osd.watermark "image" the new image is shown.

YI_HACK_PREFIX="/tmp/sd/yi-hack"
AVD_CONF=$YI_HACK_PREFIX/script/avd_conf.sh
DIR=$YI_HACK_PREFIX/etc/watermark
IMAGE=$DIR/custom.png
MAX=1048576

reply()
{
    printf "Content-type: application/json\r\n\r\n"
    printf "{\"error\":\"%s\",\"description\":\"%s\"}\n" "$1" "$2"
    exit
}

if [ "$REQUEST_METHOD" != "POST" ]; then
    if [ -f "$IMAGE" ]; then
        printf "Content-type: image/png\r\nCache-Control: no-cache\r\n\r\n"
        cat "$IMAGE"
    else
        printf "Status: 404 Not Found\r\nContent-type: text/plain\r\n\r\nno image\n"
    fi
    exit
fi

case "$CONTENT_LENGTH" in
    ''|*[!0-9]*) reply true "no data" ;;
esac
if [ "$CONTENT_LENGTH" -le 8 ] || [ "$CONTENT_LENGTH" -gt $MAX ]; then
    cat > /dev/null
    reply true "the image must be a PNG of at most 1 MB"
fi

mkdir -p "$DIR"
TMP="$DIR/.custom.png.tmp"
cat > "$TMP"
SIZE=$(ls -l "$TMP" | awk '{print $5}')
# PNG signature: \211 P N G \r \n \032 \n
if [ "$SIZE" != "$CONTENT_LENGTH" ] || [ "$(dd if="$TMP" bs=1 skip=1 count=3 2> /dev/null)" != "PNG" ]; then
    rm -f "$TMP"
    reply true "not a PNG image"
fi
mv -f "$TMP" "$IMAGE" && sync

# osd.logo -> the image; avd reloads when osd changes, and here also for a new
# image with the same name (avd compares the file)
$AVD_CONF setlogo "$IMAGE" > /dev/null 2>&1 || reply true "configuration not saved"
$AVD_CONF reload > /dev/null 2>&1
reply false "image saved"
