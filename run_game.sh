#!/usr/bin/env bash

set -euo pipefail

usage() {
    echo "Usage: $0 --game <game> --renderer <deko3d|opengl3>"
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
        --renderer)
            RENDERER="$2"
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

nxlink -a 192.168.0.33 \
    -s bin/switch_template_debug.nro \
    --args "--rendering-driver ${RENDERING_DRIVER} \
            --rendering-method ${RENDERING_METHOD} \
            --main-pack \"sdmc:/godot/${GAME}.pck\" \
            --switch-dksh \"sdmc:/godot/${GAME}.pck.dksh\" \
            --log-file sdmc:/godot/deko3d.log"
