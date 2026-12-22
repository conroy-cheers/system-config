#!/bin/sh
# Replaces MacOS/stage2-launcher in the stub's Finish Installation.app.
dir="$(cd "$(dirname "$0")" && pwd)"
/bin/launchctl stop com.apple.InstallerProgress >/dev/null 2>&1
/usr/bin/killall "Installer Progress" launchprogresswindow >/dev/null 2>&1
exec /System/Applications/Utilities/Terminal.app/Contents/MacOS/Terminal "$dir/../Resources/aurora-menu.sh"
