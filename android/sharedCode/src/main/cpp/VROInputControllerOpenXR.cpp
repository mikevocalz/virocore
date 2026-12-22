// VROInputControllerOpenXR.cpp
// ViroRenderer
//
// Copyright © 2026 ReactVision. All rights reserved.
// MIT License — see LICENSE file.

#include "VROInputControllerOpenXR.h"
#include "VROInputButtonState.h"
#include "VROOpenXRSimpleControllerBindings.h"
#include <android/log.h>
#include <cmath>
#include <algorithm>
#include "VROLog.h"
#include "VROInputPresenterOpenXR.h"
#include "VROVector3f.h"
#include "VROCamera.h"
#include "VROInputType.h"

#undef  LOG_TAG
#define LOG_TAG "VROInputOpenXR"
#define ALOGE(...) __android_log_print(ANDROID_LOG_ERROR,   LOG_TAG, __VA_ARGS__)
#define ALOGW(...) __android_log_print(ANDROID_LOG_WARN,    LOG_TAG, __VA_ARGS__)
#define ALOGI(...) __android_log_print(ANDROID_LOG_INFO,    LOG_TAG, __VA_ARGS__)
#define ALOGV(...) __android_log_print(ANDROID_LOG_VERBOSE, LOG_TAG, __VA_ARGS__)

static constexpr float kTriggerThreshold   = 0.5f;
static constexpr float kGripThreshold      = 0.5f;
static constexpr float kThumbstickDeadZone = 0.15f;

// ──────────────────────────────────────────────────────────────────────────────
// Helpers
// ──────────────────────────────────────────────────────────────────────────────

static VROVector3f xrVec3ToVRO(XrVector3f v) {
    return VROVector3f(v.x, v.y, v.z);
}

static VROQuaternion xrQuatToVRO(XrQuaternionf q) {
    return VROQuaternion(q.x, q.y, q.z, q.w);
}

static VROMatrix4f xrPoseToMatrix(const XrPosef &pose) {
    VROQuaternion q(pose.orientation.x, pose.orientation.y,
                    pose.orientation.z, pose.orientation.w);
    VROMatrix4f rot = q.getMatrix();
    rot[12] = pose.position.x;
    rot[13] = pose.position.y;
    rot[14] = pose.position.z;
    return rot;
}

// Derive the aim-forward direction (-Z column of the pose rotation matrix).
// OpenXR right-handed: -Z is the "look" direction.
static VROVector3f xrAimForward(const XrPosef &pose) {
    VROMatrix4f m = xrPoseToMatrix(pose);
    VROVector3f fwd(-m[8], -m[9], -m[10]);
    fwd.normalize();
    return fwd;
}

// ──────────────────────────────────────────────────────────────────────────────
// Lifecycle
// ──────────────────────────────────────────────────────────────────────────────

VROInputControllerOpenXR::~VROInputControllerOpenXR() {
    destroySpaces();
    if (_actionSet != XR_NULL_HANDLE) {
        xrDestroyActionSet(_actionSet);
        _actionSet = XR_NULL_HANDLE;
    }
}

