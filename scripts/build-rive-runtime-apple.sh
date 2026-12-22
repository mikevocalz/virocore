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

# Premake is a host tool even when it emits iOS/visionOS targets. Do not inherit
# CC/CXX/SDKROOT from Homebrew, an Android NDK, or a caller's cross-build shell:
# bootstrap with Xcode's macOS host toolchain, then let Premake select the
# requested Apple target SDK for the generated project.
HOST_SDKROOT="$(xcrun --sdk macosx --show-sdk-path)"
HOST_CC="$(xcrun --sdk macosx --find clang)"
HOST_CXX="$(xcrun --sdk macosx --find clang++)"
export SDKROOT="$HOST_SDKROOT"
export CC="$HOST_CC"
export CXX="$HOST_CXX"

# Same modules as the Android build (scripts/build-rive-runtime.sh, docs/RIVE_RUNTIME.md).
# Without this build_rive.sh uses its own defaults, which compile the renderer against the
# rive_decoders library: apple/rive/premake5.lua does not build it, so the combined archive
# would carry an undefined rive::Bitmap::decode.
VIRO_RIVE_PREMAKE_ARGS="--with_rive_text --with_rive_layout --no-rive-decoders"

build_archive() {
  local platform="$1"
  local output="$2"
  local build_dir="$PREMAKE_DIR/out/$output"
  local archive="$build_dir/libviro_rive_runtime.a"
  local libs=(
    "$build_dir/librive_pls_renderer.a"
    "$build_dir/librive.a"
    "$build_dir/librive_harfbuzz.a"
    "$build_dir/librive_sheenbidi.a"
    "$build_dir/librive_yoga.a"
  )

  # Rive's build script uses the current working directory for premake5.lua
  # and RIVE_OUT. Separate output directories prevent ios/xros argument reuse.
  (
    cd "$PREMAKE_DIR"
    env -u RIVE_OS -u RIVE_VARIANT -u RIVE_ARCH -u RIVE_CONFIG \
      -u RIVE_BUILD_SYSTEM -u RIVE_CLEAN \
      RIVE_PREMAKE_ARGS="$VIRO_RIVE_PREMAKE_ARGS" \
      SDKROOT="$HOST_SDKROOT" CC="$HOST_CC" CXX="$HOST_CXX" RIVE_OUT="out/$output" \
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
