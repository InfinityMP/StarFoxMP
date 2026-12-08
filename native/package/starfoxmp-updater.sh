#!/bin/sh
# StarFoxMP's updater on Linux. online/update.c starts this script (sh starfoxmp-updater.sh --version ...); the work is
# the program beside it, starfoxmp-updater (native/src/common/updater/updater.c, built by native/build_plugin.py). A
# zip taken apart by hand may have lost the program's mode: it is given back here.
here=$(cd "$(dirname "$0")" && pwd) || exit 6
[ -x "$here/starfoxmp-updater" ] || chmod +x "$here/starfoxmp-updater" || exit 6
exec "$here/starfoxmp-updater" "$@"
