#pragma once

#include <cstdint>
#include <memory>

class VROMatrix4f;

// Render-thread callbacks. All arguments are borrowed for this call only.
// Use one animation sample for both eyes. Never block on JS, audio or device IO.
// Null hands means no valid update: clear stale poses. Layout: VROHandJointsOpenXR.
// Draw with the current GLES context and restore all modified GL state.
class VROSpatialAvatarPass {
public:
    virtual ~VROSpatialAvatarPass() = default;
    virtual void beginFrame(int64_t predictedDisplayTime, const float *hands,
                            int floatCount) = 0;
    virtual void drawEye(int eye, const VROMatrix4f &view, const VROMatrix4f &projection,
                         int width, int height) = 0;
};

// Snapshot once per stereo pair so detaching can't invalidate the second eye.
class VROSpatialAvatarSlot {
    std::shared_ptr<VROSpatialAvatarPass> _pass;
public:
    void set(std::shared_ptr<VROSpatialAvatarPass> pass) {
        std::atomic_store(&_pass, pass);
    }
    std::shared_ptr<VROSpatialAvatarPass> snapshot() const {
        return std::atomic_load(&_pass);
    }
};
