#pragma once

#include <cstddef>
#include <cstdint>
#include <deque>
#include <functional>
#include <optional>

#include "depthxr/head_prediction.h"

namespace depthxr {

// Head Smoothing: a One-Euro filter on the head pose, so that what a game
// draws attached to the head (DCS's AH-64D IHADSS) stops shaking with the
// pilot's heartbeat and small neck movements.
//
// It sits where VectorXR asks the runtime for poses: every head-related answer
// (xrLocateViews, and xrLocateSpace with a VIEW space on one side) comes back
// as if the head were where the filter puts it. The game renders from that
// head and declares it in xrEndFrame unchanged, so the compositor re-aligns
// the frame to the real head at display time: the world stays locked to the
// real head and only the head-attached symbology is steadied. Quad views,
// Pivot and Frame Generation all start from the same smoothed head.
//
// Declaring the real pose instead, while rendering from the smoothed one,
// leaves nothing to re-align: the whole picture lags behind every head turn
// (tried in flight: instant nausea). Do not.
//
// From dcs-hmd-smoothing (https://github.com/davidp57/dcs-hmd-smoothing),
// validated in flight in DCS on 2026-11-14.

// A rigid pose. Multiply(a, b) applies a, then b, as XrMath's Pose::Multiply.
struct SmoothingPose {
    HeadQuaternion orientation;
    HeadVector position;
};

SmoothingPose SmoothingIdentity();
SmoothingPose Multiply(const SmoothingPose& a, const SmoothingPose& b);
SmoothingPose Invert(const SmoothingPose& pose);

// One-Euro filter parameters (Casiez, Roussel, Vogel, CHI 2012).
struct OneEuroParams {
    double min_cutoff_hz{1.0}; // cutoff at rest: lower is smoother, with more lag on slow motion
    double beta{0.0};          // cutoff added per unit of speed (rad/s, or m/s)
    double d_cutoff_hz{1.0};   // cutoff of the speed estimate
};

struct HeadSmoothingTuning {
    OneEuroParams rotation{1.0, 2.0, 1.0};
    OneEuroParams position{0.5, 20.0, 1.0};
    // Off: the position is handed out raw (only orientation is smoothed).
    bool smooth_position{true};
};

// The filter on a rigid pose. Orientation: a slerp from the last filtered
// orientation towards the new one, its alpha driven by the filtered angular
// speed. Position: the same on the vector, driven by the linear speed. Slow
// motion keeps a low cutoff (the tremor is filtered out), fast motion raises
// it (little lag).
class HeadPoseFilter {
public:
    // A step larger than this between two samples is a recentering or a
    // tracking glitch, not a head movement: the filter restarts from the new
    // pose instead of gliding to it.
    static constexpr double kJumpRadians = 0.5235987755982988; // 30 degrees
    static constexpr double kJumpMeters = 0.25;
    // Beyond this gap the history means nothing (a pause, a menu, a load).
    static constexpr double kMaxGapSeconds = 0.25;

    void Reset() { initialized_ = false; }

    // The raw pose at `seconds` (increasing); returns the filtered pose.
    SmoothingPose Update(const SmoothingPose& raw, double seconds, const HeadSmoothingTuning& tuning);

    std::uint64_t Jumps() const { return jumps_; }

    static double Alpha(double cutoff_hz, double dt_seconds);
    // The angle (radians, 0 to pi) of the rotation between two unit
    // quaternions, with atan2 on the relative quaternion: 2*acos(|dot|) cannot
    // resolve angles as small as the tremor.
    static double AngleBetween(const HeadQuaternion& a, const HeadQuaternion& b);

private:
    bool initialized_{false};
    double last_seconds_{0.0};
    SmoothingPose last_raw_{};
    SmoothingPose filtered_{};
    double angular_speed_{0.0};
    double linear_speed_{0.0};
    std::uint64_t jumps_{0};
};

// The correction of one frame, in head coordinates: filtered head =
// Multiply(delta, real head).
//
// For a pose rigidly attached to the head (an eye, a quad views focus view)
// located in a base space where the head is `head_in_space`:
//   smoothed pose = Multiply(pose, HeadViewCorrection(head_in_space, delta)).
// Every view of a frame gets the same correction, so the eyes' separation and
// the quad views layout are untouched.
SmoothingPose HeadViewCorrection(const SmoothingPose& head_in_space, const SmoothingPose& delta);

// For a VIEW space created with `offset` (its poseInReferenceSpace), the
// smoothed space is K * space, K = ViewSpaceCorrection(offset, delta):
//   the VIEW space located in another space: Multiply(K, pose);
//   another space located in the VIEW space: Multiply(pose, Invert(K)).
// A VIEW space located in a VIEW space is unchanged (both move together).
SmoothingPose ViewSpaceCorrection(const SmoothingPose& offset, const SmoothingPose& delta);

// One correction per display time. The filter runs once for each new display
// time the head is asked for: a game that locates the same frame several
// times (DCS does) gets the same correction each time, so every pose of a
// frame agrees, and the filter's step is the real frame interval. An older or
// failed time reuses the latest correction.
class HeadSmoothingFrames {
public:
    struct Frame {
        std::int64_t time{0};
        SmoothingPose delta{};
        bool active{false}; // false: the real pose is handed out unchanged
    };

    static constexpr std::size_t kKeptFrames = 16;

    // `locate_head` gives the real head (VIEW in LOCAL) at `time`, or nothing.
    // The filter runs even while `active` is false, so that turning it on
    // does not jump.
    Frame For(std::int64_t time,
              const std::function<std::optional<SmoothingPose>()>& locate_head,
              const HeadSmoothingTuning& tuning,
              bool active);

    // A recentering is coming: the next frame restarts the filter.
    void RequestReset() { reset_pending_ = true; }
    void Clear();

    std::uint64_t Jumps() const { return filter_.Jumps(); }

private:
    HeadPoseFilter filter_;
    std::deque<Frame> frames_;
    Frame latest_{};
    std::int64_t last_time_{0};
    std::int64_t first_time_{0};
    bool reset_pending_{false};
};

} // namespace depthxr
