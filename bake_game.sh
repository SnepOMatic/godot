#!/usr/bin/env bash

set -euo pipefail

usage() {
    echo "Usage: $0 --game <game>"
    exit 1
}

GAME=""
RENDERER=""
RENDERING_DRIVER=""
RENDERING_METHOD=""

while [[ $# -gt 0 ]]; do
    case "$1" in
        --game)
            GAME="$2"
            shift 2
            ;;
        *)
            echo "Unknown argument: $1"
            usage
            ;;
    esac
done

[[ -n "$GAME" ]] || usage

# Android exports: repack the APK's assets/ tree into a .pck next to it (once, or
# when the APK is newer), then bake/run that. The .pck is also what goes on the SD
# card, so the shader hashes match on device.
if [[ "$GAME" == *.apk ]]; then
    PCK="${GAME%.apk}.pck"
    if [[ ! -f "$PCK" || "$GAME" -nt "$PCK" ]]; then
        python3 "$(dirname "$0")/scripts/apk_to_pck.py" "$GAME" "$PCK"
    fi
    GAME="$PCK"
fi

# Godot 3 packs (pack format v1) need no bake: the Godot 3 port compiles its
# shaders on the Switch (cached in sdmc:/godot/shadercache/). Baking them with this
# Godot 4 editor would only produce an unusable Godot 4 shader pack.
if [[ "$(head -c 8 "$GAME" | od -An -tu4 -j4 | tr -d ' ')" == "1" ]]; then
    echo "$GAME is a Godot 3 pack: nothing to bake. Copy it to sdmc:/godot/ and run it with the Godot 3 build."
    exit 0
fi

RENDERING_DRIVER="vulkan"
RENDERING_METHOD="mobile"

./bin/godot.linuxbsd.editor.x86_64 \
    --rendering-driver ${RENDERING_DRIVER} \
    --rendering-method ${RENDERING_METHOD} \
    --main-pack "${GAME}" \
    --deko3d-capture "${GAME}.dksh" \
    --log-file "${GAME}_capture.log" \
    2>&1
