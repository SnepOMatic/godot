#!/usr/bin/env bash
# One-stop Switch build helper.
#
#   scripts/switch-build.sh [scons args...]
#
# First run builds the "godot-switch-build" Docker image (scons + switch-mesa
# baked in); later runs reuse it. Everything after the script name is passed
# straight to scons.
#
# Examples:
#   scripts/switch-build.sh                         # platform=switch, default target
#   scripts/switch-build.sh -j8 target=template_release
#   scripts/switch-build.sh shell                   # drop into a container shell
#
# Run from the repo root (the folder containing SConstruct).

set -euo pipefail

IMAGE="godot-switch-build"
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

JOBS="${JOBS:-$(nproc 2>/dev/null || echo 4)}"
echo "==> scons platform=switch -j$JOBS $*"
docker run --rm -it -v "$REPO_DIR:/godot" "$IMAGE" \
    scons platform=switch -j"$JOBS" "$@"
