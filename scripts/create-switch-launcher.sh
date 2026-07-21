#!/usr/bin/env bash
# Build the "Godot Loader" NRO: the engine plus the launcher UI packed into
# romfs as game.pck. The launcher scans sdmc:/godot/ for .pck/.zip/.apk games
# and boots the selection via --main-pack relaunch.
#
# Run inside the devkitPro container from the repo root, after:
#   scons platform=switch target=release tools=no
#
# Usage: ./scripts/create-switch-launcher.sh [output.nro]

set -euo pipefail

DKP="${DEVKITPRO:-/opt/devkitpro}"
OUT="${1:-godot-loader.nro}"

ELF=""
for c in bin/godot.switch.opt.64 bin/godot.switch.64 bin/godot.switch.opt.debug.64; do
  [[ -f "$c" ]] && ELF="$c" && break
done
[[ -n "$ELF" ]] || { echo "engine ELF not found in bin/ - build first" >&2; exit 1; }

WORK="$(mktemp -d)"
trap 'rm -rf "$WORK"' EXIT

mkdir "$WORK/romfs"
python3 scripts/make_pck.py misc/switch_launcher "$WORK/romfs/game.pck"
cp platform/switch/romfs/applet_splash.rgba.gz "$WORK/romfs/"

"$DKP/tools/bin/nacptool" --create "Godot Loader" "SnepOMatic" "3.6.0" "$WORK/loader.nacp"
"$DKP/tools/bin/elf2nro" "$ELF" "$OUT" --icon=platform/switch/icon.jpg --nacp="$WORK/loader.nacp" --romfsdir="$WORK/romfs"

echo "Built $OUT"
echo "Copy it to /switch/ on your SD card, and put games in /godot/ (.pck, .zip or .apk)."
