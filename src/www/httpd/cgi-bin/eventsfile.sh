#!/bin/sh

YI_HACK_PREFIX="/tmp/sd/yi-hack"

HOMEVER=$(cat /home/homever)
HV=${HOMEVER:0:2}

validateRecDir()
{
    if [ "${#1}" != "14" ]; then
        DIR = "none"
    fi
    if [ "Y${1:4:1}" != "YY" ] ; then
        DIR = "none"
    fi
    if [ "M${1:7:1}" != "MM" ] ; then
        DIR = "none"
    fi
    if [ "D${1:10:1}" != "DD" ] ; then
        DIR = "none"
    fi
    if [ "H${1:13:1}" != "HH" ] ; then
        DIR = "none"
    fi
}

fbasename()
{
    echo ${1:0:$((${#1} - 4))}
}

. $YI_HACK_PREFIX/www/cgi-bin/validate.sh

if ! $(validateQueryString $QUERY_STRING); then
    printf "Content-type: application/json\r\n\r\n"
    printf "{\n"
    printf "\"%s\":\"%s\"\\n" "error" "true"
    printf "}"
    exit
fi

DIR="none"

CONF="$(echo $QUERY_STRING | cut -d'=' -f1)"
VAL="$(echo $QUERY_STRING | cut -d'=' -f2)"

if [ "$CONF" == "dirname" ]; then
     DIR=$VAL
fi

validateRecDir $DIR

if [ "$DIR" == "none" ] ; then
    printf "Content-type: application/json\r\n\r\n"
    printf "{\n"
    printf "\"%s\":\"%s\"\\n" "error" "true"
    printf "}"
    exit
fi

DIRS00="${DIR:0:4}-${DIR:5:2}-${DIR:8:2} ${DIR:11:2}:00"
# folders named in local time (record)
DIRS00E=$(date -d "$DIRS00" +"%s")
DIRL=$(date +%YY%mM%dD%HH -d "@$DIRS00E")

printf "Content-type: application/json\r\n\r\n"

printf "{"
printf "\"%s\":\"%s\",\\n" "error" "false"
printf "\"date\":\"${DIRL:0:4}-${DIRL:5:2}-${DIRL:8:2}\",\n"
printf "\"records\":[\n"

# names (record): 2 letters of the event (MD, PD...; none in older files) and
# mmMssSdd.mp4; newest first, sorted by the time, not by the letters
FILES=$(ls /tmp/sd/record/$DIR | awk '{ k = $0; sub(/^[A-Z][A-Z]/, "", k) }
    k ~ /^[0-9][0-9]M[0-9][0-9]S[0-9][0-9]\.mp4$/ { print k " " $0 }' | sort -r | cut -d ' ' -f 2)
COUNT=$(echo "$FILES" | grep -c mp4)
IDX=1
for f in $FILES; do
    base_name=$(fbasename "$f")
    if [ -f /tmp/sd/record/$DIR/$base_name.jpg ] && [ -s /tmp/sd/record/$DIR/$base_name.jpg ]; then
        thumbbasename="$base_name.jpg"
    else
        thumbbasename=""
    fi
    EV=""
    CODE=""
    t="$f"
    if [ ${#f} == 14 ]; then
        CODE="${f:0:2}"
        # 1st letter: the event; 2nd: D first file of the event, C the next
        # ones (split at the minutes); CR mode always
        case "${f:0:1}" in
            M) EV="Motion" ;;
            P) EV="Person" ;;
            A) EV="Animal" ;;
            V) EV="Vehicle" ;;
            S) EV="Sound" ;;
            B) EV="Baby crying" ;;
            C) EV="Continuous" ;;
            *) EV="${f:0:2}" ;;
        esac
        if [ "${f:1:1}" == "C" ] && [ "${f:0:1}" != "C" ]; then
            EV="$EV continuation"
        fi
        EV="$EV"
        t="${f:2}"
    fi
    printf "{\n"
    printf "\"%s\":\"%s\",\n" "time" "${DIRL:11:2}:${t:0:2}:${t:3:2}"
    printf "\"%s\":\"%s\",\n" "duration" "${t:6:2} s"
    printf "\"%s\":\"%s\",\n" "event" "$EV"
    printf "\"%s\":\"%s\",\n" "filename" "$f"
    printf "\"%s\":\"%s\",\n" "code" "$CODE"
    printf "\"%s\":\"%s\"\n" "thumbfilename" "$thumbbasename"
    if [ "$IDX" == "$COUNT" ]; then
        printf "}\n"
    else
        printf "},\n"
    fi
    IDX=$(($IDX+1))
done

printf "]}\n"
