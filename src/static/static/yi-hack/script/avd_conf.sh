#!/bin/sh
#
# avd_conf.sh - the yi-hack settings in system.json
#
# system.json (/tmp/sd/yi-hack/etc/system.json) is the only place where the settings
# are saved. The web interface, MQTT (mqtt-config, Home Assistant) and the scripts use
# the names of system.json: "detect.sound.threshold" is the key threshold of the
# object sound of the section detect.
#
# The settings that may be changed from outside are listed, page by page, in
# etc/settings_keys.json (key, type, limits, default, when it is applied): only those
# can be read with "page" and changed with "set" and "setkey", and every value is
# checked and converted to its type (true/false, numbers, strings) before it is saved.
# One key is not in system.json: video.rotate (rotation by 180 degrees) is
# video.mirror and video.flip together.
# After a change: SIGHUP to avd, dispatcher and record if a key applied at once
# ("hup") changed, etc/hostname and the hostname if system.hostname changed,
# ipc_cmd -T (end of the motion event) if the camera was switched off.
#
# The yi-hack scripts read the settings with avd_get.sh (conf_load, conf_get),
# which uses "shell": conf_load SECTION gives the keys of the section
# (conf_get rtsp port); system also has hostname; mqtt_advertise is mqtt.advertise.
#
# PTZ presets: the names in the section ptz_presets ("0".."7", written by
# script/ptz_presets.sh), the positions in ptz.preset_0..7 ("x,y", written by
# dispatcher); get/list ptz_presets give N=name,x,y as the old ptz_presets.conf
# ("" = no preset), set ptz_presets changes the names.
#
# Usage:
#   avd_conf.sh sync        boot, reset.sh: the defaults missing in
#                           system.json added (system_defaults.json, one per
#                           model; all of them at the first start, when there
#                           is no system.json), hostname written
#   avd_conf.sh gen         write etc/hostname
#   avd_conf.sh page PAGE   the keys of PAGE (settings_keys.json) as a JSON object
#                           {"key": value}, with the default of the program for
#                           a key missing in system.json
#   avd_conf.sh set PAGE    stdin: JSON object {"key": value} (keys of PAGE): saved;
#                           stdout: {"rejected": [keys not saved]}
#   avd_conf.sh setkey KEY VALUE
#                           one key of any page (VALUE as text: true/false,
#                           yes/no, on/off, numbers); stdout as set
#   avd_conf.sh setlogo FILE
#                           osd.logo (watermark image, cgi-bin/watermark.sh)
#   avd_conf.sh get|list ptz_presets
#                           PTZ presets as a JSON object or N=name,x,y lines
#   avd_conf.sh set ptz_presets
#                           stdin: JSON object {"N": "name"} ("" deletes)
#   avd_conf.sh shell [-n] SECTION...
#                           the keys of one or more sections as shell assignments
#                           AVD_<SECTION>_<key>='value' (-n: key='value'), for eval
#   avd_conf.sh reload      SIGHUP to dispatcher, avd and record
#
# Every change of system.json is made under the lock of avd, dispatcher and talkd
# (the directory /tmp/.system.json.lck, taken with lockrun: the camera kernel has
# no flock) and is atomic (temporary file and rename). A system.json that is not
# valid JSON is never overwritten.

YI_HACK_PREFIX="/tmp/sd/yi-hack"
ETC="${AVD_CONF_ETC:-$YI_HACK_PREFIX/etc}"      # AVD_CONF_ETC: tests in another folder
SYSTEM_JSON="$ETC/system.json"
LOCKRUN="${AVD_CONF_LOCKRUN:-$YI_HACK_PREFIX/bin/lockrun}"
DEFAULTS="${AVD_CONF_DEFAULTS:-$YI_HACK_PREFIX/etc/system_defaults.json}"
KEYS="${AVD_CONF_KEYS:-$YI_HACK_PREFIX/etc/settings_keys.json}"
TMP="/tmp/.avd_conf.$$"
export PATH="$PATH:$YI_HACK_PREFIX/bin:$YI_HACK_PREFIX/usr/bin"

