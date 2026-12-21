#!/usr/bin/env bash
# Gravity's GRUB sources /nixos/menu.cfg on the internal ESP. The external
# Thunderbolt disk is inaccessible to GRUB, including its ext4 /boot.
set -euo pipefail
esp=$1
system=$(realpath "$2")
[[ $(findmnt -n -o UUID --mountpoint "$esp") == 8576-A8E9 ]]
[[ $system == /nix/store/*-nixos-system-kiki-linux-* && -x $system/init ]]

mkdir -p "$esp/nixos"
cd "$esp/nixos"
exec 9>.lock
flock 9

# Alternate slots so an interrupted copy leaves the current entry usable.
slot=a
if [[ -f menu.cfg ]]; then
    read -r marker < menu.cfg
    case "$marker" in
        '# a') slot=b ;;
        '# b') slot=a ;;
        *) echo 'Unrecognized Kiki GRUB fragment' >&2; exit 1 ;;
    esac
fi
mkdir -p "$slot"
cp -L --remove-destination "$system/kernel" "$slot/linux"
cp -L --remove-destination "$system/initrd" "$slot/initrd"
params=$(cat "$system/kernel-params")
cat >menu.new <<MENU
# $slot
menuentry 'NixOS - Kiki (Thunderbolt SSD)' --id kiki-linux {
  linux /nixos/$slot/linux init=$system/init $params
  initrd /nixos/$slot/initrd
}
set default=kiki-linux
MENU
sync -f .
mv -f menu.new menu.cfg
sync -f .
