# Put Aurora's boot files on the ESP beside Gravity's. Prints the plan only,
# unless --commit is given. Never writes m1n1/boot.bin or the Apple stub.
esp=${ESP:-/boot}
stub=${STUB:-/dev/disk/by-partuuid/0f4ac334-b16a-487f-a3b9-6dc69aaf78f4}
pinned=${PINNED:-$(readlink -f /run/booted-system)}
gcroot=${GCROOT:-/nix/var/nix/gcroots/kiki-gravity-rollback}
backup=
commit=

while [ $# -gt 0 ]; do
  case "$1" in
    --commit) commit=1 ;;
    --backup) backup=${2:?--backup needs a directory}; shift ;;
    *) echo "usage: stage-aurora-boot [--backup DIR] [--commit]" >&2; exit 2 ;;
  esac
  shift
done
die() { echo "stage-aurora-boot: $*" >&2; exit 1; }

[ "$(id -u)" = 0 ] || die "run as root"
[ -s "$esp/m1n1/boot.bin" ] || die "$esp has no Gravity m1n1/boot.bin"
[ -s "$esp/vendorfw/firmware.cpio" ] || die "$esp has no vendor firmware"
[ -s "$pinned/kernel" ] && [ -s "$pinned/initrd" ] || die "$pinned is not a system"
case "$(readlink -f "$pinned/kernel")" in
  *gravity*) ;;
  *) die "$pinned does not run Gravity's kernel, so it cannot be the rollback" ;;
esac
(cd "$files" && sha256sum --quiet -c SHA256SUMS) || die "the built boot files are damaged"
if [ -e "$esp/m1n1/boot-ctxr.bin" ] && ! cmp -s "$files/boot-ctxr.bin" "$esp/m1n1/boot-ctxr.bin"; then
  die "$esp/m1n1/boot-ctxr.bin already exists with other contents"
fi

work=$(mktemp -d)
trap 'rm -rf -- "${work:?}"' EXIT
apfuse cat "/Finish Installation.app/Contents/Resources/boot.bin" "$stub" --volume=1 > "$work/gravity-stage1.bin"
echo "$gravitySha256  $work/gravity-stage1.bin" | sha256sum --quiet -c - ||
  die "the Stage 1 on the stub is not the Gravity one this was prepared for"

need=$(( ($(stat -Lc %s "$files/aura-stage1.macho") + $(stat -Lc %s "$files/boot-ctxr.bin") \
  + $(stat -Lc %s "$pinned/kernel") + $(stat -Lc %s "$pinned/initrd")) / 1048576 + 200 ))
free=$(( $(stat -f -c '%a * %S' "$esp") / 1048576 ))
[ "$free" -ge "$need" ] || die "$esp has $free MiB free and this needs $need MiB"

echo "ESP:              $esp ($free MiB free, $need needed)"
echo "Aurora Stage 2:   $esp/m1n1/boot-ctxr.bin"
echo "Recovery files:   $esp/aurora-convert/"
echo "Gravity rollback: $pinned"
echo "  boot entry:     $esp/loader/entries/gravity-nixos.conf"
echo "  kept by:        $gcroot"
echo "Backup:           ${backup:-none given (--backup DIR)}"
if [ -z "$commit" ]; then
  echo "Checks passed. Nothing was written. Add --commit to write."
  exit 0
fi
[ -n "$backup" ] || die "--commit needs --backup DIR"
[ ! -e "$backup" ] || die "$backup already exists"

mkdir -p "$backup"
chmod 700 "$backup"
tar -C "$esp" -cf "$backup/esp.tar" .
tar -C "$esp" -df "$backup/esp.tar" || die "the ESP backup does not match"
cp "$work/gravity-stage1.bin" "$backup/"
(cd "$backup" && sha256sum esp.tar gravity-stage1.bin > SHA256SUMS)

# Write beside the target, check it, then rename.
put() {
  cp -- "$1" "$2.tmp"
  sync -f "$2.tmp"
  cmp -- "$1" "$2.tmp"
  mv -- "$2.tmp" "$2"
}
mkdir -p "$esp/aurora-convert" "$esp/gravity-nixos"
ln -sfn "$pinned" "$gcroot"
put "$pinned/kernel" "$esp/gravity-nixos/linux.efi"
put "$pinned/initrd" "$esp/gravity-nixos/initrd"
cat > "$work/entry" <<ENTRY
title Gravity NixOS (rollback, needs Gravity's Stage 1)
sort-key y_gravity
linux /gravity-nixos/linux.efi
initrd /gravity-nixos/initrd
options init=$pinned/init $(cat "$pinned/kernel-params")
ENTRY
put "$work/entry" "$esp/loader/entries/gravity-nixos.conf"

md5() { md5sum "$1" | cut -d' ' -f1; }
sed -e "s/@auroraMd5@/$(md5 "$files/aura-stage1.macho")/" \
  -e "s/@stage2Md5@/$(md5 "$files/boot-ctxr.bin")/" \
  -e "s/@gravityMd5@/$(md5 "$work/gravity-stage1.bin")/" "$recovery" > "$work/recovery.sh"
put "$work/recovery.sh" "$esp/aurora-convert/recovery.sh"
put "$files/enroll-stage1.sh" "$esp/aurora-convert/enroll-stage1.sh"
put "$files/aura-stage1.macho" "$esp/aurora-convert/aura-stage1.macho"
put "$work/gravity-stage1.bin" "$esp/aurora-convert/gravity-stage1.bin"
put "$files/boot-ctxr.bin" "$esp/m1n1/boot-ctxr.bin"
sync -f "$esp"
echo "Staged. Gravity still boots as before. Copy $backup to another machine."