bool VROInputControllerOpenXR::createActionSet(XrInstance instance, XrSession session,
                                               bool eyeGazeSupported) {
    _eyeGazeEnabled = eyeGazeSupported;
    _instance       = instance;  // captured for logActiveInteractionProfiles()

    // ── 1. Create action set ──────────────────────────────────────────────────
    XrActionSetCreateInfo asInfo = { XR_TYPE_ACTION_SET_CREATE_INFO };
    strncpy(asInfo.actionSetName,          "viro_gameplay", XR_MAX_ACTION_SET_NAME_SIZE);
    strncpy(asInfo.localizedActionSetName, "Viro Gameplay", XR_MAX_LOCALIZED_ACTION_SET_NAME_SIZE);
    asInfo.priority = 0;

    XrResult result = xrCreateActionSet(instance, &asInfo, &_actionSet);
    if (!XR_SUCCEEDED(result)) {
        ALOGE("xrCreateActionSet failed: %d", result);
        return false;
    }

    // ── 2. Declare all actions ────────────────────────────────────────────────
    _leftAimPoseAction  = createAction(_actionSet, XR_ACTION_TYPE_POSE_INPUT,
                                       "left_aim",  "Left Aim Pose");
    _rightAimPoseAction = createAction(_actionSet, XR_ACTION_TYPE_POSE_INPUT,
                                       "right_aim", "Right Aim Pose");

    _leftGripPoseAction  = createAction(_actionSet, XR_ACTION_TYPE_POSE_INPUT,
                                        "left_grip_pose",  "Left Grip Pose");
    _rightGripPoseAction = createAction(_actionSet, XR_ACTION_TYPE_POSE_INPUT,
                                        "right_grip_pose", "Right Grip Pose");

    _leftTriggerAction  = createAction(_actionSet, XR_ACTION_TYPE_FLOAT_INPUT,
                                       "left_trigger",  "Left Trigger");
    _rightTriggerAction = createAction(_actionSet, XR_ACTION_TYPE_FLOAT_INPUT,
                                       "right_trigger", "Right Trigger");

    _leftGripAction  = createAction(_actionSet, XR_ACTION_TYPE_FLOAT_INPUT,
                                    "left_grip",  "Left Grip");
    _rightGripAction = createAction(_actionSet, XR_ACTION_TYPE_FLOAT_INPUT,
                                    "right_grip", "Right Grip");

    _aButtonAction = createAction(_actionSet, XR_ACTION_TYPE_BOOLEAN_INPUT,
                                  "a_button", "A Button");
    _bButtonAction = createAction(_actionSet, XR_ACTION_TYPE_BOOLEAN_INPUT,
                                  "b_button", "B Button");
    _xButtonAction = createAction(_actionSet, XR_ACTION_TYPE_BOOLEAN_INPUT,
                                  "x_button", "X Button");
    _yButtonAction = createAction(_actionSet, XR_ACTION_TYPE_BOOLEAN_INPUT,
                                  "y_button", "Y Button");
    _menuAction    = createAction(_actionSet, XR_ACTION_TYPE_BOOLEAN_INPUT,
                                  "menu",     "Menu");

    _leftThumbstickAction  = createAction(_actionSet, XR_ACTION_TYPE_VECTOR2F_INPUT,
                                          "left_thumbstick",  "Left Thumbstick");
    _rightThumbstickAction = createAction(_actionSet, XR_ACTION_TYPE_VECTOR2F_INPUT,
                                          "right_thumbstick", "Right Thumbstick");

    _leftVibrateAction  = createAction(_actionSet, XR_ACTION_TYPE_VIBRATION_OUTPUT,
                                       "vibrate_left",  "Vibrate Left");
    _rightVibrateAction = createAction(_actionSet, XR_ACTION_TYPE_VIBRATION_OUTPUT,
                                       "vibrate_right", "Vibrate Right");

    // Eye gaze pose (only when the device reports eye-tracking support).
    if (_eyeGazeEnabled) {
        _eyeGazePoseAction = createAction(_actionSet, XR_ACTION_TYPE_POSE_INPUT,
                                          "eye_gaze", "Eye Gaze Pose");
        if (!_eyeGazePoseAction) {
            ALOGW("Eye gaze pose action failed to create; disabling eye gaze");
            _eyeGazeEnabled = false;
        }
    }

    if (!_leftAimPoseAction  || !_rightAimPoseAction ||
        !_leftGripPoseAction || !_rightGripPoseAction ||
        !_leftTriggerAction  || !_rightTriggerAction ||
        !_leftGripAction     || !_rightGripAction    ||
        !_aButtonAction      || !_bButtonAction      ||
        !_xButtonAction      || !_yButtonAction      || !_menuAction ||
        !_leftThumbstickAction || !_rightThumbstickAction ||
        !_leftVibrateAction  || !_rightVibrateAction) {
        ALOGE("One or more OpenXR actions failed to create");
        return false;
    }

    // ── 3. Suggest interaction profile bindings ───────────────────────────────
    // Touch and PICO share these controller components. The Khronos simple
    // profile has its own smaller binding set below; suggesting trigger/value
    // or thumbsticks for it rejects the entire simple-profile suggestion.
    auto makePath = [&](const char *str) -> XrPath {
        XrPath p;
        xrStringToPath(instance, str, &p);
        return p;
    };

    const XrActionSuggestedBinding bindings[] = {
        { _leftAimPoseAction,     makePath("/user/hand/left/input/aim/pose")       },
        { _rightAimPoseAction,    makePath("/user/hand/right/input/aim/pose")      },
        { _leftGripPoseAction,    makePath("/user/hand/left/input/grip/pose")      },
        { _rightGripPoseAction,   makePath("/user/hand/right/input/grip/pose")     },
        { _leftTriggerAction,     makePath("/user/hand/left/input/trigger/value")  },
        { _rightTriggerAction,    makePath("/user/hand/right/input/trigger/value") },
        { _leftGripAction,        makePath("/user/hand/left/input/squeeze/value")  },
        { _rightGripAction,       makePath("/user/hand/right/input/squeeze/value") },
        { _aButtonAction,         makePath("/user/hand/right/input/a/click")       },
        { _bButtonAction,         makePath("/user/hand/right/input/b/click")       },
        { _xButtonAction,         makePath("/user/hand/left/input/x/click")        },
        { _yButtonAction,         makePath("/user/hand/left/input/y/click")        },
        { _menuAction,            makePath("/user/hand/left/input/menu/click")     },
        { _leftThumbstickAction,  makePath("/user/hand/left/input/thumbstick")     },
        { _rightThumbstickAction, makePath("/user/hand/right/input/thumbstick")    },
        { _leftVibrateAction,     makePath("/user/hand/left/output/haptic")        },
        { _rightVibrateAction,    makePath("/user/hand/right/output/haptic")       },
    };
    const uint32_t bindingCount =
        (uint32_t)(sizeof(bindings) / sizeof(bindings[0]));

    // Oculus first preserves exact prior behaviour on Meta runtimes. PICO 4 Ultra
    // reports `pico4s_controller` (NOT pico4) and falls through to the simple
    // controller without it. `khr/simple_controller` is the universal fallback.
    static const char *const kInteractionProfiles[] = {
        "/interaction_profiles/oculus/touch_controller",        // Quest 2 / Touch Plus (Quest 3)
        "/interaction_profiles/bytedance/pico_neo3_controller", // PICO Neo3
        "/interaction_profiles/bytedance/pico4_controller",     // PICO 4 / 4 Pro
        "/interaction_profiles/bytedance/pico4s_controller",    // PICO 4 Ultra
        "/interaction_profiles/bytedance/pico_g3_controller",   // PICO G3
        "/interaction_profiles/khr/simple_controller",          // universal fallback
    };

    const auto simpleBindings = VROOpenXRSimpleControllerBindings(
        VROOpenXRSimpleControllerActions{
            {_leftAimPoseAction, _rightAimPoseAction},
            {_leftGripPoseAction, _rightGripPoseAction},
            {_leftTriggerAction, _rightTriggerAction},
            {_leftVibrateAction, _rightVibrateAction},
            _menuAction}, makePath);

    bool anyProfileAccepted = false;
    for (auto *profileStr : kInteractionProfiles) {
        XrInteractionProfileSuggestedBinding suggestion = {
            XR_TYPE_INTERACTION_PROFILE_SUGGESTED_BINDING
        };
        suggestion.interactionProfile     = makePath(profileStr);
        const auto selectedBindings = VROOpenXRBindingsForControllerProfile(
            profileStr, bindings, bindingCount, simpleBindings);
        suggestion.suggestedBindings      = selectedBindings.data;
        suggestion.countSuggestedBindings = selectedBindings.count;

        XrResult sresult = xrSuggestInteractionProfileBindings(instance, &suggestion);
        if (XR_SUCCEEDED(sresult)) {
            anyProfileAccepted = true;
            ALOGV("Suggested interaction profile: %s", profileStr);
        } else {
            // XR_ERROR_PATH_UNSUPPORTED here just means this runtime doesn't
            // implement this profile — expected for every non-matching vendor.
            ALOGW("Interaction profile not accepted (%d): %s", sresult, profileStr);
        }
    }

    if (!anyProfileAccepted) {
        ALOGE("No interaction profile accepted by the OpenXR runtime — "
              "controller input will be unavailable");
        return false;
    }
    result = XR_SUCCESS;

    // Optional extension-specific bindings. No Touch paths, synthetic input or device identity claim.
    if (_logitechStylusAvailable) {
        const char *hands[] = {"left", "right"};
        std::vector<XrActionSuggestedBinding> selected;
        XrAction aims[] = {_leftAimPoseAction, _rightAimPoseAction};
        XrAction grips[] = {_leftGripPoseAction, _rightGripPoseAction};
        for (int i = 0; i < 2; ++i) {
            const std::string prefix = std::string("/user/hand/") + hands[i];
            _stylusTipActions[i] = createAction(_actionSet, XR_ACTION_TYPE_POSE_INPUT,
                (std::string(hands[i]) + "_stylus_tip").c_str(), (std::string(hands[i]) + " Stylus Tip Pose").c_str());
            _stylusForceActions[i] = createAction(_actionSet, XR_ACTION_TYPE_FLOAT_INPUT,
                (std::string(hands[i]) + "_stylus_force").c_str(), (std::string(hands[i]) + " Stylus Tip Force").c_str());
            selected.push_back({aims[i], makePath((prefix + "/input/aim/pose").c_str())});
            selected.push_back({grips[i], makePath((prefix + "/input/grip/pose").c_str())});
            if (_stylusTipActions[i]) selected.push_back({_stylusTipActions[i], makePath((prefix + "/input/tip_logitech/pose").c_str())});
            if (_stylusForceActions[i]) selected.push_back({_stylusForceActions[i], makePath((prefix + "/input/tip_logitech/force").c_str())});
        }
        XrInteractionProfileSuggestedBinding stylus = {XR_TYPE_INTERACTION_PROFILE_SUGGESTED_BINDING};
        stylus.interactionProfile = makePath("/interaction_profiles/logitech/mx_ink_stylus_logitech");
        stylus.countSuggestedBindings = static_cast<uint32_t>(selected.size());
        stylus.suggestedBindings = selected.data();
        ALOGI("Logitech stylus suggestion result=%d (tracking not established)", xrSuggestInteractionProfileBindings(instance, &stylus));
    }

    // Eye gaze lives under its own interaction profile, so suggest it separately.
    // A failure here only disables eye gaze — it must not fail the whole set-up.
    if (_eyeGazeEnabled && _eyeGazePoseAction != XR_NULL_HANDLE) {
        XrPath eyeGazeProfile;
        xrStringToPath(instance, "/interaction_profiles/ext/eye_gaze_interaction", &eyeGazeProfile);

        const XrActionSuggestedBinding eyeBindings[] = {
            { _eyeGazePoseAction, makePath("/user/eyes_ext/input/gaze_ext/pose") },
        };
        XrInteractionProfileSuggestedBinding eyeSuggestion = {
            XR_TYPE_INTERACTION_PROFILE_SUGGESTED_BINDING
        };
        eyeSuggestion.interactionProfile     = eyeGazeProfile;
        eyeSuggestion.suggestedBindings      = eyeBindings;
        eyeSuggestion.countSuggestedBindings = 1;

        XrResult eyeResult = xrSuggestInteractionProfileBindings(instance, &eyeSuggestion);
        if (!XR_SUCCEEDED(eyeResult)) {
            ALOGW("Eye gaze suggested bindings failed: %d; disabling eye gaze", eyeResult);
            _eyeGazeEnabled = false;
        }
    }

    // ── 4. Attach action set to session ───────────────────────────────────────
    XrSessionActionSetsAttachInfo attachInfo = { XR_TYPE_SESSION_ACTION_SETS_ATTACH_INFO };
    attachInfo.actionSets      = &_actionSet;
    attachInfo.countActionSets = 1;

    result = xrAttachSessionActionSets(session, &attachInfo);
    if (!XR_SUCCEEDED(result)) {
        ALOGE("xrAttachSessionActionSets failed: %d", result);
        return false;
    }

    // ── 5. Create action spaces for aim poses ─────────────────────────────────
    if (!createActionSpaces(session)) {
        return false;
    }

    ALOGV("OpenXR action set created and attached (M2 — full dual-controller)");
    return true;
}

