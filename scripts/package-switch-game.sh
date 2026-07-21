#!/usr/bin/env bash
# Package a Godot game as a standalone Switch .nro (fused romfs build).
# Run inside the devkitPro container (devkitpro/devkita64) or any env with
# elf2nro + nacptool, from the repo root, after building the engine:
#   scons platform=switch target=release tools=no
#
# Usage:
#   ./scripts/package-switch-game.sh <game.pck> <output.nro> \
#       [--title "My Game"] [--author "Me"] [--version 1.0.0] \
#       [--icon path/to/icon_256x256.jpg] [--elf path/to/godot_elf]
#
# Export the .pck from the Godot 3.6 editor: Project > Export > "Export PCK/ZIP".

set -euo pipefail

DKP="${DEVKITPRO:-/opt/devkitpro}"
ELF2NRO="$DKP/tools/bin/elf2nro"
NACPTOOL="$DKP/tools/bin/nacptool"

PCK="${1:?usage: package-switch-game.sh <game.pck> <output.nro> [options]}"
OUT="${2:?usage: package-switch-game.sh <game.pck> <output.nro> [options]}"
shift 2

TITLE="Godot Game"
AUTHOR="Unknown"
VERSION="1.0.0"
ICON="platform/switch/icon.jpg"
ELF=""

while [[ $# -gt 0 ]]; do
  case "$1" in
    --title)   TITLE="$2"; shift 2 ;;
    --author)  AUTHOR="$2"; shift 2 ;;
    --version) VERSION="$2"; shift 2 ;;
    --icon)    ICON="$2"; shift 2 ;;
    --elf)     ELF="$2"; shift 2 ;;
    *) echo "unknown option: $1" >&2; exit 1 ;;
  esac
done

# Locate the engine ELF if not given (prefer release).
if [[ -z "$ELF" ]]; then
  for c in bin/godot.switch.opt.64 bin/godot.switch.64 bin/godot.switch.opt.debug.64; do
    [[ -f "$c" ]] && ELF="$c" && break
  done
fi
[[ -n "$ELF" && -f "$ELF" ]] || { echo "engine ELF not found in bin/ - build with: scons platform=switch target=release tools=no" >&2; exit 1; }
[[ -f "$PCK" ]] || { echo "pck not found: $PCK" >&2; exit 1; }
[[ -x "$ELF2NRO" && -x "$NACPTOOL" ]] || { echo "elf2nro/nacptool not found under $DKP/tools/bin" >&2; exit 1; }

WORK="$(mktemp -d)"
trap 'rm -rf "$WORK"' EXIT

# 1. NACP metadata (title shown in hbmenu / home menu)
"$NACPTOOL" --create "$TITLE" "$AUTHOR" "$VERSION" "$WORK/game.nacp"

# 2. romfs: the engine auto-loads romfs:/game.pck on boot
mkdir "$WORK/romfs"
cp "$PCK" "$WORK/romfs/game.pck"
cp platform/switch/romfs/applet_splash.rgba.gz "$WORK/romfs/"

# 3. Fuse it all into the NRO
"$ELF2NRO" "$ELF" "$OUT" --icon="$ICON" --nacp="$WORK/game.nacp" --romfsdir="$WORK/romfs"

echo "Packaged: $OUT ($TITLE $VERSION by $AUTHOR)"
echo "Copy it to /switch/ on your SD card, or test via: nxlink -s $OUT"
