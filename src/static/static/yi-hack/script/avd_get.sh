# avd_get.sh - the settings of system.json for the yi-hack scripts (sourced with ".")
#
#   conf_load SECTION...  reads the keys of the sections of system.json (system,
#                       mqtt, mqtt_advertise = mqtt.advertise, network_services,
#                       network, onvif, ftp_client, rtsp, timelapse, record, ...),
#                       with one jq for all, into the shell variables
#                       AVD_<SECTION>_<key>; system also has hostname
#   conf_get SECTION KEY  prints a setting read by conf_load ("" if missing)
#   conf_true SECTION KEY true if the setting is true
#
# Names and values of system.json, booleans as true/false (see avd_conf.sh). A
# script that runs for a long time calls conf_load again to see the changes.

AVD_CONF_SH="${AVD_CONF_SH:-/tmp/sd/yi-hack/script/avd_conf.sh}"

conf_load()
{
    eval "$(sh "$AVD_CONF_SH" shell "$@")"
}

conf_get()
{
    case "$1:$2" in
        :*|*:|*[!A-Za-z0-9_:]*|*:*:*) return 1 ;;
    esac
    eval "printf '%s\n' \"\${AVD_$1_$2}\""
}

conf_true()
{
    case "$(conf_get "$1" "$2")" in
        true|yes) return 0 ;;
    esac
    return 1
}
