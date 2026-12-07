#!/bin/bash
#   ./build.sh host       build and run the self-test in Docker, on Mesa's software Vulkan (lavapipe)
#   ./build.sh toolchain  once: PS5 payload SDK, RADV and signing tool into a Docker volume (1-2 h)
#   ./build.sh ps5        build the example title into dist/<TITLE_ID>
# Options (also read from local.env): BUILD_VOLUME, BUILD_IMAGE
set -euo pipefail
HERE=$(cd "$(dirname "$0")" && pwd)
[ -f "$HERE/local.env" ] && source "$HERE/local.env"
STEP=${1:-host}
case $STEP in host) script=host ;; toolchain) script=toolchain ;; ps5) script=example ;; *) echo "error: unknown step '$STEP' (host, toolchain, ps5)" >&2; exit 1 ;; esac
IMAGE=${BUILD_IMAGE:-glesgpups5-build} VOLUME=${BUILD_VOLUME:-glesgpups5-build-data} NAME=glesgpups5
docker info > /dev/null 2>&1 || { echo "error: Docker is not running." >&2; exit 1; }
docker image inspect "$IMAGE" > /dev/null 2>&1 || docker build -q -t "$IMAGE" "$HERE/docker" > /dev/null
docker rm -f "$NAME" > /dev/null 2>&1 || true
docker run -d --name "$NAME" -v "$VOLUME":/build -v "$HERE":/work "$IMAGE" sleep infinity > /dev/null
trap 'docker rm -f "$NAME" > /dev/null 2>&1 || true' EXIT
docker exec -e VOL=/build "$NAME" bash "/work/tools/container/$script.sh"