void VROInputControllerOpenXR::logActiveInteractionProfiles(XrSession session) {
    if (_instance == XR_NULL_HANDLE) {
        return;  // createActionSet not yet run — nothing to query against
    }
    static const char *const kHands[] = { "/user/hand/left", "/user/hand/right" };
    for (const char *hand : kHands) {
        XrPath handPath = XR_NULL_PATH;
        if (XR_FAILED(xrStringToPath(_instance, hand, &handPath))) {
            continue;
        }
        XrInteractionProfileState state = { XR_TYPE_INTERACTION_PROFILE_STATE };
        if (XR_FAILED(xrGetCurrentInteractionProfile(session, handPath, &state))) {
            continue;
        }
        if (state.interactionProfile == XR_NULL_PATH) {
            ALOGI("[XR-DIAG] active profile %s: none bound yet", hand);
            continue;
        }
        char     buf[XR_MAX_PATH_LENGTH] = {0};
        uint32_t len = 0;
        if (XR_SUCCEEDED(xrPathToString(_instance, state.interactionProfile,
                                        sizeof(buf), &len, buf))) {
            ALOGI("[XR-DIAG] active profile %s: %s", hand, buf);
        }
    }
}

void VROInputControllerOpenXR::destroySpaces() {
    for (auto &space : _stylusTipSpaces) { if (space) xrDestroySpace(space); space = XR_NULL_HANDLE; }
    if (_leftSpace     != XR_NULL_HANDLE) { xrDestroySpace(_leftSpace);     _leftSpace     = XR_NULL_HANDLE; }
    if (_rightSpace    != XR_NULL_HANDLE) { xrDestroySpace(_rightSpace);    _rightSpace    = XR_NULL_HANDLE; }
    if (_leftGripSpace  != XR_NULL_HANDLE) { xrDestroySpace(_leftGripSpace);  _leftGripSpace  = XR_NULL_HANDLE; }
    if (_rightGripSpace != XR_NULL_HANDLE) { xrDestroySpace(_rightGripSpace); _rightGripSpace = XR_NULL_HANDLE; }
    if (_eyeGazeSpace != XR_NULL_HANDLE) { xrDestroySpace(_eyeGazeSpace); _eyeGazeSpace = XR_NULL_HANDLE; }
}

bool VROInputControllerOpenXR::createActionSpaces(XrSession session) {
    XrActionSpaceCreateInfo spaceInfo = { XR_TYPE_ACTION_SPACE_CREATE_INFO };
    spaceInfo.poseInActionSpace = { {0, 0, 0, 1}, {0, 0, 0} };  // identity

    for (int i = 0; i < 2; ++i) {
        if (!_stylusTipActions[i]) continue;
        spaceInfo.action = _stylusTipActions[i];
        if (XR_FAILED(xrCreateActionSpace(session, &spaceInfo, &_stylusTipSpaces[i]))) _stylusTipSpaces[i] = XR_NULL_HANDLE;
    }
    spaceInfo.action = _leftAimPoseAction;
    XrResult r = xrCreateActionSpace(session, &spaceInfo, &_leftSpace);
    if (!XR_SUCCEEDED(r)) { ALOGE("xrCreateActionSpace left failed: %d", r); return false; }

    spaceInfo.action = _rightAimPoseAction;
    r = xrCreateActionSpace(session, &spaceInfo, &_rightSpace);
    if (!XR_SUCCEEDED(r)) { ALOGE("xrCreateActionSpace right failed: %d", r); return false; }

    // Grip pose spaces drive the controller mesh. Non-fatal if they fail: the
    // beam/hit path uses the aim spaces above and keeps working; only the mesh
    // is lost.
    spaceInfo.action = _leftGripPoseAction;
    if (XR_FAILED(xrCreateActionSpace(session, &spaceInfo, &_leftGripSpace))) {
        ALOGW("xrCreateActionSpace left grip failed; controller mesh disabled on left");
        _leftGripSpace = XR_NULL_HANDLE;
    }
    spaceInfo.action = _rightGripPoseAction;
    if (XR_FAILED(xrCreateActionSpace(session, &spaceInfo, &_rightGripSpace))) {
        ALOGW("xrCreateActionSpace right grip failed; controller mesh disabled on right");
        _rightGripSpace = XR_NULL_HANDLE;
    }

    if (_eyeGazeEnabled && _eyeGazePoseAction != XR_NULL_HANDLE) {
        spaceInfo.action = _eyeGazePoseAction;
        XrResult re = xrCreateActionSpace(session, &spaceInfo, &_eyeGazeSpace);
        if (!XR_SUCCEEDED(re)) {
            // Non-fatal: just disable eye gaze, keep controllers/hands working.
            ALOGW("xrCreateActionSpace eye gaze failed: %d; disabling eye gaze", re);
            _eyeGazeSpace   = XR_NULL_HANDLE;
            _eyeGazeEnabled = false;
        }
    }

    return true;
}

XrAction VROInputControllerOpenXR::createAction(XrActionSet actionSet,
                                                  XrActionType type,
                                                  const char *name,
                                                  const char *localizedName) {
    XrActionCreateInfo info = { XR_TYPE_ACTION_CREATE_INFO };
    info.actionType = type;
    strncpy(info.actionName,          name,          XR_MAX_ACTION_NAME_SIZE);
    strncpy(info.localizedActionName, localizedName, XR_MAX_LOCALIZED_ACTION_NAME_SIZE);
    info.countSubactionPaths = 0;

    XrAction action = XR_NULL_HANDLE;
    XrResult r = xrCreateAction(actionSet, &info, &action);
    if (!XR_SUCCEEDED(r)) {
        ALOGE("xrCreateAction '%s' failed: %d", name, r);
        return XR_NULL_HANDLE;
    }
    return action;
}

// ──────────────────────────────────────────────────────────────────────────────
// Per-frame processing
// ──────────────────────────────────────────────────────────────────────────────

