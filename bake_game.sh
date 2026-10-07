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

RENDERING_DRIVER="vulkan"
RENDERING_METHOD="mobile"

./bin/godot.linuxbsd.editor.x86_64 \
    --rendering-driver ${RENDERING_DRIVER} \
    --rendering-method ${RENDERING_METHOD} \
    --main-pack "${GAME}" \
    --deko3d-capture "${GAME}.dksh" \
    --log-file "${GAME}_capture.log" \
    2>&1
