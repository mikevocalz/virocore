#include "VROSpatialAvatarPass.h"
#include <cassert>

struct Probe : VROSpatialAvatarPass {
    int frames = 0;
    void beginFrame(int64_t, const float *, int) override { ++frames; }
    void drawEye(int, const VROMatrix4f &, const VROMatrix4f &, int, int) override {}
};

int main() {
    VROSpatialAvatarSlot slot;
    assert(!slot.snapshot());
    auto probe = std::make_shared<Probe>();
    slot.set(probe);
    auto frame = slot.snapshot();
    slot.set(nullptr);
    assert(!slot.snapshot());
    frame->beginFrame(123, nullptr, 0);
    assert(probe->frames == 1);
}
