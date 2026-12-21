# Apple Rive backend — implementation track

## Runtime build foundation

The vendored Rive runtime already contains its native Metal renderer and platform-specific shader generation for iOS and visionOS (RIVE_IOS, RIVE_XROS). The Android-only entry point under android/rive must not be reused for Apple: it forces Android ABI flags and RIVE_ANDROID.

This change adds an Apple-specific Premake entry point and scripts/build-rive-runtime-apple.sh. On a macOS host with Xcode installed, the script builds the Rive renderer for iOS device and visionOS device, then combines the Rive static archives into one archive per platform.

Run:

```sh
bash scripts/build-rive-runtime-apple.sh
```

Outputs are written under apple/rive/out/ and are generated artifacts.

## Important: this is not yet a ViroKit integration

Producing the Rive Metal runtime archives is the first native build gate, not proof that a Rive object is drawable in a Viro scene. The current iOS renderer uses its OpenGL driver; the visionOS renderer uses VRODriverVisionOS on Metal. The ViroCore Xcode project does not currently compile the Rive runtime or its Metal renderer, and no Apple Rive scene host is registered in the renderer.

Remaining gates:

1. Link the platform-matched archive into the ViroKit iOS and visionOS products and verify generated metallib/shader symbols.
2. Implement a renderer-owned Rive content object that renders into a Viro texture/material with correct frame-command-buffer ordering and resource lifetime. It must participate in normal scene depth, transforms and hit-testing; a UIKit/AppKit view or an unrelated compositor surface is not an acceptable substitute.
3. Route asset loading, artboard/state-machine/view-model bindings, pointer events, pause/resume and teardown through a narrow native API.
4. Add iOS OpenGL and visionOS Metal device/simulator builds, runtime tests, and visual/input captures before enabling the API by default.

Until those gates pass, Apple Rive remains unsupported by the native scene integration. The Android Surface and OpenXR texture-ring routes remain unchanged.
