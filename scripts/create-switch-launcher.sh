#!/usr/bin/env bash
# Build the "Godot Loader" NRO: the engine plus the launcher UI packed into
# romfs as game.pck. The launcher scans sdmc:/godot/ for .pck/.zip/.apk games
# and boots the selection via the matching runtime (godot3.nro / godot4.nro).
#
# Run inside the devkitPro container from the repo root, after:
#   scons platform=switch target=template_release module_launcher_utils_enabled=yes
#
# Usage: ./scripts/create-switch-launcher.sh [output.nro]

set -euo pipefail

DKP="${DEVKITPRO:-/opt/devkitpro}"
OUT="${1:-godot-loader.nro}"

ELF=""
for c in bin/godot.switch.template_release.arm64 bin/godot.switch.template_debug.arm64 \
         bin/godot.switch.template_release.dev.arm64 bin/godot.switch.template_debug.dev.arm64; do
  [[ -f "$c" ]] && ELF="$c" && break
done
if [[ -z "$ELF" ]]; then
  # Fallback: any godot.switch.* ELF in bin/ (not the .nro).
  for c in bin/godot.switch.*; do
    [[ -f "$c" && "$c" != *.nro ]] && ELF="$c" && break
  done
fi
if [[ -z "$ELF" ]]; then
  echo "engine ELF not found in bin/ - build first" >&2
  echo "Run: scons platform=switch target=template_release module_launcher_utils_enabled=yes" >&2
  echo "Expected: bin/godot.switch.template_release.arm64" >&2
  ls -la bin/ 2>/dev/null || true
  exit 1
fi

WORK="$(mktemp -d)"
trap 'rm -rf "$WORK"' EXIT

mkdir "$WORK/romfs"
python3 scripts/make_pck.py misc/switch_launcher "$WORK/romfs/game.pck"
cp platform/switch/romfs/applet_splash.rgba.gz "$WORK/romfs/"

"$DKP/tools/bin/nacptool" --create "Godot Loader" "SnepOMatic" "4.7.0" "$WORK/loader.nacp"
"$DKP/tools/bin/elf2nro" "$ELF" "$OUT" --icon=platform/switch/icon.jpg --nacp="$WORK/loader.nacp" --romfsdir="$WORK/romfs"

echo "Built $OUT"
echo "Copy it to sdmc:/switch/ on your SD card."
echo ""
echo "Runtime NROs (build WITHOUT module_launcher_utils_enabled):"
echo "  godot4.nro  <- bin/switch_template_release.nro from a normal template build"
echo "  godot3.nro  <- 3.6.0 branch template (separate build)"
echo "Copy both to sdmc:/switch/."
echo ""
echo "Put games in sdmc:/godot/ (.pck, .zip or .apk)."