# Changes of system.json: the whole command runs holding the lock
case "$1" in
    sync|set|setkey|setlogo)
        if [ -z "$AVD_CONF_LOCKED" ] && [ -x "$LOCKRUN" ]; then
            export AVD_CONF_LOCKED=1
            exec "$LOCKRUN" "$SYSTEM_JSON" "$0" "$@"
        fi
        ;;
esac

# Keys of settings_keys.json: read, convert and write (jq is slow to compile long
# programs on the camera: page and set use only these)
JQ_KEYS='
def kget($k): if $k == "video.rotate" then ((.video.mirror // false) and (.video.flip // false))
              else getpath($k | split(".")) end;
def kset($k; $v): if $k == "video.rotate" then .video.mirror = $v | .video.flip = $v
                  else setpath($k | split("."); $v) end;
# the keys of the page $p with their values ($r: system.json)
def page($t; $p; $r):
  reduce ($t[$p] // [])[] as $e ({}; ($r | kget($e.k)) as $v | .[$e.k] = (if $v == null then $e.d else $v end));
# value $v of the entry $e converted to its type, null if not valid
def conv($e; $v):
  ($v | if type == "string" then gsub("\r"; "") else . end) as $v
  | if $e.t == "bool" then
      (if ($v | type) == "boolean" then $v
       else ($v | tostring | ascii_downcase) as $s
         | if $s | IN("true", "yes", "on", "1") then true elif $s | IN("false", "no", "off", "0") then false else null end
       end)
    elif $e.t == "int" or $e.t == "num" then
      (($v | tostring | gsub(","; ".") | tonumber?) // null) as $n
      | if $n == null or ($e.t == "int" and $n != ($n | floor)) or $n < $e.min or $n > $e.max then null else $n end
    elif $e.t == "enum" then ($v | tostring) as $s | if ($e.v | index($s)) != null then $s else null end
    elif $e.t == "str" then ($v | tostring | gsub("[\n\t]"; " ")) as $s | if ($s | length) <= ($e.max // 128) then $s else null end
    elif $e.t == "text" then ($v | tostring) as $s | if ($s | length) <= 4096 then $s else null end
    elif $e.t == "ip" then
      ($v | tostring) as $s
      | if $s == "" or ($s | test("^((25[0-5]|2[0-4][0-9]|1[0-9][0-9]|[1-9]?[0-9])\\.){3}(25[0-5]|2[0-4][0-9]|1[0-9][0-9]|[1-9]?[0-9])$"))
        then $s else null end
    elif $e.t == "host" then
      ($v | tostring) as $s
      | if $s == "" then (if $mac != "" then "yi-" + $mac else "yi-hack" end)
        elif $s | test("^[A-Za-z0-9]([A-Za-z0-9-]{0,61}[A-Za-z0-9])?$") then $s else null end
    elif $e.t == "dt" then
      ($v | tostring) as $s
      | if $s | IN("1", "2", "3", "4", "5", "6", "10", "15", "20", "30", "60", "120", "180", "240", "360", "1440") then $s
        elif ($s | test("^1440\\+[0-9]{1,4}$")) and ($s[5:] | tonumber) <= 1440 then $s else null end
    else null end;
# $in {"key": value} on system.json (.), with the keys of the pages $pages:
# {doc: new system.json, rejected: [keys], hup: true if a "hup" key changed,
#  host: new hostname or null, off: true if camera.power changed to false}
# osd.time_position and osd.position in the same corner: both rejected, as before
def setkeys($t; $pages; $in):
  ([$pages[] as $p | ($t[$p] // [])[]] | map({(.k): .}) | add // {}) as $ent
  | . as $old
  | ["osd.time_position", "osd.position"] as $pos
  | reduce ($in | to_entries[]) as $i ({doc: ., rejected: [], hup: false, host: null, off: false};
      $ent[$i.key] as $e
      | (if $e == null then null else conv($e; $i.value) end) as $v
      | if $v == null then .rejected += [$i.key]
        elif (.doc | kget($i.key)) == $v then .
        else .doc |= kset($i.key; $v)
          | if ($e.a // "boot") == "hup" then .hup = true else . end
          | if $i.key == "system.hostname" then .host = $v else . end
          | if $i.key == "camera.power" and $v == false then .off = true else . end
        end)
  | if any($pos[]; . as $k | $in | has($k))
       and (.doc | (.osd.time_position // "upper-left") == (.osd.position // "upper-right")) then
      .rejected += ([$in | keys[] | select(IN($pos[]))] - .rejected)
      | .doc |= reduce ($pos[] | split(".")) as $p (.;
          ($old | getpath($p)) as $o | if $o == null then delpaths([$p]) else setpath($p; $o) end)
    else . end;
'

# Defaults (sync), PTZ presets and the sections for the scripts (shell)
JQ_DEFS='
# PTZ presets: N -> "name,x,y" (a position without name: presetN), "" = none
def ptz_presets_conf:
  . as $r | reduce range(0; 8) as $i ({};
    ($r.ptz["preset_\($i)"] // "" | tostring) as $p
    | ($r.ptz_presets["\($i)"] // "" | tostring) as $n
    | .["\($i)"] = (if $p == "" then "" else (if $n == "" then "preset\($i)" else $n end) + "," + $p end));
# where the configuration $c is in system.json
def cpath($c): if $c == "mqtt_advertise" then ["mqtt", "advertise"] else [$c] end;
# keys of $d missing in ., also inside the objects (defaults)
def add_missing($d):
  reduce ($d | to_entries[]) as $e (.;
    if has($e.key) | not then .[$e.key] = $e.value
    elif ($e.value | type) == "object" and (.[$e.key] | type) == "object"
    then .[$e.key] |= add_missing($e.value)
    else . end);
# the section $c for the scripts, values as text ($h: etc/hostname, for a hostname
# not yet in system.json)
def conf_sh($c; $h):
  if $c == "system" then
      {hostname: $h} + (.system // {} | with_entries(select(.value | type != "object")))
    elif $c == "ptz_presets" then ptz_presets_conf
    else getpath(cpath($c)) // {} | with_entries(select(.value | type != "object")) end
  | map_values(tostring);
'

log()
{
    echo "avd_conf: $*" >&2
    logger -t avd_conf "$*" 2>/dev/null
}

cleanup()
{
    rm -f "$TMP".*
}
trap cleanup EXIT

json_valid()
{
    [ -f "$SYSTEM_JSON" ] && jq -e 'type == "object"' "$SYSTEM_JSON" > /dev/null 2>&1
}

# cached CMD ARGS...: output of the command (page, get, list, shell), reused while
# system.json, hostname, settings_keys.json, this script and the arguments are the
# same (key: md5 of all of them). On the camera jq takes 1.5-3 s for these, almost
# all to compile the jq program at every start; with the cache a call takes a few
# tens of ms. Failures are not cached.
CACHE="${AVD_CONF_CACHE:-/tmp/.avd_conf.cache}"
cached()
{
    CACHE_K="$( { echo "$SYSTEM_JSON $*"; cat "$SYSTEM_JSON" "$ETC/hostname" "$KEYS" "$0" 2> /dev/null; } | md5sum)"
    CACHE_F="$CACHE/$(echo "$*" | tr -c 'A-Za-z0-9_\n' '_')"
    if [ -f "$CACHE_F" ] && read -r CACHE_L < "$CACHE_F" && [ "$CACHE_L" = "$CACHE_K" ]; then
        sed 1d "$CACHE_F"
        return 0
    fi
    if ! "$@" > "$TMP.cache"; then
        cat "$TMP.cache"
        return 1
    fi
    cat "$TMP.cache"
    mkdir -p "$CACHE" && { echo "$CACHE_K"; cat "$TMP.cache"; } > "$CACHE_F.$$" && mv -f "$CACHE_F.$$" "$CACHE_F"
}

# write_json FILE: FILE (new system.json) in place of system.json, atomically, only if
# it differs (then CHANGED=1)
CHANGED=
write_json()
{
    if [ ! -s "$1" ]; then
        return 1
    fi
    if [ -f "$SYSTEM_JSON" ] && [ "$(md5sum < "$SYSTEM_JSON")" = "$(md5sum < "$1")" ]; then
        return 0
    fi
    cp "$1" "$SYSTEM_JSON.tmp" && sync && mv -f "$SYSTEM_JSON.tmp" "$SYSTEM_JSON" && CHANGED=1
}

# json_update FILTER [JQ_ARGS...]: the jq filter (with JQ_DEFS) applied to system.json
json_update()
{
    F="$1"
    shift
    IN="$SYSTEM_JSON"
    if [ ! -f "$SYSTEM_JSON" ]; then
        IN="$TMP.empty"
        echo '{}' > "$IN"
    elif ! json_valid; then
        log "$SYSTEM_JSON is not valid JSON: not changed"
        return 1
    fi
    if ! jq --indent 4 "$JQ_DEFS $F" "$@" "$IN" > "$TMP.json" 2> "$TMP.err" || [ ! -s "$TMP.json" ]; then
        log "system.json not changed: $(cat "$TMP.err")"
        return 1
    fi
    write_json "$TMP.json"
}

# write_file FILE: stdin to FILE, only if the content changed
write_file()
{
    cat > "$TMP.out"
    if [ -f "$1" ] && [ "$(md5sum < "$1")" = "$(md5sum < "$TMP.out")" ]; then
        return 0
    fi
    cp "$TMP.out" "$1.tmp" && mv -f "$1.tmp" "$1"
}

# etc/hostname (read by programs that are not ours)
gen()
{
    if ! json_valid; then
        log "$SYSTEM_JSON missing or not valid: hostname not changed"
        return 1
    fi
    H="$(jq -r '.system.hostname // empty' "$SYSTEM_JSON")"
    if [ -n "$H" ]; then
        echo "$H" | write_file "$ETC/hostname"
    fi
}

# sync: the defaults missing added (only the sections: a key outside them in the
# defaults would be a mistake)
sync_conf()
{
    if jq -e 'type == "object"' "$DEFAULTS" > /dev/null 2>&1; then
        cp "$DEFAULTS" "$TMP.defaults"
    else
        echo '{}' > "$TMP.defaults"
    fi
    json_update 'add_missing($def[0] | with_entries(select(.value | type == "object")))' \
        --slurpfile def "$TMP.defaults"
}

page_name()
{
    if [ -n "$1" ] && [ "$1" != "_comment" ] && jq -e --arg p "$1" 'has($p)' "$KEYS" > /dev/null 2>&1; then
        return 0
    fi
    log "unknown page \"$1\""
    return 1
}

# page PAGE: the keys of the page as a JSON object
page()
{
    page_name "$1" && json_valid || return 1
    jq --arg p "$1" --arg mac "" --slurpfile t "$KEYS" "$JQ_KEYS"' page($t[0]; $p; .)' "$SYSTEM_JSON"
}

# set_keys PAGES: stdin = JSON object {"key": value}, keys of the pages PAGES (JSON
# array); stdout = {"rejected": [...]}. Then the changes are applied.
set_keys()
{
    PAGES="$1"
    cat > "$TMP.in"
    if ! jq -e 'type == "object"' "$TMP.in" > /dev/null 2>&1; then
        log "set: input is not a JSON object"
        return 1
    fi
    if ! json_valid; then
        log "$SYSTEM_JSON missing or not valid: not changed"
        return 1
    fi
    MAC="$(cut -d ':' -f 5,6 /sys/class/net/wlan0/address 2> /dev/null | tr -d ':')"
    if ! jq --argjson pages "$PAGES" --arg mac "$MAC" --slurpfile t "$KEYS" --slurpfile in "$TMP.in" \
            "$JQ_KEYS"' setkeys($t[0]; $pages; $in[0])' "$SYSTEM_JSON" > "$TMP.res" 2> "$TMP.err"; then
        log "system.json not changed: $(cat "$TMP.err")"
        return 1
    fi
    jq --indent 4 '.doc' "$TMP.res" > "$TMP.json" && write_json "$TMP.json" || return 1
    jq -c '{rejected}' "$TMP.res"
    [ -n "$CHANGED" ] || return 0
    eval "$(jq -r '"HUP=\(.hup) OFF=\(.off) HOST=\(.host // "" | @sh)"' "$TMP.res")"
    if [ -n "$HOST" ]; then
        gen
        hostname "$HOST" 2> /dev/null
        # /tmp/etc is mounted on /etc, see system.sh
        [ -d /tmp/etc ] && echo "127.0.0.1 $HOST" >> /tmp/etc/hosts
    fi
    [ "$HUP" = "true" ] && reload
    if [ "$OFF" = "true" ]; then
        # end of the motion event in progress
        sleep 1
        ipc_cmd -T > /dev/null 2>&1
    fi
    return 0
}

# ptz_presets: get|list (N=name,x,y), set (names)
presets()
{
    json_valid || { [ "$1" = "get" ] && echo '{}'; return 1; }
    case "$1" in
        get)  jq "$JQ_DEFS"' ptz_presets_conf' "$SYSTEM_JSON" ;;
        list) jq -r "$JQ_DEFS"' ptz_presets_conf | to_entries[] | "\(.key)=\(.value)"' "$SYSTEM_JSON" ;;
    esac
}

set_presets()
{
    cat > "$TMP.in"
    jq -e 'type == "object"' "$TMP.in" > /dev/null 2>&1 || { log "set ptz_presets: input is not a JSON object"; return 1; }
    # names of the presets "0".."7" (no spaces, as the web page wants); "" deletes
    json_update '.ptz_presets = ((.ptz_presets // {})
        + ($in[0] | with_entries(select(.key | test("^[0-7]$")))
           | map_values(tostring | gsub("[\\s,=]"; ""))))
        | .ptz_presets |= with_entries(select(.value != ""))' --slurpfile in "$TMP.in"
}

# shell [-n] SECTION...: shell assignments, quoted for eval
shell()
{
    P="AVD_"
    if [ "$1" = "-n" ]; then
        P=""
        shift
    fi
    [ $# -gt 0 ] || return 1
    json_valid || return 1
    jq -r --arg h "$(cat "$ETC/hostname" 2> /dev/null)" --arg p "$P" "$JQ_DEFS"'
        . as $r | $ARGS.positional[] as $c | $r | conf_sh($c; $h) | to_entries[]
        | select(.key | test("^[A-Za-z_][A-Za-z0-9_]*$"))
        | "\($p)\(if $p == "" then "" else $c + "_" end)\(.key)=\(.value | @sh)"' --args "$@" < "$SYSTEM_JSON"
}

# SIGHUP to dispatcher, avd and record (killall: one process, not a cat for
# every process in /proc, about 0.5 s on the camera)
reload()
{
    killall -HUP dispatcher avd record > /dev/null 2>&1
    return 0
}

case "$1" in
    sync)    sync_conf && gen ;;
    gen)     gen ;;
    page)    cached page "$2" ;;
    set)
        if [ "$2" = "ptz_presets" ]; then
            set_presets
        else
            page_name "$2" && set_keys "[\"$2\"]"
        fi ;;
    setkey)
        [ -n "$2" ] || { log "setkey: no key"; exit 2; }
        jq -cn --arg k "$2" --arg v "$3" '{($k): $v}' | \
            set_keys "$(jq -c '[keys[] | select(. != "_comment")]' "$KEYS")" ;;
    setlogo)
        json_update '.osd.logo = $f' --arg f "$2" || exit 1
        [ -z "$CHANGED" ] || reload ;;
    get|list)
        if [ "$2" = "ptz_presets" ]; then
            cached presets "$1"
        else
            log "$1: only ptz_presets (the pages: avd_conf.sh page)"
            exit 2
        fi ;;
    shell)   shift; cached shell "$@" ;;
    reload)  reload ;;
    *)
        echo "usage: $0 sync|gen|page PAGE|set PAGE|setkey KEY VALUE|setlogo FILE|get|list ptz_presets|shell [-n] SECTION...|reload" >&2
        exit 2 ;;
esac
