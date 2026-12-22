#!/bin/bash
# Run from the Terminal in Recovery (1TR). recoveryOS has bash 3.2 and few tools.
#   bash recovery.sh check       check everything, change nothing
#   bash recovery.sh enroll      enroll Aurora's Stage 1
#   bash recovery.sh rollback    enroll Gravity's Stage 1 again
case "$0" in */*) cd "${0%/*}" || exit 1 ;; esac
volume=${VOLUME:-Gravity Linux}
AURORA_MD5=@auroraMd5@
GRAVITY_MD5=@gravityMd5@
STAGE2_MD5=@stage2Md5@
esp=${PWD%/*}

stage2_ok() {
    if [ "$(md5 -q "$esp/m1n1/boot-ctxr.bin")" != "$STAGE2_MD5" ]; then
        echo "STOPPED: $esp/m1n1/boot-ctxr.bin is missing or damaged. Nothing was changed."
        exit 1
    fi
    echo "  ok  Aurora's Stage 2"
}
# Which system the boot menu starts by default, matching the enrolled Stage 1.
set_default() {
    local conf
    conf=$(sed "s|^default .*|default $1|" "$esp/loader/loader.conf") && [ -n "$conf" ] &&
        printf '%s\n' "$conf" > "$esp/loader/loader.conf"
    sync
}
enroll_aurora() {
    bash enroll-stage1.sh "$@" --compress --keep gravity-stage1.bin "$GRAVITY_MD5" \
        "$volume" aura-stage1.macho "$AURORA_MD5"
}

case "$1" in
    check) stage2_ok; enroll_aurora --check ;;
    enroll) stage2_ok; enroll_aurora ;;
    rollback)
        bash enroll-stage1.sh --raw --no-rollback "$volume" gravity-stage1.bin "$GRAVITY_MD5" || exit 1
        set_default gravity-nixos.conf
        echo "The boot menu should now start Gravity NixOS (rollback). If not, choose it there." ;;
    *) echo "usage: bash recovery.sh check|enroll|rollback"; exit 2 ;;
esac
