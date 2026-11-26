#!/usr/bin/env bash
# Run a Godot 3 game on the Switch over nxlink (same interface as the Godot 4
# port's run_game.sh). The .pck must already be on the SD card in sdmc:/godot/.
#
#   ./run_game.sh --game <name> --renderer <deko3d|opengl3>
#
# Output goes to sdmc:/godot/deko3d.log (or opengl3.log), flushed per line.
# Extra engine arguments: GODOT_ARGS="--switch-profile" ./run_game.sh ...

set -euo pipefail

usage() {
    echo "Usage: $0 --game <game> --renderer <deko3d|opengl3> [--nro <path>]"
    exit 1
}

GAME=""
RENDERER=""
NRO="bin/switch_release_debug.nro"
SWITCH_IP="${SWITCH_IP:-192.168.0.29}"

while [[ $# -gt 0 ]]; do
    case "$1" in
        --game)
            GAME="$2"
            shift 2
            ;;
        --renderer)
            RENDERER="$2"
            shift 2
            ;;
        --nro)
            NRO="$2"
            shift 2
            ;;
        *)
            echo "Unknown argument: $1"
            usage
            ;;
    esac
done

[[ -n "$GAME" ]] || usage
[[ -n "$RENDERER" ]] || usage

case "$RENDERER" in
    opengl3)
        RENDERING_DRIVER="opengl3"
        RENDERING_METHOD="gl_compatibility"
        ;;
    deko3d)
        RENDERING_DRIVER="deko3d"
        RENDERING_METHOD="mobile"
        ;;
    *)
        echo "Invalid renderer: $RENDERER"
        echo "Valid values: deko3d, opengl3"
        exit 1
        ;;
esac

# --switch-dksh is accepted for parity with Godot 4 but unused here: Godot 3
# compiles its shaders on the Switch (cached in sdmc:/godot/shadercache/).
nxlink -a "$SWITCH_IP" \
    -s "$NRO" \
    --args "--rendering-driver ${RENDERING_DRIVER} \
            --rendering-method ${RENDERING_METHOD} \
            --main-pack \"sdmc:/godot/${GAME}.pck\" \
            --log-file sdmc:/godot/${RENDERER}.log ${GODOT_ARGS:-}"
