#!/bin/bash
# Build ViroKit for the iOS device and the iOS Simulator and stage the CI artifact.
#
# Output in ios/dist/:
#   ViroKit.framework     the device framework (iphoneos, arm64), as before
#   ViroKit.xcframework   ios-arm64 plus ios-arm64_x86_64-simulator
#   ViroKit.podspec
#
# The simulator pass builds arm64 and x86_64. Apple-silicon simulators run arm64; an app's
# Release simulator build asks for both, and CocoaPods will not pick a slice that lacks one.
# Libraries/*/x86_64 and Libraries/GVRAudioSDK/simulator hold the simulator archives ViroKit
# links (ios/build_ios_simulator_libs.sh made their arm64 slices).
set -euo pipefail
REPO_ROOT="$(cd "$(dirname "$0")/.." && pwd)"
DERIVED="$REPO_ROOT/ios/build/derived-data"
SIMULATOR_ARCHS="${SIMULATOR_ARCHS:-arm64 x86_64}"
cd "$REPO_ROOT/ios"

xcodebuild \
  -workspace ViroRenderer.xcworkspace \
  -scheme ViroKit \
  -sdk iphoneos \
  -configuration Release \
  -derivedDataPath "$DERIVED"

xcodebuild \
  -workspace ViroRenderer.xcworkspace \
  -scheme ViroKit \
  -sdk iphonesimulator \
  -configuration Release \
  -derivedDataPath "$DERIVED" \
  ARCHS="$SIMULATOR_ARCHS" \
  ONLY_ACTIVE_ARCH=NO

DEVICE="$DERIVED/Build/Products/Release-iphoneos/ViroKit.framework"
SIMULATOR="$DERIVED/Build/Products/Release-iphonesimulator/ViroKit.framework"
for framework in "$DEVICE" "$SIMULATOR"; do
  test -s "$framework/ViroKit"
  test -d "$framework/Headers"
done

mkdir -p "$REPO_ROOT/ios/dist"
# Replace the staged frameworks so removed headers cannot survive a rebuild.
rm -rf "$REPO_ROOT/ios/dist/ViroKit.framework" "$REPO_ROOT/ios/dist/ViroKit.xcframework"
ditto "$DEVICE" "$REPO_ROOT/ios/dist/ViroKit.framework"
xcodebuild -create-xcframework \
  -framework "$DEVICE" \
  -framework "$SIMULATOR" \
  -output "$REPO_ROOT/ios/dist/ViroKit.xcframework"
cp ViroKit.podspec "$REPO_ROOT/ios/dist/ViroKit.podspec"
test -s "$REPO_ROOT/ios/dist/ViroKit.framework/ViroKit"
test -f "$REPO_ROOT/ios/dist/ViroKit.xcframework/Info.plist"
