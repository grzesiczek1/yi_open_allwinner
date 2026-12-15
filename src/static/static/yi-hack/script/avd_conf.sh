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
# system.json of before is converted by sync (boot, reset.sh): the old keys of
# system.conf, mqttv4.conf and mqtt_advertise.conf (upper case) moved to their
# sections with the new names (svc_map, mq_map, adv_map), the sections of before of
# the detections moved into detect, the names of before of dispatcher and talkd, the
# options gone deleted (Yi cloud, proxychains, system.free_space: the free space is
# record.min_free...). The old .conf files are no longer read or written.
#
# Usage:
#   avd_conf.sh sync        boot, reset.sh: system.json of before converted, the
#                           defaults (system_defaults.json: first start, new
#                           yi-hack options) missing in system.json added,
#                           hostname written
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

# Conversion of a system.json of before (sync) and the sections for the scripts (shell)
JQ_DEFS='
def d($v; $def): if $v == null then $def else $v end;
# PTZ presets: N -> "name,x,y" (a position without name: presetN), "" = none
def ptz_presets_conf:
  . as $r | reduce range(0; 8) as $i ({};
    ($r.ptz["preset_\($i)"] // "" | tostring) as $p
    | ($r.ptz_presets["\($i)"] // "" | tostring) as $n
    | .["\($i)"] = (if $p == "" then "" else (if $n == "" then "preset\($i)" else $n end) + "," + $p end));
def yn: if . then "yes" else "no" end;
def isyes: . == "yes" or . == true;
# names of before (09/12): section dispatch -> dispatcher (values already in
# dispatcher win), talkd.dispatch -> talkd.dispatcher. Needed before talkd starts:
# with talkd.dispatch (now an unknown option) talkd exits
def name_migrate:
  (if has("dispatch") then
     (.dispatch | if type == "object" then . else {} end) as $o
     | .dispatcher = ($o + (.dispatcher | if type == "object" then . else {} end)) | del(.dispatch)
   else . end)
  | if (.talkd | type) == "object" and (.talkd | has("dispatch")) then
      (if .talkd | has("dispatcher") then . else .talkd.dispatcher = .talkd.dispatch end)
      | del(.talkd.dispatch)
    else . end;
# system.json of before: the sections motion, sound, tracking, detection and web
# moved into detect (values already in detect win); web.force_night_persist and
# daynight.persist deleted (the forced night is always kept)
def det_migrate:
  def mv($from; $to):
    if has($from) then
      (.[$from] | if type == "object" then . else {} end) as $o
      | setpath($to; $o + (getpath($to) // {})) | del(.[$from])
    else . end;
  def put($p; $v): if $v == null or getpath($p) != null then . else setpath($p; $v) end;
  mv("motion"; ["detect", "motion"]) | mv("sound"; ["detect", "sound"])
  | mv("tracking"; ["detect", "tracking"])
  | if has("detection") then
      (.detection | if type == "object" then . else {} end) as $o
      | put(["detect", "zone"]; $o.zone) | put(["detect", "ai", "human"]; $o.human)
      | put(["detect", "ai", "face"]; $o.face) | del(.detection)
    else . end
  | if has("web") then
      (.web | if type == "object" then . else {} end) as $o
      | put(["detect", "ai", "vehicle"]; $o.ai_vehicle_detection)
      | put(["detect", "ai", "animal"]; $o.ai_animal_detection)
      | del(.web)
    else . end
  | del(.daynight.persist)
  | if .osd.watermark == null then
      .osd.watermark = (if (.osd.logo // "") != "" then "image"
                        elif (.osd.text // "") != "" then "text" else "off" end)
    else . end
  | if .osd.position == null then .osd.position = "upper-right" else . end
  | if .osd.time_position == null then .osd.time_position = "upper-left" else . end;
# keys of system.conf of before in their own sections: [old name, section, key, type]
# (b: yes/no <-> true/false, f: 1/0 <-> true/false, n: number, s: string, t: text,
# lines separated by the two characters \n outside and by real newlines in system.json)
def svc_map: [
  ["HTTPD", "network_services", "httpd", "b"],
  ["HTTPD_PORT", "network_services", "httpd_port", "n"],
  ["TELNETD", "network_services", "telnetd", "b"],
  ["SSHD", "network_services", "sshd", "b"],
  ["FTPD", "network_services", "ftpd", "b"],
  ["BUSYBOX_FTPD", "network_services", "busybox_ftpd", "b"],
  ["MDNSD", "network_services", "mdnsd", "b"],
  ["MQTT", "network_services", "mqtt", "b"],
  ["NTPD", "network_services", "ntpd", "b"],
  ["ONVIF", "onvif", "enable", "b"],
  ["ONVIF_WSDD", "onvif", "wsdd", "b"],
  ["ONVIF_PROFILE", "onvif", "profile", "s"],
  ["ONVIF_NETIF", "onvif", "netif", "s"],
  ["ONVIF_AUDIO_BC", "onvif", "audio_bc", "s"],
  ["ONVIF_ENABLE_MEDIA2", "onvif", "enable_media2", "b"],
  ["ONVIF_ENABLE_IMAGING", "onvif", "enable_imaging", "b"],
  ["ONVIF_EMPTY_IF_UNKNOWN", "onvif", "empty_if_unknown", "b"],
  ["ONVIF_FAULT_IF_UNKNOWN", "onvif", "fault_if_unknown", "b"],
  ["ONVIF_FAULT_IF_SET", "onvif", "fault_if_set", "b"],
  ["ONVIF_SYNOLOGY_NVR", "onvif", "synology_nvr", "b"],
  ["FTP_UPLOAD", "ftp_client", "upload", "b"],
  ["FTP_HOST", "ftp_client", "host", "s"],
  ["FTP_DIR", "ftp_client", "dir", "s"],
  ["FTP_DIR_TREE", "ftp_client", "dir_tree", "b"],
  ["FTP_USERNAME", "ftp_client", "username", "s"],
  ["FTP_PASSWORD", "ftp_client", "password", "s"],
  ["FTP_FILE_DELETE_AFTER_UPLOAD", "ftp_client", "file_delete_after_upload", "b"],
  ["RTSP", "rtsp", "enable", "b"],
  ["RTSP_ALT", "rtsp", "alt", "s"],
  ["RTSP_STREAM", "rtsp", "stream", "s"],
  ["RTSP_STI", "rtsp", "sti", "b"],
  ["RTSP_PORT", "rtsp", "port", "n"],
  ["RTSP_USE_SLOT", "rtsp", "use_slot", "b"],
  ["TIMELAPSE", "timelapse", "enable", "b"],
  ["TIMELAPSE_DT", "timelapse", "dt", "s"],
  ["TIMELAPSE_VDT", "timelapse", "vdt", "s"],
  ["TIMELAPSE_FTP", "timelapse", "ftp", "b"],
  ["TIMELAPSE_FTP_SAME_NAME", "timelapse", "ftp_same_name", "b"],
  ["NTP_SERVER", "network_services", "ntp_server", "s"],
  ["STATIC_IP", "network", "static_ip", "s"],
  ["STATIC_MASK", "network", "static_mask", "s"],
  ["STATIC_GW", "network", "static_gw", "s"],
  ["STATIC_DNS1", "network", "static_dns1", "s"],
  ["STATIC_DNS2", "network", "static_dns2", "s"],
  ["WIFI_POWERSAVE", "network", "wifi_powersave", "b"],
  ["VIDEO_ENC", "video", "codec", "s"],
  ["AUDIO_ENC", "audio", "codec", "s"],
  ["WATERMARK", "osd", "watermark", "s"],
  ["WATERMARK_POSITION", "osd", "position", "s"],
  ["WATERMARK_TEXT", "osd", "text", "s"],
  ["WATERMARK_IMAGE", "osd", "logo", "s"],
  ["HOSTNAME", "system", "hostname", "s"],
  ["TIMEZONE", "system", "timezone", "s"],
  ["USERNAME", "system", "username", "s"],
  ["PASSWORD", "system", "password", "s"],
  ["SSH_PASSWORD", "system", "ssh_password", "s"],
  ["SWAP_FILE", "system", "swap_file", "b"],
  ["SWAP_SWAPPINESS", "system", "swap_swappiness", "n"],
  ["KERNEL_TUNING", "system", "kernel_tuning", "b"],
  ["CRONTAB", "system", "crontab", "t"],
  ["DEBUG_LOG", "system", "debug_log", "b"],
  ["SYSLOG_SERVER", "system", "syslog_server", "s"]
];
# keys of system.conf no longer used: Yi cloud; RTSP_AUDIO (the RTSP audio is
# audio.enable and audio.codec of avd); SNAPSHOT, SNAPSHOT_VIDEO, SNAPSHOT_LOW,
# TIME_OSD (no effect); PROXYCHAINSNG (proxychains-ng removed); EVENTS_TIME
# (records are always named in local time); SPEAKER_AUDIO (no effect);
# CUSTOM_WATERMARK (watermark...); FREE_SPACE (record.min_free)
def svc_gone: ["DISABLE_CLOUD", "REC_WITHOUT_CLOUD", "RTSP_AUDIO", "SNAPSHOT", "SNAPSHOT_VIDEO",
  "SNAPSHOT_LOW", "TIME_OSD", "PROXYCHAINSNG", "EVENTS_TIME", "SPEAKER_AUDIO", "CUSTOM_WATERMARK",
  "ONVIF_WM_SNAPSHOT", "FREE_SPACE"];
def svc_old($k): ([svc_map[][0]] | index($k)) != null or (svc_gone | index($k)) != null;
def svc_new($t):
  if $t == "b" then isyes elif $t == "f" then (tostring | IN("1", "yes", "true"))
  elif $t == "n" then (tostring | tonumber? // null)
  elif $t == "t" then tostring | gsub("\\\\n"; "\n") else tostring end;
# new keys of the section system (lower case), not old keys left there
def sys_new: [svc_map[] | select(.[1] == "system") | .[2]];
# $c: object with the old names (any subset) -> new sections; $keep: only missing keys
def svc_set($c; $keep):
  reduce (svc_map[] | select(.[0] as $k | $c | has($k))) as $m (.;
    ($c[$m[0]] | svc_new($m[3])) as $v
    | if $v == null or ($keep and getpath([$m[1], $m[2]]) != null) then .
      else setpath([$m[1], $m[2]]; $v) end);
# old keys left in system (system.json of before): moved out
# (old keys are upper case, new ones lower case: without upper case keys, the usual
# case after the sync of the boot, there is nothing to do; the check is much cheaper)
def svc_migrate($keep):
  if (.system | type) == "object" and (.system | keys | any(. != ascii_downcase)) then
    svc_set(.system; $keep) | .system |= with_entries(select(.key as $k | svc_old($k) | not))
  else . end;
# mqttv4.conf and mqtt_advertise.conf of before: [old name, key, type] (types as in svc_map)
def mq_map: [
  ["MQTT_IP", "ip", "s"],
  ["MQTT_PORT", "port", "n"],
  ["MQTT_TLS", "tls", "f"],
  ["MQTT_CLIENT_ID", "client_id", "s"],
  ["MQTT_USER", "user", "s"],
  ["MQTT_PASSWORD", "password", "s"],
  ["MQTT_PREFIX", "prefix", "s"],
  ["TOPIC_BIRTH_WILL", "topic_birth_will", "s"],
  ["TOPIC_MOTION", "topic_motion", "s"],
  ["TOPIC_MOTION_IMAGE", "topic_motion_image", "s"],
  ["MOTION_IMAGE_DELAY", "motion_image_delay", "n"],
  ["TOPIC_MOTION_FILES", "topic_motion_files", "s"],
  ["TOPIC_SOUND_DETECTION", "topic_sound_detection", "s"],
  ["BIRTH_MSG", "birth_msg", "s"],
  ["WILL_MSG", "will_msg", "s"],
  ["MOTION_START_MSG", "motion_start_msg", "s"],
  ["MOTION_STOP_MSG", "motion_stop_msg", "s"],
  ["AI_HUMAN_DETECTION_MSG", "ai_human_detection_msg", "s"],
  ["AI_VEHICLE_DETECTION_MSG", "ai_vehicle_detection_msg", "s"],
  ["AI_ANIMAL_DETECTION_MSG", "ai_animal_detection_msg", "s"],
  ["BABY_CRYING_MSG", "baby_crying_msg", "s"],
  ["SOUND_DETECTION_MSG", "sound_detection_msg", "s"],
  ["MQTT_KEEPALIVE", "keepalive", "n"],
  ["MQTT_QOS", "qos", "n"],
  ["MQTT_RETAIN_BIRTH_WILL", "retain_birth_will", "f"],
  ["MQTT_RETAIN_MOTION", "retain_motion", "f"],
  ["MQTT_RETAIN_MOTION_IMAGE", "retain_motion_image", "f"],
  ["MQTT_RETAIN_MOTION_FILES", "retain_motion_files", "f"],
  ["MQTT_RETAIN_SOUND_DETECTION", "retain_sound_detection", "f"]
];
def adv_map:
  [["LINK", "link"], ["INFO_GLOBAL", "info_global"], ["CAMERA_SETTING", "camera_setting"],
   ["TELEMETRY", "telemetry"]] as $g
  | [$g[] as [$o, $n]
     | (["ENABLE", "b"], ["BOOT", "b"], ["CRON", "b"], ["CRONTAB", "s"], ["TOPIC", "s"],
        ["RETAIN", "f"], ["QOS", "n"])
     | ["MQTT_ADV_\($o)_\(.[0])", "\($n)_\(.[0] | ascii_downcase)", .[1]]]
  + [(["ENABLE", "b"], ["BOOT", "b"], ["CRON", "b"], ["CRONTAB", "s"], ["MQTT_PREFIX", "s"],
      ["NAME", "s"], ["IDENTIFIERS", "s"], ["MANUFACTURER", "s"], ["MODEL", "s"],
      ["RETAIN", "f"], ["QOS", "n"])
     | ["HOMEASSISTANT_\(.[0])", "homeassistant_\(.[0] | ascii_downcase)", .[1]]];
def cmap($c): if $c == "mqtt" then mq_map elif $c == "mqtt_advertise" then adv_map else [] end;
# where the configuration $c is in system.json
def cpath($c): if $c == "mqtt_advertise" then ["mqtt", "advertise"] else [$c] end;
def map_old($c; $k): ([cmap($c)[][0]] | index($k)) != null;
# $o: object with the old names (any subset) -> keys of the configuration $c;
# $keep: only missing keys
def map_set($c; $o; $keep):
  reduce (cmap($c)[] | select(.[0] as $k | $o | has($k))) as $m (.;
    ($o[$m[0]] | svc_new($m[2])) as $v
    | if $v == null or ($keep and getpath(cpath($c) + [$m[1]]) != null) then .
      else setpath(cpath($c) + [$m[1]]; $v) end);
# system.json of before: old keys left in mqtt converted, the section mqtt_advertise
# (old keys) moved to mqtt.advertise
def mq_migrate($keep):
  (if (.mqtt | type) == "object" and (.mqtt | keys | any(. != ascii_downcase)) then
     .mqtt as $o | map_set("mqtt"; $o; $keep)
     | .mqtt |= with_entries(select(.key as $k | map_old("mqtt"; $k) | not))
   else . end)
  | if has("mqtt_advertise") then
      (.mqtt_advertise | if type == "object" then . else {} end) as $o
      | map_set("mqtt_advertise"; $o; $keep) | del(.mqtt_advertise)
    else . end;
# keys of $d missing in ., also inside the objects (defaults)
def add_missing($d):
  reduce ($d | to_entries[]) as $e (.;
    if has($e.key) | not then .[$e.key] = $e.value
    elif ($e.value | type) == "object" and (.[$e.key] | type) == "object"
    then .[$e.key] |= add_missing($e.value)
    else . end);
# the section $c for the scripts, values as text ($h: etc/hostname, for a hostname
# not yet in system.json); old keys still in system, before the sync of the boot,
# are read as moved (wifi_start.sh reads the network section before system.sh)
def conf_sh($c; $h):
  svc_migrate(true) | mq_migrate(true)
  | if $c == "system" then
      {hostname: $h} + (.system // {} | with_entries(select(.key as $k | (sys_new | index($k)) != null)))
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

# sync: system.json of before converted, the defaults missing added (only the
# sections: a key outside them in the defaults would be a mistake)
sync_conf()
{
    if jq -e 'type == "object"' "$DEFAULTS" > /dev/null 2>&1; then
        cp "$DEFAULTS" "$TMP.defaults"
    else
        echo '{}' > "$TMP.defaults"
    fi
    json_update '
        mq_migrate(true) | det_migrate | svc_migrate(true) | del(.proxychains)
        | name_migrate
        | del(.dispatcher.mux_worker)   # option gone (12/12): the queue /ipc_dispatch_worker of the Yi apps
        | del(.onvif.wm_snapshot)   # option gone: the ONVIF snapshots always have the watermark
        | del(.system.free_space)   # option gone (12/12): the free space is record.min_free
        | if .record.queue == "/ipc_dispatch_6" then .record.queue = "/ipc_dispatch_2" else . end   # record moved from copy 6 to 2 (ipc2file on 3)
        | add_missing($def[0] | with_entries(select(.value | type == "object")))' \
        --slurpfile def "$TMP.defaults"
    # written by avd_conf.sh for proxychains-ng, which is gone
    rm -f "$ETC/proxychains.conf" "$ETC/proxychains.conf.template"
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

# SIGHUP to dispatcher, avd and record
reload()
{
    for D in /proc/[0-9]*; do
        C="$(cat "$D/comm" 2> /dev/null)"
        [ "$C" = "dispatcher" ] || [ "$C" = "avd" ] || [ "$C" = "record" ] || continue
        kill -HUP "${D#/proc/}" 2> /dev/null
    done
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
