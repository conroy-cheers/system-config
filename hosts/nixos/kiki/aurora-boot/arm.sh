# Arm or disarm the Recovery launcher in the stub's Finish Installation.app.
# Only the stub's System volume is written, never the boot files in Preboot.
esp=${ESP:-/boot}
stub=${STUB:-/dev/disk/by-partuuid/0f4ac334-b16a-487f-a3b9-6dc69aaf78f4}
app="/Finish Installation.app/Contents"
core=/System/Library/CoreServices
die() { echo "aurora-launcher: $*" >&2; exit 1; }
fs() { apfuse "$@" "$stub" --volume=1; }
has() { fs cat "$1" > /dev/null 2>&1; }
# put MODE FILE PATH
put() {
  fs create "$1" "$3" > /dev/null
  fs write 0 "$3" < "$2" > /dev/null
  fs cat "$3" | cmp - "$2" || die "$3 did not read back"
}
state() {
  if has /.IAPhysicalMedia && has "$core/SystemVersion-disabled.plist"; then echo armed
  elif has /IAPhysicalMedia-disabled.plist && has "$core/SystemVersion.plist"; then echo disarmed
  else echo inconsistent; fi
}

[ "$(id -u)" = 0 ] || die "run as root"
stub=$(readlink -f "$stub")
case "$(aurora-stub inspect --device "$stub")" in
  *"volume group 456E6635-BB1D-4BCC-AC3E-64A27CD7A1EE"*) ;;
  *) die "$stub is not this Mac's Gravity stub" ;;
esac

case "${1:-}" in
  status) state ;;
  arm)
    [ "$(state)" = disarmed ] || die "the launcher is $(state)"
    backup=${2:?arm needs a backup file for the stub}
    [ ! -e "$backup" ] || die "$backup already exists"
    [ -f "$esp/aurora-convert/recovery.sh" ] || die "run stage-aurora-boot first"
    (umask 077; cp --sparse=always "$stub" "$backup")
    cmp "$stub" "$backup" || die "the stub backup does not match"
    if ! has "$app/MacOS/stage2-launcher.gravity"; then
      put 0755 "$launcher" "$app/MacOS/stage2-launcher.aurora"
      put 0755 "$menu" "$app/Resources/aurora-menu.sh"
      fs mv "$app/MacOS/stage2-launcher" "$app/MacOS/stage2-launcher.gravity"
      fs mv "$app/MacOS/stage2-launcher.aurora" "$app/MacOS/stage2-launcher"
    fi
    fs mv "$core/SystemVersion.plist" "$core/SystemVersion-disabled.plist"
    fs mv /IAPhysicalMedia-disabled.plist /.IAPhysicalMedia
    ;;
  disarm)
    has /IAPhysicalMedia-disabled.plist || fs mv /.IAPhysicalMedia /IAPhysicalMedia-disabled.plist
    has "$core/SystemVersion.plist" || fs mv "$core/SystemVersion-disabled.plist" "$core/SystemVersion.plist"
    if has "$app/MacOS/stage2-launcher.gravity"; then
      fs rm "$app/MacOS/stage2-launcher"
      fs mv "$app/MacOS/stage2-launcher.gravity" "$app/MacOS/stage2-launcher"
      fs rm "$app/Resources/aurora-menu.sh"
    fi
    ;;
  *) echo "usage: aurora-launcher status | arm BACKUP_FILE | disarm" >&2; exit 2 ;;
esac
[ "$1" = status ] || { sync; echo "launcher: $(state)"; }
