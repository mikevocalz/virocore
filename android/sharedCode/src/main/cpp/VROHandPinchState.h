#pragma once
#include <cmath>

enum class VROHandPinchEdge { None, Down, Up, Cancel };

// Which measurement produced the current press. A press latches the metric
// that opened it; samples from the other metric are treated as invalid
// until the press ends. Nothing is latched while released.
enum class VROHandPinchMetric { None, Strength, Distance };

inline bool VROHandSampleIsValid(VROHandPinchMetric metric, float sample) {
    return std::isfinite(sample) && sample >= 0.0f &&
           (metric != VROHandPinchMetric::Strength || sample <= 1.0f);
}

// The renderer must validate a measurement before replacing the last published
// ray. Kept generic so this exact publication gate can be covered by host tests.
template <typename Pose>
inline bool VROHandAcceptPoseSample(bool sampleValid, const Pose &candidate,
                                    bool &heldValid, Pose &heldPose) {
    if (!sampleValid) {
        return false;
    }
    heldPose = candidate;
    heldValid = true;
    return true;
}

class VROHandPinchState {
public:
    // Pinch starts disarmed to avoid phantom presses when tracking begins
    // mid-gesture. Grab callers may opt into first-sample edge detection.
    explicit VROHandPinchState(bool initiallyArmed = false) : armed(initiallyArmed) {}
    // Invalid samples (tracking dropout, aim lost, non-finite values) a press
    // survives before it cancels. The caller keeps the last valid pose for the
    // same number of frames so the ray does not jump.
    //
    // Why 3: a cancelled press lifts the pen, so a one-frame dropout splits a
    // stroke in two. Holding longer than a few frames keeps ink flowing after
    // the hand has already opened, which draws a tail the user never made.
    // At 72-90 Hz, 3 frames is 33-42 ms: enough to ride out the single bad
    // probes seen on Quest, short enough that stuck ink stays sub-perceptual.
    // Lower it toward 1 if stuck ink is reported; raise it if strokes split.
    // Candidate value; not device qualified.
    static constexpr int kInvalidSampleGraceFrames = 3;

    // Joint-distance metric (thumb tip to index tip). Candidate 20 mm press /
    // 25 mm release; not device qualified.
    VROHandPinchEdge updateDistance(bool active, float metres) {
        const bool valid = active && std::isfinite(metres) && metres >= 0;
        return updateThresholds(VROHandPinchMetric::Distance, valid,
                                metres <= 0.020f, metres >= 0.025f);
    }

    // FB aim pinch-strength metric. Candidate 0.75 press / 0.55 release; not
    // device qualified.
    VROHandPinchEdge update(bool active, float strength) {
        const bool valid = active && std::isfinite(strength);
        return updateThresholds(VROHandPinchMetric::Strength, valid,
                                strength >= 0.75f, strength <= 0.55f);
    }

    // Immediate cancel with no grace: system gesture, menu press, controller
    // takeover, hand tracking disabled, tracker destroyed. Emits Cancel once
    // if a press was open, then disarms so the next press needs a released
    // sample first.
    VROHandPinchEdge cancel() {
        const bool wasPressed = pressed;
        resetToDisarmed();
        return wasPressed ? VROHandPinchEdge::Cancel : VROHandPinchEdge::None;
    }

    // A frame with no usable reading at all (tracking lost, joints invalid).
    // Counts against the grace window while pressed; disarms while released.
    // Before the first valid sample there is nothing to disarm, so an initial
    // arm survives the untracked frames that precede the hand coming into view.
    VROHandPinchEdge invalidSample() {
        return updateThresholds(metric, /*valid=*/false, /*press=*/false, /*release=*/false);
    }

    bool isPressed() const { return pressed; }
    bool isArmed() const { return armed; }
    VROHandPinchMetric latchedMetric() const { return metric; }
    int invalidSampleCount() const { return invalidSamples; }

private:
    VROHandPinchEdge updateThresholds(VROHandPinchMetric sampleMetric, bool valid,
                                      bool press, bool release) {
        if (pressed) {
            // Locked to the metric that opened the press. A sample from the
            // other metric is a dropout, never a reading.
            if (sampleMetric != metric) valid = false;
            if (!valid) {
                if (++invalidSamples >= kInvalidSampleGraceFrames) {
                    resetToDisarmed();
                    return VROHandPinchEdge::Cancel;
                }
                return VROHandPinchEdge::None;
            }
            invalidSamples = 0;
            if (release) {
                pressed = false;
                metric = VROHandPinchMetric::None;
                return VROHandPinchEdge::Up;
            }
            return VROHandPinchEdge::None;
        }

        // Released. The metric may change freely, but a new metric must show
        // a released sample before it can arm, same as the first sample ever.
        if (sampleMetric != lastMetric) {
            // Preserve an explicit initial arm (used by grab) on its first
            // metric. A metric switch after sampling still requires a fresh
            // released sample; resetToDisarmed() clears lastMetric on cancel.
            if (lastMetric != VROHandPinchMetric::None) armed = false;
            lastMetric = sampleMetric;
        }
        if (!valid) {
            if (sampled) armed = false;
            return VROHandPinchEdge::None;
        }
        sampled = true;
        if (!armed) {
            if (release) armed = true;
            return VROHandPinchEdge::None;
        }
        if (press) {
            pressed = true;
            metric = sampleMetric;
            invalidSamples = 0;
            return VROHandPinchEdge::Down;
        }
        return VROHandPinchEdge::None;
    }

    void resetToDisarmed() {
        pressed = false;
        armed = false;
        invalidSamples = 0;
        metric = VROHandPinchMetric::None;
        lastMetric = VROHandPinchMetric::None;
    }

    bool pressed = false;
    // Disarmed at start. A hand that is already pinching when tracking begins
    // (or resumes, or is re-enabled) must open before it can click.
    bool armed = false;
    bool sampled = false;  // a valid reading has been seen
    int invalidSamples = 0;
    VROHandPinchMetric metric = VROHandPinchMetric::None;      // latched by the open press
    VROHandPinchMetric lastMetric = VROHandPinchMetric::None;  // last metric sampled while released
};

inline bool VROHandDirectionIsValid(float x, float y, float z) {
    const float squared = x*x + y*y + z*z;
    return std::isfinite(squared) && squared > 1e-12f;
}