void VROInputControllerOpenXR::onProcess(XrSession session, XrSpace baseSpace,
                                          XrTime time, const VROCamera &camera) {
    // ── Sync active action set ────────────────────────────────────────────────
    XrActiveActionSet activeSet = { _actionSet, XR_NULL_PATH };
    XrActionsSyncInfo syncInfo  = { XR_TYPE_ACTIONS_SYNC_INFO };
    syncInfo.activeActionSets      = &activeSet;
    syncInfo.countActiveActionSets = 1;
    const XrResult syncResult = xrSyncActions(session, &syncInfo);
    if (XR_SUCCEEDED(syncResult)) observeLogitechStylus(session, baseSpace, time);

    // The head pose, to JS. Every other input controller (AR, Cardboard,
    // Daydream, OVR) calls this from its own onProcess and OpenXR never did —
    // so `ViroARScene.onCameraTransformUpdate` was silent on a headset, which
    // is the one platform whose content has to be placed relative to a head.
    // Without it a floor-referenced runtime puts every scene at the user's feet.
    notifyCameraTransform(camera);

    // ── Capture poses for both hands (no dispatch yet) ───────────────────────
    // Each hand can be supplied by either a held controller or by tracked
    // hand joints. We probe controllers first, and the hand-tracking step
    // below fills in any side that didn't get a controller pose. All
    // hit-test / processGazeEvent / laser-viz dispatches happen in a single
    // pass at end-of-frame, once per source — preventing the dual-dispatch
    // hover oscillation that the previous single-aim implementation hit.
    bool          rightValid   = false;
    VROVector3f   rightPos;
    VROQuaternion rightRot;
    VROVector3f   rightForward;
    if (_rightSpace != XR_NULL_HANDLE) {
        XrSpaceLocation loc = { XR_TYPE_SPACE_LOCATION };
        XrResult r = xrLocateSpace(_rightSpace, baseSpace, time, &loc);
        if (XR_SUCCEEDED(r) &&
            (loc.locationFlags & XR_SPACE_LOCATION_POSITION_VALID_BIT) &&
            (loc.locationFlags & XR_SPACE_LOCATION_ORIENTATION_VALID_BIT)) {
            rightPos     = xrVec3ToVRO(loc.pose.position);
            rightRot     = xrQuatToVRO(loc.pose.orientation);
            rightForward = xrAimForward(loc.pose);
            rightValid   = true;
        }
    }

    bool          leftValid   = false;
    VROVector3f   leftPos;
    VROQuaternion leftRot;
    VROVector3f   leftForward;
    if (_leftSpace != XR_NULL_HANDLE) {
        XrSpaceLocation loc = { XR_TYPE_SPACE_LOCATION };
        XrResult r = xrLocateSpace(_leftSpace, baseSpace, time, &loc);
        if (XR_SUCCEEDED(r) &&
            (loc.locationFlags & XR_SPACE_LOCATION_POSITION_VALID_BIT) &&
            (loc.locationFlags & XR_SPACE_LOCATION_ORIENTATION_VALID_BIT)) {
            leftPos     = xrVec3ToVRO(loc.pose.position);
            leftRot     = xrQuatToVRO(loc.pose.orientation);
            leftForward = xrAimForward(loc.pose);
            leftValid   = true;
        }
    }

    // Apply per-source hysteresis (B18) so a single bad probe doesn't flip
    // the aim source over to hand tracking and back, which previously caused
    // hover ENTER/EXIT oscillation.
    rightValid = stickyPose(_rightCtrlAim, rightValid, rightPos, rightRot, rightForward);
    leftValid  = stickyPose(_leftCtrlAim,  leftValid,  leftPos,  leftRot,  leftForward);

    // Controller actions own a side only while its controller aim is valid.
    // Inactivity must cancel an existing press; ignoring it loses release edges.
    auto pollFloatButton = [this, session](XrAction action, int source, float threshold,
                                          bool poseValid, bool &previous) {
        XrActionStateFloat state = { XR_TYPE_ACTION_STATE_FLOAT };
        XrActionStateGetInfo info = { XR_TYPE_ACTION_STATE_GET_INFO };
        info.action = action;
        const XrResult result = xrGetActionStateFloat(session, &info, &state);
        const bool active = XR_SUCCEEDED(result) && state.isActive && poseValid;
        switch (updateInputButton(active, state.currentState >= threshold, previous)) {
            case VROInputButtonEdge::Down:
                queueButtonEvent(source, VROEventDelegate::ClickDown); break;
            case VROInputButtonEdge::Up:
                queueButtonEvent(source, VROEventDelegate::ClickUp); break;
            case VROInputButtonEdge::Cancel:
                VROInputControllerBase::cancelSource(source); break;
            case VROInputButtonEdge::None: break;
        }
    };
    pollFloatButton(_rightTriggerAction, ViroOculus::Controller, kTriggerThreshold,
                    rightValid, _prevTriggerRight);
    pollFloatButton(_leftTriggerAction, ViroOculus::LeftController, kTriggerThreshold,
                    leftValid, _prevTriggerLeft);
    pollFloatButton(_rightGripAction, ViroOculus::RightGrip, kGripThreshold,
                    rightValid, _prevGripRight);
    pollFloatButton(_leftGripAction, ViroOculus::LeftGrip, kGripThreshold,
                    leftValid, _prevGripLeft);

    // Face buttons need the same cancellation as trigger/grip actions.
    auto pollBooleanButton = [this, session](XrAction action, int source,
                                            bool poseValid, bool &previous,
                                            bool backButton = false) {
        XrActionStateBoolean state = { XR_TYPE_ACTION_STATE_BOOLEAN };
        XrActionStateGetInfo info = { XR_TYPE_ACTION_STATE_GET_INFO };
        info.action = action;
        const XrResult result = xrGetActionStateBoolean(session, &info, &state);
        const bool active = XR_SUCCEEDED(result) && state.isActive && poseValid;
        switch (updateInputButton(active, state.currentState == XR_TRUE, previous)) {
            case VROInputButtonEdge::Down:
                queueButtonEvent(source, VROEventDelegate::ClickDown);
                if (backButton && _backButtonCallback) _backButtonCallback();
                break;
            case VROInputButtonEdge::Up:
                queueButtonEvent(source, VROEventDelegate::ClickUp); break;
            case VROInputButtonEdge::Cancel:
                VROInputControllerBase::cancelSource(source); break;
            case VROInputButtonEdge::None: break;
        }
    };
    pollBooleanButton(_aButtonAction, ViroOculus::AButton, rightValid, _prevAButton);
    pollBooleanButton(_bButtonAction, ViroOculus::BackButton, rightValid, _prevBButton, true);
    pollBooleanButton(_xButtonAction, ViroOculus::XButton, leftValid, _prevXButton);
    pollBooleanButton(_yButtonAction, ViroOculus::YButton, leftValid, _prevYButton);
    pollBooleanButton(_menuAction, ViroOculus::BackButton, leftValid, _prevMenuButton, true);

    // ── Right thumbstick → scroll events ─────────────────────────────────────
    {
        XrActionStateVector2f state  = { XR_TYPE_ACTION_STATE_VECTOR2F };
        XrActionStateGetInfo  info   = { XR_TYPE_ACTION_STATE_GET_INFO };
        info.action = _rightThumbstickAction;
        xrGetActionStateVector2f(session, &info, &state);
        if (state.isActive) {
            float x = state.currentState.x;
            float y = state.currentState.y;
            if (sqrtf(x * x + y * y) > kThumbstickDeadZone) {
                VROInputControllerBase::onScroll(ViroOculus::RightThumbstick, x, y);
            }
        }
    }

    // ── Left thumbstick → scroll events ──────────────────────────────────────
    {
        XrActionStateVector2f state  = { XR_TYPE_ACTION_STATE_VECTOR2F };
        XrActionStateGetInfo  info   = { XR_TYPE_ACTION_STATE_GET_INFO };
        info.action = _leftThumbstickAction;
        xrGetActionStateVector2f(session, &info, &state);
        if (state.isActive) {
            float x = state.currentState.x;
            float y = state.currentState.y;
            if (sqrtf(x * x + y * y) > kThumbstickDeadZone) {
                VROInputControllerBase::onScroll(ViroOculus::LeftThumbstick, x, y);
            }
        }
    }

    // ── Hand tracking — independent hand-source rays and gestures ──────────
    bool          rightHandValid = false;
    VROVector3f   rightHandPos;
    VROQuaternion rightHandRot;
    VROVector3f   rightHandForward;
    bool          leftHandValid  = false;
    VROVector3f   leftHandPos;
    VROQuaternion leftHandRot;
    VROVector3f   leftHandForward;
    processHands(baseSpace, time, camera,
                 /*skipRight=*/rightValid, /*skipLeft=*/leftValid,
                 rightHandValid, rightHandPos, rightHandRot, rightHandForward,
                 leftHandValid,  leftHandPos,  leftHandRot,  leftHandForward);

    // ── Per-source dispatch — both hands handled independently ──────────────
    // Each side calls the source-aware updateHitNode so its hit/hover/click
    // state is tracked separately in VROInputControllerBase. Button edges
    // polled earlier this frame are flushed after this, so they resolve
    // against these hits rather than the previous frame's.
    auto dispatchSide = [this, &camera](
        bool valid, int source,
        const VROVector3f &pos, const VROQuaternion &rot, const VROVector3f &fwd) {
        if (valid) {
            VROInputControllerBase::updateHitNode(source, camera, pos, fwd);
            VROInputControllerBase::onMove(source, pos, rot, fwd);
            VROInputControllerBase::processGazeEvent(source);
            updateLaserViz(source, pos, fwd, /*visible=*/true);
        } else {
            VROInputControllerBase::cancelSource(source);
            updateLaserViz(source, {}, {}, /*visible=*/false);
        }
    };
    dispatchSide(rightValid, ViroOculus::Controller,     rightPos, rightRot, rightForward);
    dispatchSide(leftValid,  ViroOculus::LeftController, leftPos,  leftRot,  leftForward);
    dispatchSide(rightHandValid, ViroOculus::RightHand, rightHandPos, rightHandRot, rightHandForward);
    dispatchSide(leftHandValid, ViroOculus::LeftHand, leftHandPos, leftHandRot, leftHandForward);

    // Controller meshes follow the grip pose (independent of the aim/beam path
    // above). Hidden automatically when the grip pose action is inactive — i.e.
    // the controller is set down and the hand takes over.
    updateControllerMeshViz(ViroOculus::Controller, session, baseSpace, time,
                            _rightGripPoseAction, _rightGripSpace);
    updateControllerMeshViz(ViroOculus::LeftController, session, baseSpace, time,
                            _leftGripPoseAction, _leftGripSpace);

    // ── Eye gaze (Quest Pro) — additive onHover source ──────────────────────
    // Locate the eye-gaze pose and feed it through the same hit-test/onHover path
    // as the controllers, under its own source id. No laser line is drawn (a gaze
    // ray shouldn't render a beam); the reticle still follows via processGazeEvent.
    if (_eyeGazeEnabled && _eyeGazeSpace != XR_NULL_HANDLE) {
        XrSpaceLocation loc = { XR_TYPE_SPACE_LOCATION };
        XrResult r = xrLocateSpace(_eyeGazeSpace, baseSpace, time, &loc);
        if (XR_SUCCEEDED(r) &&
            (loc.locationFlags & XR_SPACE_LOCATION_POSITION_VALID_BIT) &&
            (loc.locationFlags & XR_SPACE_LOCATION_ORIENTATION_VALID_BIT)) {
            VROVector3f   gazePos     = xrVec3ToVRO(loc.pose.position);
            VROQuaternion gazeRot     = xrQuatToVRO(loc.pose.orientation);
            VROVector3f   gazeForward = xrAimForward(loc.pose);
            VROInputControllerBase::updateHitNode(ViroOculus::EyeGaze, camera, gazePos, gazeForward);
            VROInputControllerBase::onMove(ViroOculus::EyeGaze, gazePos, gazeRot, gazeForward);
            VROInputControllerBase::processGazeEvent(ViroOculus::EyeGaze);
        }
    }

    for (const auto &edge : _pendingButtons) {
        const int ray = rayForSource(edge.first);
        if ((ray == ViroOculus::Controller && !rightValid) ||
            (ray == ViroOculus::LeftController && !leftValid) ||
            (ray == ViroOculus::RightHand && !rightHandValid) ||
            (ray == ViroOculus::LeftHand && !leftHandValid)) continue;
        VROInputControllerBase::onButtonEvent(edge.first, edge.second);
    }
    _pendingButtons.clear();
}

