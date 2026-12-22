#!/bin/sh
# The menu that Finish Installation.app opens in Recovery. It runs
# aurora-convert/recovery.sh from the ESP. It stays armed after use, so the
# same menu can undo the conversion.
esp_uuid=@espPartUuid@
res="$(cd "$(dirname "$0")" && pwd)"
VOLUME="$(cd "$res/../../.." && pwd)"
export VOLUME
shell() {
    echo
    echo "Opening a shell. Type reboot to restart."
    exec /bin/bash
}

printf '\033[2J\033[H'
echo "Kiki Linux boot setup"
echo
/usr/sbin/diskutil mount "$esp_uuid" >/dev/null 2>&1
esp="$(/usr/sbin/diskutil info "$esp_uuid" | /usr/bin/awk -F': *' '/Mount Point:/{print $2; exit}')"
if [ -z "$esp" ] || [ ! -f "$esp/aurora-convert/recovery.sh" ]; then
    echo "Cannot find aurora-convert on the EFI partition ($esp_uuid)."
    shell
fi

while :; do
    echo
    echo "  1  Switch to Aurora"
    echo "  2  Go back to Gravity"
    echo "  3  Check only, change nothing"
    echo "  4  Make this the startup disk and shut down (if Recovery is not paired)"
    echo "  5  Shell"
    echo "  6  Restart"
    printf 'Choose: '
    read -r choice || shell
    case "$choice" in
        1) action=enroll ;;
        2) action=rollback ;;
        3) action=check ;;
        4)
            /usr/sbin/bless --setBoot --mount "$VOLUME" && /sbin/shutdown -h now
            continue ;;
        5) shell ;;
        6) /sbin/reboot; exit ;;
        *) continue ;;
    esac
    if /bin/bash "$esp/aurora-convert/recovery.sh" "$action" && [ "$action" != check ]; then
        echo
        echo "Finished. Choose 6 to restart."
    fi
done
