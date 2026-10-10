#!/usr/bin/env bash
# One-stop Switch build helper (ported from the Godot 4 port's script).
#
#   scripts/switch-build.sh [scons args...]
#
# First run builds the "godot3-switch-build" Docker image (scons, switch-mesa,
# bison/flex/mako); later runs reuse it. Everything after the script name is
# passed straight to scons. Defaults (override by passing your own):
#   target=release_debug deko3d=yes
# The Godot 3 equivalents of Godot 4's template_debug / template_release are
# release_debug / release.
#
# Examples:
#   scripts/switch-build.sh                          # bin/switch_release_debug.nro, with deko3d
#   scripts/switch-build.sh target=release lto=full  # bin/switch_release.nro
#   scripts/switch-build.sh deko3d=no                # GL-only build
#   scripts/switch-build.sh shell                    # drop into a container shell
#
# Run from anywhere; the repo root is found from the script's location.

set -euo pipefail

IMAGE="godot3-switch-build"
REPO_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
DOCKERFILE="$REPO_DIR/scripts/Dockerfile.switch"

if ! docker info >/dev/null 2>&1; then
    echo "Docker isn't running. Start Docker Desktop and try again." >&2
    exit 1
fi

# Build the image once (or when the Dockerfile changes).
if ! docker image inspect "$IMAGE" >/dev/null 2>&1; then
    echo "==> Building $IMAGE image (first run only)..."
    docker build -t "$IMAGE" -f "$DOCKERFILE" "$REPO_DIR/scripts"
fi

if [[ "${1:-}" == "shell" ]]; then
    exec docker run --rm -it -v "$REPO_DIR:/godot" "$IMAGE" bash
fi

# Defaults, unless the caller set them.
ARGS=("$@")
has_arg() { local k="$1"; for a in "${ARGS[@]+"${ARGS[@]}"}"; do [[ "$a" == "$k="* ]] && return 0; done; return 1; }
has_arg target || ARGS+=("target=release_debug")
has_arg deko3d || ARGS+=("deko3d=yes")

# uam's generated parser sources (needed for deko3d builds); generated once.
PRE=""
if [[ " ${ARGS[*]} " != *" deko3d=no "* && ! -f "$REPO_DIR/thirdparty/uam/generated/glsl/glsl_parser.cpp" ]]; then
    PRE="bash drivers/deko3d/uam_generate.sh && "
fi

JOBS="${JOBS:-$(nproc 2>/dev/null || echo 4)}"
echo "==> scons platform=switch -j$JOBS ${ARGS[*]}"
docker run --rm -it -v "$REPO_DIR:/godot" "$IMAGE" \
    bash -c "${PRE}scons platform=switch -j$JOBS ${ARGS[*]}"