// ──────────────────────────────────────────────────────────────────────────────
// Haptic feedback
// ──────────────────────────────────────────────────────────────────────────────

void VROInputControllerOpenXR::triggerHaptic(XrSession session, int hand,
                                               float amplitude, float durationSec) {
    XrAction vibrateAction = (hand == 0) ? _leftVibrateAction : _rightVibrateAction;
    if (vibrateAction == XR_NULL_HANDLE) return;

    XrHapticVibration vibration = { XR_TYPE_HAPTIC_VIBRATION };
    vibration.amplitude  = amplitude;
    vibration.duration   = (XrDuration)(durationSec * 1e9f);  // seconds → nanoseconds
    vibration.frequency  = XR_FREQUENCY_UNSPECIFIED;

    XrHapticActionInfo info = { XR_TYPE_HAPTIC_ACTION_INFO };
    info.action = vibrateAction;
    xrApplyHapticFeedback(session, &info, (const XrHapticBaseHeader *)&vibration);
}

// ──────────────────────────────────────────────────────────────────────────────
// Hand tracking  (XR_EXT_hand_tracking + XR_FB_hand_tracking_aim)
// ──────────────────────────────────────────────────────────────────────────────

bool VROInputControllerOpenXR::initHandTracking(XrInstance instance, XrSession session,
                                                 bool aimExtAvail) {
    auto loadFn = [&](const char *name, void **fn) -> bool {
        XrResult r = xrGetInstanceProcAddr(instance, name, (PFN_xrVoidFunction *)fn);
        return XR_SUCCEEDED(r) && (*fn != nullptr);
    };

    if (!loadFn("xrCreateHandTrackerEXT",  (void **)&_pfnCreateHandTracker)  ||
        !loadFn("xrDestroyHandTrackerEXT", (void **)&_pfnDestroyHandTracker) ||
        !loadFn("xrLocateHandJointsEXT",   (void **)&_pfnLocateHandJoints)) {
        ALOGW("XR_EXT_hand_tracking functions not found — hand tracking disabled");
        return false;
    }

    XrHandTrackerCreateInfoEXT info = { XR_TYPE_HAND_TRACKER_CREATE_INFO_EXT };
    info.handJointSet = XR_HAND_JOINT_SET_DEFAULT_EXT;

    info.hand = XR_HAND_LEFT_EXT;
    XrResult r = _pfnCreateHandTracker(session, &info, &_leftHandTracker);
    if (XR_FAILED(r)) {
        ALOGE("xrCreateHandTrackerEXT (left) failed: %d", r);
        return false;
    }

    info.hand = XR_HAND_RIGHT_EXT;
    r = _pfnCreateHandTracker(session, &info, &_rightHandTracker);
    if (XR_FAILED(r)) {
        ALOGE("xrCreateHandTrackerEXT (right) failed: %d", r);
        // A failed create leaves the out-handle unspecified; never destroy it.
        // Tear the left tracker down through the one owner so both handles end
        // null and processHands sees a consistent "no trackers" state.
        _rightHandTracker = XR_NULL_HANDLE;
        destroyHandTrackers();
        _aimExtEnabled = false;
        return false;
    }

    _aimExtEnabled = aimExtAvail;
    ALOGV("Hand trackers created (aim ext: %s)", _aimExtEnabled ? "yes" : "no");
    return true;
}

void VROInputControllerOpenXR::destroyHandTrackers() {
    if (_pfnDestroyHandTracker) {
        if (_leftHandTracker  != XR_NULL_HANDLE) {
            _pfnDestroyHandTracker(_leftHandTracker);
            _leftHandTracker = XR_NULL_HANDLE;
        }
        if (_rightHandTracker != XR_NULL_HANDLE) {
            _pfnDestroyHandTracker(_rightHandTracker);
            _rightHandTracker = XR_NULL_HANDLE;
        }
    }
}

