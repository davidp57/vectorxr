#include "depthxr/head_smoothing.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <functional>
#include <iostream>
#include <optional>
#include <random>
#include <stdexcept>
#include <string>
#include <vector>

// Head Smoothing's filter and pose corrections, outside of any runtime. Ported
// from dcs-hmd-smoothing's tests (validated in flight).

namespace {

using namespace depthxr;

constexpr double kPi = 3.14159265358979323846;
constexpr std::int64_t kFrameNs = 11'111'111; // 90 Hz

void Expect(bool condition, const std::string& message) {
    if (!condition) {
        throw std::runtime_error(message);
    }
}

double Degrees(double radians) {
    return radians * 180.0 / kPi;
}

HeadQuaternion AxisAngle(double x, double y, double z, double degrees) {
    const double half = degrees * kPi / 360.0;
    const double s = std::sin(half);
    return {x * s, y * s, z * s, std::cos(half)};
}

SmoothingPose Rotation(const HeadQuaternion& q) {
    return {q, {}};
}

SmoothingPose Translation(double x, double y, double z) {
    return {{}, {x, y, z}};
}

// Pitch first, then yaw, then the position.
SmoothingPose MakePose(double yaw_degrees, double pitch_degrees, HeadVector position) {
    SmoothingPose pose = Multiply(Rotation(AxisAngle(1, 0, 0, pitch_degrees)), Rotation(AxisAngle(0, 1, 0, yaw_degrees)));
    pose.position = position;
    return pose;
}

double AngleDegrees(const SmoothingPose& a, const SmoothingPose& b) {
    return Degrees(HeadPoseFilter::AngleBetween(a.orientation, b.orientation));
}

double Distance(const HeadVector& a, const HeadVector& b) {
    return std::sqrt((a.x - b.x) * (a.x - b.x) + (a.y - b.y) * (a.y - b.y) + (a.z - b.z) * (a.z - b.z));
}

bool Near(const SmoothingPose& a, const SmoothingPose& b, double degrees = 1e-6, double meters = 1e-9) {
    return AngleDegrees(a, b) < degrees && Distance(a.position, b.position) < meters;
}

HeadSmoothingTuning Validated() {
    return HeadSmoothingTuning{};
}

void TestDefaultsAreTheValidatedOnes() {
    const HeadSmoothingTuning tuning;
    Expect(tuning.rotation.min_cutoff_hz == 1.0 && tuning.rotation.beta == 2.0 && tuning.rotation.d_cutoff_hz == 1.0,
           "orientation defaults are not the ones validated in flight");
    Expect(tuning.position.min_cutoff_hz == 0.5 && tuning.position.beta == 20.0 && tuning.position.d_cutoff_hz == 1.0,
           "position defaults are not the ones validated in flight");
    Expect(tuning.smooth_position, "position smoothing is off by default");
}

void TestPoseAlgebra() {
    const SmoothingPose a = MakePose(30, -10, {0.1, 1.2, -0.3});
    const SmoothingPose b = MakePose(-70, 5, {1.0, 0.0, 2.0});
    Expect(Near(Multiply(a, Invert(a)), SmoothingIdentity()), "a * a^-1 is not the identity");
    Expect(Near(Multiply(Multiply(a, b), Invert(b)), a, 1e-6, 1e-9), "(a * b) * b^-1 is not a");
    // Multiply(a, b) applies a, then b: a point at a's origin lands at b applied to a's position.
    const SmoothingPose ab = Multiply(a, b);
    const SmoothingPose b_of_a = Multiply(Translation(a.position.x, a.position.y, a.position.z), b);
    Expect(Distance(ab.position, b_of_a.position) < 1e-9, "Multiply does not apply a, then b");
}

// A head held still with a 0.1 degree, 6 Hz tremor plus noise.
void TestTremorIsReduced() {
    HeadPoseFilter filter;
    std::mt19937 random(1);
    std::normal_distribution<double> noise(0.0, 0.01);
    const SmoothingPose still = MakePose(0, 0, {0, 1.2, 0});
    double raw_square = 0.0;
    double filtered_square = 0.0;
    int count = 0;
    for (int k = 0; k < 900; ++k) {
        const double t = k / 90.0;
        const double yaw = 0.1 * std::sin(2.0 * kPi * 6.0 * t) + noise(random);
        const SmoothingPose raw = MakePose(yaw, noise(random), {0, 1.2, 0});
        const SmoothingPose out = filter.Update(raw, t, Validated());
        if (k > 180) { // after 2 s settling
            raw_square += std::pow(AngleDegrees(raw, still), 2.0);
            filtered_square += std::pow(AngleDegrees(out, still), 2.0);
            ++count;
        }
    }
    const double raw_rms = std::sqrt(raw_square / count);
    const double filtered_rms = std::sqrt(filtered_square / count);
    Expect(filtered_rms < raw_rms / 3.0,
           "tremor not reduced enough: " + std::to_string(raw_rms) + " -> " + std::to_string(filtered_rms) + " deg RMS");
}

// A steady 90 deg/s head turn: beta keeps the lag small.
void TestFastTurnLagIsBounded() {
    HeadPoseFilter filter;
    double lag = 0.0;
    for (int k = 0; k < 180; ++k) {
        const double t = k / 90.0;
        const SmoothingPose raw = MakePose(90.0 * t, 0, {0, 1.2, 0});
        lag = AngleDegrees(raw, filter.Update(raw, t, Validated()));
    }
    Expect(lag < 8.0, "lag in a 90 deg/s turn: " + std::to_string(lag) + " deg");
}

// A recentering is a jump, not a slow glide.
void TestJumpRestarts() {
    HeadPoseFilter filter;
    for (int k = 0; k < 90; ++k) {
        filter.Update(MakePose(0, 0, {0, 1.2, 0}), k / 90.0, Validated());
    }
    const SmoothingPose jumped = MakePose(120, 0, {0.5, 1.2, 0});
    Expect(Near(filter.Update(jumped, 1.0, Validated()), jumped), "the recentering jump was smoothed");
    Expect(filter.Jumps() == 1, "the jump was not counted");
}

// After a gap (a pause, a load), the filter starts again from the head.
void TestGapRestarts() {
    HeadPoseFilter filter;
    filter.Update(MakePose(0, 0, {0, 1.2, 0}), 0.0, Validated());
    const SmoothingPose later = MakePose(10, 0, {0, 1.2, 0});
    Expect(Near(filter.Update(later, 1.0, Validated()), later), "a 1 s gap was smoothed over");
}

void TestPositionCanStayRaw() {
    HeadSmoothingTuning tuning;
    tuning.smooth_position = false;
    HeadPoseFilter filter;
    filter.Update(MakePose(0, 0, {0, 1.2, 0}), 0.0, tuning);
    const SmoothingPose moved = MakePose(0.5, 0, {0.02, 1.2, 0});
    const SmoothingPose out = filter.Update(moved, 1.0 / 90.0, tuning);
    Expect(Distance(out.position, moved.position) < 1e-12, "position was smoothed with smooth_position off");
    Expect(AngleDegrees(out, moved) > 0.01, "orientation was not smoothed");
}

// Both eyes get one rigid correction: the smoothed eye is the eye on the
// smoothed head, the eyes' separation is kept, in any base space.
void TestViewCorrection() {
    const SmoothingPose head_local = MakePose(30, -10, {0.1, 1.2, -0.3});
    const SmoothingPose filtered_local = MakePose(30.4, -9.8, {0.101, 1.2, -0.302});
    const SmoothingPose delta = Multiply(filtered_local, Invert(head_local));
    Expect(Near(Multiply(delta, head_local), filtered_local, 1e-6, 1e-9), "delta * head is not the filtered head");

    const SmoothingPose local_in_stage = MakePose(-70, 0, {1.0, 0.0, 2.0});
    const SmoothingPose head_stage = Multiply(head_local, local_in_stage);
    const SmoothingPose filtered_stage = Multiply(filtered_local, local_in_stage);
    const SmoothingPose left_in_head = Translation(-0.0315, 0, 0);
    const SmoothingPose right_in_head = Translation(0.0315, 0, 0);
    const SmoothingPose correction = HeadViewCorrection(head_stage, delta);
    const SmoothingPose left = Multiply(Multiply(left_in_head, head_stage), correction);
    const SmoothingPose right = Multiply(Multiply(right_in_head, head_stage), correction);
    Expect(Near(left, Multiply(left_in_head, filtered_stage), 1e-6, 1e-9), "smoothed left eye misplaced");
    Expect(std::abs(Distance(left.position, right.position) - 0.063) < 1e-9, "the eyes' separation changed");

    // Quad views: focus views rotated towards the gaze get the same correction.
    const SmoothingPose focus_in_head = MakePose(5, -3, {-0.0315, 0, 0});
    const SmoothingPose focus = Multiply(Multiply(focus_in_head, head_stage), correction);
    Expect(Near(focus, Multiply(focus_in_head, filtered_stage), 1e-6, 1e-9), "smoothed focus view misplaced");
}

// xrLocateSpace with a VIEW space (created with an offset) on either side
// agrees with the smoothed head the views use.
void TestViewSpaceCorrection() {
    const SmoothingPose head = MakePose(10, 5, {0, 1.2, 0});
    const SmoothingPose filtered = MakePose(10.3, 5.1, {0.001, 1.2, 0});
    const SmoothingPose delta = Multiply(filtered, Invert(head));
    const SmoothingPose offset = MakePose(0, 0, {0, 0, -0.1});
    const SmoothingPose k = ViewSpaceCorrection(offset, delta);

    const SmoothingPose space_side = Multiply(k, Multiply(offset, head));
    Expect(Near(space_side, Multiply(offset, filtered), 1e-6, 1e-9), "VIEW located in a space: wrong pose");

    const SmoothingPose x = MakePose(0, 0, {0.2, 1.0, -0.5});
    const SmoothingPose base_side = Multiply(Multiply(x, Invert(Multiply(offset, head))), Invert(k));
    Expect(Near(base_side, Multiply(x, Invert(Multiply(offset, filtered))), 1e-6, 1e-9),
           "a space located in VIEW: wrong pose");
}

// One correction per display time: the same frame asked again gets the same
// answer without running the filter; an older time gets the latest.
void TestOneCorrectionPerFrame() {
    HeadSmoothingFrames frames;
    int locates = 0;
    double yaw = 0.0;
    const auto head = [&]() -> std::optional<SmoothingPose> {
        ++locates;
        return MakePose(yaw, 0, {0, 1.2, 0});
    };
    std::int64_t time = 1'000'000'000;
    for (int k = 0; k < 20; ++k) {
        yaw = 0.2 * std::sin(k * 0.7);
        frames.For(time, head, Validated(), true);
        time += kFrameNs;
    }
    yaw = 1.0;
    const HeadSmoothingFrames::Frame first = frames.For(time, head, Validated(), true);
    const int after_first = locates;
    yaw = 5.0; // what the head would be now: not asked for again
    const HeadSmoothingFrames::Frame again = frames.For(time, head, Validated(), true);
    Expect(locates == after_first, "the same display time ran the filter twice");
    Expect(Near(first.delta, again.delta), "the same display time got another correction");
    Expect(!Near(first.delta, SmoothingIdentity()), "an active frame got no correction");

    // Older than the latest and not kept: the latest, no filter run.
    const HeadSmoothingFrames::Frame old = frames.For(time - 30 * kFrameNs, head, Validated(), true);
    Expect(locates == after_first && old.time == first.time, "an older display time ran the filter");

    // A failed locate: the latest correction.
    const auto failed = []() -> std::optional<SmoothingPose> { return std::nullopt; };
    const HeadSmoothingFrames::Frame missing = frames.For(time + kFrameNs, failed, Validated(), true);
    Expect(missing.time == first.time, "a failed locate did not reuse the latest correction");
}

// Off: the real pose goes through, but the filter keeps running, so that
// turning it on does not jump.
void TestInactiveKeepsFiltering() {
    // The same slow 10 deg/s turn, seen by a filter turned off and by one on
    // all along.
    HeadSmoothingFrames off_then_on;
    HeadSmoothingFrames always_on;
    double yaw = 0.0;
    const auto head = [&]() -> std::optional<SmoothingPose> { return MakePose(yaw, 0, {0, 1.2, 0}); };
    std::int64_t time = 1'000'000'000;
    for (int k = 0; k < 90; ++k) {
        yaw = 10.0 * k / 90.0;
        const HeadSmoothingFrames::Frame frame = off_then_on.For(time, head, Validated(), false);
        Expect(!frame.active && Near(frame.delta, SmoothingIdentity()), "an inactive frame was corrected");
        always_on.For(time, head, Validated(), true);
        time += kFrameNs;
    }
    yaw += 10.0 / 90.0;
    const HeadSmoothingFrames::Frame on = off_then_on.For(time, head, Validated(), true);
    const HeadSmoothingFrames::Frame reference = always_on.For(time, head, Validated(), true);
    // Turned on mid-turn, the correction is at once the one of a filter that
    // never stopped: the filter kept running while off, so nothing restarts.
    const double degrees = Degrees(HeadPoseFilter::AngleBetween(on.delta.orientation, HeadQuaternion{}));
    Expect(on.active && degrees > 0.5 && Near(on.delta, reference.delta),
           "turning on mid-turn did not resume the running filter (" + std::to_string(degrees) + " deg)");
}

// A pending recentering restarts the filter on the next frame: no correction.
void TestResetRequest() {
    HeadSmoothingFrames frames;
    double yaw = 0.0;
    const auto head = [&]() -> std::optional<SmoothingPose> { return MakePose(yaw, 0, {0, 1.2, 0}); };
    std::int64_t time = 1'000'000'000;
    for (int k = 0; k < 30; ++k) {
        yaw = 0.3 * std::sin(k * 0.9);
        frames.For(time, head, Validated(), true);
        time += kFrameNs;
    }
    frames.RequestReset();
    yaw = 3.0;
    const HeadSmoothingFrames::Frame frame = frames.For(time, head, Validated(), true);
    Expect(Near(frame.delta, SmoothingIdentity(), 1e-6, 1e-9), "the filter did not restart on the recentering");
}

} // namespace

int main() {
    const std::vector<std::pair<const char*, void (*)()>> tests = {
        {"defaults are the validated ones", TestDefaultsAreTheValidatedOnes},
        {"pose algebra", TestPoseAlgebra},
        {"tremor is reduced", TestTremorIsReduced},
        {"fast turn lag is bounded", TestFastTurnLagIsBounded},
        {"jump restarts", TestJumpRestarts},
        {"gap restarts", TestGapRestarts},
        {"position can stay raw", TestPositionCanStayRaw},
        {"view correction", TestViewCorrection},
        {"view space correction", TestViewSpaceCorrection},
        {"one correction per frame", TestOneCorrectionPerFrame},
        {"inactive keeps filtering", TestInactiveKeepsFiltering},
        {"reset request", TestResetRequest},
    };
    int failures = 0;
    for (const auto& [name, test] : tests) {
        try {
            test();
            std::cout << "[PASS] " << name << '\n';
        } catch (const std::exception& error) {
            ++failures;
            std::cout << "[FAIL] " << name << ": " << error.what() << '\n';
        }
    }
    return failures == 0 ? 0 : 1;
}
