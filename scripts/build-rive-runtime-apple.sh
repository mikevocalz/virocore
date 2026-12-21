#!/usr/bin/env bash
# Build Rive's native Metal renderer archives for Apple device targets.
# This deliberately stops at producing deterministic static archives. ViroKit
# must link these archives and compile the Viro Rive host before Apple Rive can
# be advertised as runtime-ready.
set -euo pipefail

ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
RIVE_RUNTIME="$ROOT/ViroRenderer/rive-runtime"
RIVE_BUILD="$RIVE_RUNTIME/build/build_rive.sh"
PREMAKE_DIR="$ROOT/apple/rive"

if [[ "$(uname -s)" != "Darwin" ]]; then
  echo "error: Apple Rive builds require macOS and Xcode." >&2
  exit 2
fi
if ! command -v xcrun >/dev/null 2>&1; then
  echo "error: xcrun not found; install Xcode and select its command-line tools." >&2
  exit 2
fi

build_archive() {
  local platform="$1"
  local output="$2"
  local build_dir="$PREMAKE_DIR/out/$output"
  local archive="$build_dir/libviro_rive_runtime.a"
  local libs=(
    "$build_dir/lib rive_pls_renderer.a"
    "$build_dir/lib rive.a"
    "$build_dir/lib rive_harfbuzz.a"
    "$build_dir/lib rive_sheenbidi.a"
    "$build_dir/lib rive_yoga.a"
  )

  # Rive's build script uses the current working directory for premake5.lua
  # and RIVE_OUT. Separate output directories prevent ios/xros argument reuse.
  (
    cd "$PREMAKE_DIR"
    env -u RIVE_PREMAKE_ARGS RIVE_OUT="out/$output" \
      "$RIVE_BUILD" "$platform" release
  )

  local lib
  for lib in "${libs[@]}"; do
    if [[ ! -f "$lib" ]]; then
      echo "error: expected Rive archive not produced: $lib" >&2
      exit 1
    fi
  done

  xcrun libtool -static -o "$archive" "${libs[@]}"
  xcrun ranlib "$archive"
  echo "Built $archive"
}

build_archive ios ios-device
build_archive xros visionos-device