void VROInputControllerOpenXR::processHands(XrSpace baseSpace, XrTime time,
                                              const VROCamera &camera,
                                              bool skipRight, bool skipLeft,
                                              bool &rightAimValidOut,
                                              VROVector3f &rightAimPosOut,
                                              VROQuaternion &rightAimRotOut,
                                              VROVector3f &rightAimForwardOut,
                                              bool &leftAimValidOut,
                                              VROVector3f &leftAimPosOut,
                                              VROQuaternion &leftAimRotOut,
                                              VROVector3f &leftAimForwardOut) {
    (void)camera;
    rightAimValidOut = false;
    leftAimValidOut  = false;
    // One read per frame; the JNI thread may flip this at any time.
    const bool handTrackingEnabled = _handTrackingEnabled.load(std::memory_order_relaxed);

    for (int hand = 0; hand < 2; ++hand) {
        const int source = (hand == 0) ? ViroOculus::LeftHand : ViroOculus::RightHand;
        const int gripSource = (hand == 0) ? ViroOculus::LeftHandGrip : ViroOculus::RightHandGrip;
        bool &prevPinch = (hand == 0) ? _prevPinchLeft : _prevPinchRight;
        bool &prevGrab = (hand == 0) ? _prevGrabLeft : _prevGrabRight;
        HeldHandAim &held = _heldHandAim[hand];
        bool          &aimValidOut   = (hand == 0) ? leftAimValidOut   : rightAimValidOut;
        VROVector3f   &aimPosOut     = (hand == 0) ? leftAimPosOut     : rightAimPosOut;
        VROQuaternion &aimRotOut     = (hand == 0) ? leftAimRotOut     : rightAimRotOut;
        VROVector3f   &aimForwardOut = (hand == 0) ? leftAimForwardOut : rightAimForwardOut;

        // Drop this hand's queued edges and release its ray source. Called
        // after the pinch/grab state machines have already emitted their edge
        // for this frame, so it never decides whether a Cancel happens; it
        // only forwards one.
        auto releaseHandSource = [&]() {
            _pendingButtons.erase(std::remove_if(_pendingButtons.begin(), _pendingButtons.end(),
                [source, gripSource](const std::pair<int, VROEventDelegate::ClickState> &edge) {
                    return edge.first == source || edge.first == gripSource;
                }), _pendingButtons.end());
            const auto pinch = updateInputButton(false, false, prevPinch);
            const auto grab = updateInputButton(false, false, prevGrab);
            if (pinch == VROInputButtonEdge::Cancel || grab == VROInputButtonEdge::Cancel) {
                VROInputControllerBase::cancelSource(source);
            }
            held.valid = false;
            aimValidOut = false;
        };

        // Hard cancel, no grace: controller owns the side, tracking disabled,
        // tracker gone, system gesture or menu press. Disarms both gestures.
        auto cancelHandNow = [&]() {
            _handPinch[hand].cancel();
            _handGrab[hand].cancel();
            releaseHandSource();
        };

        auto cancelGrabSource = [&]() {
            _pendingButtons.erase(std::remove_if(_pendingButtons.begin(), _pendingButtons.end(),
                [gripSource](const std::pair<int, VROEventDelegate::ClickState> &edge) {
                    return edge.first == gripSource;
                }), _pendingButtons.end());
            if (_handGrab[hand].isPressed()) {
                _handGrab[hand].cancel();
            } else {
                _handGrab[hand].invalidSample();
            }
            VROInputControllerBase::cancelButtonSource(gripSource);
            prevGrab = false;
        };

        // Soft dropout: no usable sample this frame. Pinch and grab each run
        // their own grace window; a gesture that runs out cancels only its own
        // button. While either press survives, the ray holds the last valid
        // pose so it does not jump. invalidSample(), not cancel(): frames
        // before the hand is first tracked land here and must not spend the
        // grab's initial arm.
        auto dropoutHand = [&]() {
            const VROHandPinchEdge grabEdge  = _handGrab[hand].invalidSample();
            const VROHandPinchEdge pinchEdge = _handPinch[hand].invalidSample();
            if (grabEdge == VROHandPinchEdge::Cancel) {
                cancelGrabSource();
            }
            if ((_handPinch[hand].isPressed() || _handGrab[hand].isPressed()) && held.valid) {
                if (pinchEdge == VROHandPinchEdge::Cancel) {
                    _pendingButtons.erase(std::remove_if(_pendingButtons.begin(), _pendingButtons.end(),
                        [source](const std::pair<int, VROEventDelegate::ClickState> &e) {
                            return e.first == source;
                        }), _pendingButtons.end());
                    VROInputControllerBase::cancelButtonSource(source);
                    prevPinch = false;
                }
                aimValidOut   = true;
                aimPosOut     = held.pos;
                aimRotOut     = held.rot;
                aimForwardOut = held.forward;
                return;
            }
            releaseHandSource();
        };

        XrHandTrackerEXT tracker = (hand == 0) ? _leftHandTracker : _rightHandTracker;
        // Suppress ALL hand input, not just its aim, while this controller owns
        // the side. Holding a controller can otherwise look like a hand pinch
        // and emit a second ClickDown on the same source after trigger release.
        if ((hand == 0 ? skipLeft : skipRight) || !_pfnLocateHandJoints ||
            !handTrackingEnabled || tracker == XR_NULL_HANDLE) {
            cancelHandNow();
            continue;
        }

        // ── Locate all 26 joints ──────────────────────────────────────────────
        XrHandJointLocationEXT jointLocs[XR_HAND_JOINT_COUNT_EXT];
        memset(jointLocs, 0, sizeof(jointLocs));

        XrHandJointLocationsEXT locations = { XR_TYPE_HAND_JOINT_LOCATIONS_EXT };
        locations.jointCount     = XR_HAND_JOINT_COUNT_EXT;
        locations.jointLocations = jointLocs;

        // Optionally chain FB aim state for pinch strength + aim pose
        XrHandTrackingAimStateFB aimState = { XR_TYPE_HAND_TRACKING_AIM_STATE_FB };
        if (_aimExtEnabled) {
            locations.next = &aimState;
        }

        XrHandJointsLocateInfoEXT locateInfo = { XR_TYPE_HAND_JOINTS_LOCATE_INFO_EXT };
        locateInfo.baseSpace = baseSpace;
        locateInfo.time      = time;

        XrResult r = _pfnLocateHandJoints(tracker, &locateInfo, &locations);
        if (!XR_SUCCEEDED(r) || !locations.isActive) {
            dropoutHand();
            continue;
        }

        // The runtime owns the hand during a system gesture or menu press.
        // Cancel immediately; a stroke must not continue into the system UI.
        if (_aimExtEnabled && (aimState.status &
            (XR_HAND_TRACKING_AIM_SYSTEM_GESTURE_BIT_FB | XR_HAND_TRACKING_AIM_MENU_PRESSED_BIT_FB))) {
            cancelHandNow();
            continue;
        }

        auto validPosition = [](const XrHandJointLocationEXT &joint) {
            const auto &p = joint.pose.position;
            return (joint.locationFlags & XR_SPACE_LOCATION_POSITION_VALID_BIT) &&
                   std::isfinite(p.x) && std::isfinite(p.y) && std::isfinite(p.z);
        };

        // Grab needs only the palm and middle tip. Their tracking can drop
        // independently of the aim/pinch joints, so a grab-only dropout must
        // not cancel a valid hand ray or pinch.
        const auto &palmJoint = jointLocs[XR_HAND_JOINT_PALM_EXT];
        const auto &middleJoint = jointLocs[XR_HAND_JOINT_MIDDLE_TIP_EXT];
        const bool grabJointsValid = validPosition(palmJoint) && validPosition(middleJoint);

        // ── Metric selection ──────────────────────────────────────────────────
        // Released: prefer FB aim strength when the aim is valid, else joint
        // distance. Pressed: keep whatever opened the press. The ray origin
        // follows the metric (aim pose vs wrist), so it cannot jump mid-press.
        const bool aimComputed = _aimExtEnabled &&
                                 (aimState.status & XR_HAND_TRACKING_AIM_COMPUTED_BIT_FB) &&
                                 (aimState.status & XR_HAND_TRACKING_AIM_VALID_BIT_FB);
        VROHandPinchMetric metric = aimComputed ? VROHandPinchMetric::Strength
                                                : VROHandPinchMetric::Distance;
        if (_handPinch[hand].isPressed()) {
            metric = _handPinch[hand].latchedMetric();
        }

        // ── Sample + aim pose for the chosen metric ───────────────────────────
        // Hit-test, processGazeEvent, laser update and onMove are NOT done
        // here; `onProcess` dispatches them once per side after this returns.
        bool          sampleValid = false;
        float         sample      = 0.0f;
        VROVector3f   handAimPos;
        VROQuaternion handAimRot;
        VROVector3f   handAimForward;
        if (metric == VROHandPinchMetric::Strength) {
            if (aimComputed) {
                handAimPos     = xrVec3ToVRO(aimState.aimPose.position);
                handAimRot     = xrQuatToVRO(aimState.aimPose.orientation);
                handAimForward = xrAimForward(aimState.aimPose);
                sample         = aimState.pinchStrengthIndex;
                // Treat non-finite/out-of-range runtime values as a dropout
                // before publishing this pose. The grace window must hold the
                // last known-good ray instead of moving a drag on bad strength.
                const auto &ap = aimState.aimPose.position;
                const auto &aq = aimState.aimPose.orientation;
                const float qNorm = aq.x*aq.x + aq.y*aq.y + aq.z*aq.z + aq.w*aq.w;
                const bool poseFinite = std::isfinite(ap.x) && std::isfinite(ap.y) &&
                                        std::isfinite(ap.z) && std::isfinite(qNorm) &&
                                        qNorm > 1e-6f &&
                                        VROHandDirectionIsValid(handAimForward.x,
                                                                handAimForward.y,
                                                                handAimForward.z);
                sampleValid    = poseFinite && VROHandSampleIsValid(metric, sample);
            }
        } else {
            // Ray: index proximal → tip direction, wrist for position and
            // orientation. Pinch: thumb tip to index tip distance.
            const auto &indexTip  = jointLocs[XR_HAND_JOINT_INDEX_TIP_EXT];
            const auto &indexProx = jointLocs[XR_HAND_JOINT_INDEX_PROXIMAL_EXT];
            const auto &thumbTip  = jointLocs[XR_HAND_JOINT_THUMB_TIP_EXT];
            const auto &wrist     = jointLocs[XR_HAND_JOINT_WRIST_EXT];
            const bool wristValid = validPosition(wrist) &&
                                    (wrist.locationFlags & XR_SPACE_LOCATION_ORIENTATION_VALID_BIT);
            if (validPosition(indexTip) && validPosition(indexProx) &&
                validPosition(thumbTip) && wristValid) {
                const VROVector3f tipPos  = xrVec3ToVRO(indexTip.pose.position);
                const VROVector3f proxPos = xrVec3ToVRO(indexProx.pose.position);
                VROVector3f forward = tipPos - proxPos;
                if (VROHandDirectionIsValid(forward.x, forward.y, forward.z)) {
                    forward.normalize();
                    handAimForward = forward;
                    handAimPos     = xrVec3ToVRO(wrist.pose.position);
                    handAimRot     = xrQuatToVRO(wrist.pose.orientation);
                    const float dx = thumbTip.pose.position.x - indexTip.pose.position.x;
                    const float dy = thumbTip.pose.position.y - indexTip.pose.position.y;
                    const float dz = thumbTip.pose.position.z - indexTip.pose.position.z;
                    sample      = std::sqrt(dx*dx + dy*dy + dz*dz);
                    // Validate the measurement before publishing this pose;
                    // overflow/non-finite joint deltas must use dropout handling.
                    sampleValid = VROHandSampleIsValid(metric, sample);
                }
            }
        }

        struct HandAimSample {
            VROVector3f pos;
            VROQuaternion rot;
            VROVector3f forward;
        };
        HandAimSample candidate{handAimPos, handAimRot, handAimForward};
        HandAimSample lastHeld{held.pos, held.rot, held.forward};
        if (!VROHandAcceptPoseSample(sampleValid, candidate, held.valid, lastHeld)) {
            // Invalid samples never replace the cached pose or reach onMove.
            dropoutHand();
            continue;
        }

        held.pos      = lastHeld.pos;
        held.rot      = lastHeld.rot;
        held.forward  = lastHeld.forward;
        aimValidOut   = true;
        aimPosOut     = lastHeld.pos;
        aimRotOut     = lastHeld.rot;
        aimForwardOut = lastHeld.forward;

        const VROHandPinchEdge pinchEdge = (metric == VROHandPinchMetric::Strength)
            ? _handPinch[hand].update(true, sample)
            : _handPinch[hand].updateDistance(true, sample);
        switch (pinchEdge) {
            case VROHandPinchEdge::Down:
                queueButtonEvent(source, VROEventDelegate::ClickState::ClickDown);
                prevPinch = true;
                break;
            case VROHandPinchEdge::Up:
                queueButtonEvent(source, VROEventDelegate::ClickState::ClickUp);
                prevPinch = false;
                break;
            case VROHandPinchEdge::Cancel:
                // Unreachable with a valid sample; keep the source consistent anyway.
                releaseHandSource();
                continue;
            case VROHandPinchEdge::None:
                break;
        }

        // ── Grab detection (middle tip to palm distance) ──────────────────────
        if (grabJointsValid) {
            const float dx = middleJoint.pose.position.x - palmJoint.pose.position.x;
            const float dy = middleJoint.pose.position.y - palmJoint.pose.position.y;
            const float dz = middleJoint.pose.position.z - palmJoint.pose.position.z;
            const float distance = std::sqrt(dx*dx + dy*dy + dz*dz);
            if (std::isfinite(distance)) {
                const bool grabbed = distance < 0.06f;
                switch (_handGrab[hand].update(true, grabbed ? 1.0f : 0.0f)) {
                    case VROHandPinchEdge::Down:
                        queueButtonEvent(gripSource, VROEventDelegate::ClickState::ClickDown);
                        prevGrab = true;
                        break;
                    case VROHandPinchEdge::Up:
                        queueButtonEvent(gripSource, VROEventDelegate::ClickState::ClickUp);
                        prevGrab = false;
                        break;
                    case VROHandPinchEdge::Cancel:
                        cancelGrabSource();
                        break;
                    case VROHandPinchEdge::None:
                        break;
                }
            } else {
                cancelGrabSource();
            }
        } else {
            // Cancel only the grab source; leave the independent pinch alive.
            cancelGrabSource();
        }
    }
}

