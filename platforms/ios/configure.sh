#!/bin/bash
# Usage: bash platforms/ios/configure.sh /path/to/Scene/bistro.gltf [motion-node]
set -euo pipefail
if [[ $# -lt 1 || ! -f "$1" ]]; then
  echo "Expected a .gltf or .glb in a dedicated asset directory" >&2
  exit 2
fi
scene_dir="$(cd "$(dirname "$1")" && pwd -P)"
scene="$(basename "$1")"
root="$(cd "$(dirname "$0")/../.." && pwd -P)"
build="$root/build/ios60"
scale=0.75
cinematic="${HMOBILE_CINEMATIC:-OFF}"
if [[ "$cinematic" == ON ]]; then
  build="$root/build/ios-quality"
  scale=1.0
elif [[ "$cinematic" != OFF ]]; then
  echo "HMOBILE_CINEMATIC expects ON or OFF" >&2
  exit 2
fi
cmake -S "$root" -B "$build" -G Xcode \
  -DCMAKE_SYSTEM_NAME=iOS -DCMAKE_OSX_SYSROOT=iphoneos \
  -DCMAKE_OSX_ARCHITECTURES=arm64 -DCMAKE_OSX_DEPLOYMENT_TARGET=26.0 \
  -DDEMO_ENABLE_METAL4=ON -DDEMO_ENABLE_VULKAN=OFF -DUSE_SLANG=ON \
  -DDEMO_ENABLE_TRACY=OFF -DHMOBILE_APPLE_TILE=ON -DHMOBILE_METALFX=ON -DHMOBILE_DYNAMIC=OFF \
  -DHMOBILE_ENVIRONMENT="${HMOBILE_ENVIRONMENT:-}" \
  -DHMOBILE_CINEMATIC="$cinematic" -DHMOBILE_SCALE="$scale" -DHMOBILE_MOTION_NODE="${2:--1}" \
  -DHMOBILE_SCENE_DIR="$scene_dir" -DHMOBILE_SCENE="$scene"
open "$build/Opticks.xcodeproj"