// ──────────────────────────────────────────────────────────────────────────────
// VROInputControllerBase overrides
// ──────────────────────────────────────────────────────────────────────────────

VROVector3f VROInputControllerOpenXR::getDragForwardOffset() {
    return VROVector3f(0, 0, 0);
}

void VROInputControllerOpenXR::queueButtonEvent(int source, VROEventDelegate::ClickState state) {
    _pendingButtons.emplace_back(source, state);
}

int VROInputControllerOpenXR::rayForSource(int source) const {
    switch (source) {
        case ViroOculus::LeftHandGrip: return ViroOculus::LeftHand;
        case ViroOculus::RightHandGrip: return ViroOculus::RightHand;
        case ViroOculus::AButton:
        case ViroOculus::RightGrip:
        case ViroOculus::RightThumbstick:
            return ViroOculus::Controller;
        case ViroOculus::XButton:
        case ViroOculus::YButton:
        case ViroOculus::LeftGrip:
        case ViroOculus::LeftThumbstick:
            return ViroOculus::LeftController;
        default:
            return source;
    }
}

bool VROInputControllerOpenXR::stickyPose(PersistentAim &state, bool currentValid,
                                          VROVector3f &pos, VROQuaternion &rot,
                                          VROVector3f &forward) {
    if (currentValid) {
        state.haveCached  = true;
        state.pos         = pos;
        state.rot         = rot;
        state.forward     = forward;
        state.framesStale = 0;
        return true;
    }
    if (state.haveCached && state.framesStale < kMaxStaleFrames) {
        state.framesStale++;
        pos     = state.pos;
        rot     = state.rot;
        forward = state.forward;
        return true;
    }
    // Aged out — drop the cache so a long absence doesn't leave stale data
    // hanging around.
    if (state.framesStale >= kMaxStaleFrames) {
        state.haveCached = false;
    }
    state.framesStale++;
    return false;
}

std::shared_ptr<VROInputPresenter>
VROInputControllerOpenXR::createPresenter(std::shared_ptr<VRODriver> driver) {
    auto presenter = std::make_shared<VROInputPresenterOpenXR>();
    // Load the bundled controller mesh now that a driver exists (needed by the
    // GLTF loader). Async — the mesh populates a few frames later; the nodes are
    // created hidden immediately so updateControllerMeshViz can drive them.
    presenter->loadControllerMesh(driver);
    return presenter;
}

void VROInputControllerOpenXR::updateControllerMeshViz(int source, XrSession session,
                                                       XrSpace baseSpace, XrTime time,
                                                       XrAction gripPoseAction,
                                                       XrSpace gripSpace) {
    auto presenter = std::dynamic_pointer_cast<VROInputPresenterOpenXR>(getPresenter());
    if (!presenter) return;

    if (gripSpace == XR_NULL_HANDLE || gripPoseAction == XR_NULL_HANDLE) {
        presenter->updateControllerMesh(source, {}, {}, false);
        return;
    }

    // A controller that is set down (or replaced by hand tracking) reports its
    // grip pose action inactive — hide the mesh within the frame.
    XrActionStateGetInfo getInfo = { XR_TYPE_ACTION_STATE_GET_INFO };
    getInfo.action = gripPoseAction;
    XrActionStatePose poseState = { XR_TYPE_ACTION_STATE_POSE };
    if (XR_FAILED(xrGetActionStatePose(session, &getInfo, &poseState)) ||
        poseState.isActive == XR_FALSE) {
        presenter->updateControllerMesh(source, {}, {}, false);
        return;
    }

    XrSpaceLocation loc = { XR_TYPE_SPACE_LOCATION };
    if (XR_FAILED(xrLocateSpace(gripSpace, baseSpace, time, &loc)) ||
        !(loc.locationFlags & XR_SPACE_LOCATION_POSITION_VALID_BIT) ||
        !(loc.locationFlags & XR_SPACE_LOCATION_ORIENTATION_VALID_BIT)) {
        presenter->updateControllerMesh(source, {}, {}, false);
        return;
    }

    presenter->updateControllerMesh(source, xrVec3ToVRO(loc.pose.position),
                                    xrQuatToVRO(loc.pose.orientation), true);
}

void VROInputControllerOpenXR::updateLaserViz(int source,
                                              const VROVector3f &origin,
                                              const VROVector3f &forward,
                                              bool visible) {
    auto presenter = std::dynamic_pointer_cast<VROInputPresenterOpenXR>(getPresenter());
    if (!presenter) return;

    if (!visible) {
        presenter->updateAimRay(source, {}, {}, false);
        return;
    }

    // Hide on degenerate forward — happens transiently if a pose is reported
    // valid but the orientation hasn't been computed yet (zero quaternion),
    // which would produce an invisible zero-length polyline anyway.
    if (forward.magnitude() < 0.001f) {
        presenter->updateAimRay(source, {}, {}, false);
        return;
    }

    // Use this source's hit result (per-source via base class) if any;
    // otherwise extend a fixed forward distance so the user always sees
    // where they're aiming.
    constexpr float kNoHitRange = 4.0f;  // meters
    VROVector3f hitPoint;
    auto hit = getHitResultForSource(source);
    if (hit) {
        hitPoint = hit->getLocation();
    } else {
        hitPoint = origin + forward.scale(kNoHitRange);
    }
    presenter->updateAimRay(source, origin, hitPoint, true /* visible */,
                            hit && !hit->isBackgroundHit());
}

// Bounded evidence only. Actual profile selection does not establish a particular product identity.
void VROInputControllerOpenXR::observeLogitechStylus(XrSession session, XrSpace baseSpace, XrTime time) {
    if (!_logitechStylusAvailable || _stylusObservationCount >= 32 || (_stylusFrames++ % 180) != 0) return;
    ++_stylusObservationCount;
    const char *hands[] = {"/user/hand/left", "/user/hand/right"};
    for (int i = 0; i < 2; ++i) {
        XrPath hand = XR_NULL_PATH, profile = XR_NULL_PATH;
        xrStringToPath(_instance, hands[i], &hand);
        xrStringToPath(_instance, "/interaction_profiles/logitech/mx_ink_stylus_logitech", &profile);
        XrInteractionProfileState current = {XR_TYPE_INTERACTION_PROFILE_STATE};
        XrResult profileResult = xrGetCurrentInteractionProfile(session, hand, &current);
        const bool selected = XR_SUCCEEDED(profileResult) && current.interactionProfile == profile;
        ALOGI("Stylus evidence hand=%d profileResult=%d dedicatedProfile=%d", i, profileResult, (int)selected);
        if (!selected) continue;
        const XrAction actions[] = {i == 0 ? _leftGripPoseAction : _rightGripPoseAction,
            i == 0 ? _leftAimPoseAction : _rightAimPoseAction, _stylusTipActions[i]};
        const XrSpace spaces[] = {i == 0 ? _leftGripSpace : _rightGripSpace,
            i == 0 ? _leftSpace : _rightSpace, _stylusTipSpaces[i]};
        for (int pose = 0; pose < 3; ++pose) {
            if (!actions[pose] || !spaces[pose]) continue;
            XrActionStateGetInfo get = {XR_TYPE_ACTION_STATE_GET_INFO}; get.action = actions[pose];
            XrActionStatePose active = {XR_TYPE_ACTION_STATE_POSE};
            XrResult stateResult = xrGetActionStatePose(session, &get, &active);
            XrSpaceLocation location = {XR_TYPE_SPACE_LOCATION};
            XrResult locateResult = XR_ERROR_POSE_INVALID;
            if (XR_SUCCEEDED(stateResult) && active.isActive) locateResult = xrLocateSpace(spaces[pose], baseSpace, time, &location);
            const XrSpaceLocationFlags required = XR_SPACE_LOCATION_POSITION_VALID_BIT | XR_SPACE_LOCATION_ORIENTATION_VALID_BIT |
                XR_SPACE_LOCATION_POSITION_TRACKED_BIT | XR_SPACE_LOCATION_ORIENTATION_TRACKED_BIT;
            const bool tracked = XR_SUCCEEDED(locateResult) && (location.locationFlags & required) == required;
            ALOGI("Stylus pose hand=%d kind=%d active=%d state=%d locate=%d flags=%llu tracked=%d", i, pose,
                (int)active.isActive, stateResult, locateResult, (unsigned long long)location.locationFlags, (int)tracked);
        }
        if (_stylusForceActions[i]) {
            XrActionStateGetInfo get = {XR_TYPE_ACTION_STATE_GET_INFO}; get.action = _stylusForceActions[i];
            XrActionStateFloat force = {XR_TYPE_ACTION_STATE_FLOAT};
            XrResult result = xrGetActionStateFloat(session, &get, &force);
            ALOGI("Stylus force hand=%d result=%d active=%d value=%f", i, result, (int)force.isActive, force.currentState);
        }
    }
}
