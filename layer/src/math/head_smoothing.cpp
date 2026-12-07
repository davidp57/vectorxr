#include "depthxr/head_smoothing.h"

#include <algorithm>
#include <cmath>

namespace depthxr {
namespace {

constexpr double kPi = 3.14159265358979323846;

// Hamilton product: QuatMultiply(a, b) applies b, then a.
HeadQuaternion QuatMultiply(const HeadQuaternion& a, const HeadQuaternion& b) {
    return {a.w * b.x + a.x * b.w + a.y * b.z - a.z * b.y,
            a.w * b.y - a.x * b.z + a.y * b.w + a.z * b.x,
            a.w * b.z + a.x * b.y - a.y * b.x + a.z * b.w,
            a.w * b.w - a.x * b.x - a.y * b.y - a.z * b.z};
}

HeadQuaternion Conjugate(const HeadQuaternion& q) {
    return {-q.x, -q.y, -q.z, q.w};
}

double Dot(const HeadQuaternion& a, const HeadQuaternion& b) {
    return a.x * b.x + a.y * b.y + a.z * b.z + a.w * b.w;
}

HeadQuaternion Negated(const HeadQuaternion& q) {
    return {-q.x, -q.y, -q.z, -q.w};
}

HeadQuaternion Normalized(const HeadQuaternion& q) {
    const double n = std::sqrt(Dot(q, q));
    if (!std::isfinite(n) || n < 1e-9) {
        return {};
    }
    return {q.x / n, q.y / n, q.z / n, q.w / n};
}

HeadVector Rotate(const HeadQuaternion& q, const HeadVector& v) {
    const HeadQuaternion r = QuatMultiply(QuatMultiply(q, HeadQuaternion{v.x, v.y, v.z, 0.0}), Conjugate(q));
    return {r.x, r.y, r.z};
}

HeadVector Add(const HeadVector& a, const HeadVector& b) {
    return {a.x + b.x, a.y + b.y, a.z + b.z};
}

HeadVector Subtract(const HeadVector& a, const HeadVector& b) {
    return {a.x - b.x, a.y - b.y, a.z - b.z};
}

HeadVector Scale(const HeadVector& v, double s) {
    return {v.x * s, v.y * s, v.z * s};
}

double Length(const HeadVector& v) {
    return std::sqrt(v.x * v.x + v.y * v.y + v.z * v.z);
}

// From a towards b by t, along the shorter arc.
HeadQuaternion Slerp(const HeadQuaternion& a, HeadQuaternion b, double t) {
    double cosine = Dot(a, b);
    if (cosine < 0.0) {
        b = Negated(b);
        cosine = -cosine;
    }
    if (cosine > 0.9995) {
        return Normalized({a.x + (b.x - a.x) * t, a.y + (b.y - a.y) * t, a.z + (b.z - a.z) * t,
                           a.w + (b.w - a.w) * t});
    }
    const double theta = std::acos(std::clamp(cosine, -1.0, 1.0));
    const double sine = std::sin(theta);
    const double wa = std::sin((1.0 - t) * theta) / sine;
    const double wb = std::sin(t * theta) / sine;
    return Normalized({a.x * wa + b.x * wb, a.y * wa + b.y * wb, a.z * wa + b.z * wb, a.w * wa + b.w * wb});
}

} // namespace

SmoothingPose SmoothingIdentity() {
    return {};
}

SmoothingPose Multiply(const SmoothingPose& a, const SmoothingPose& b) {
    return {Normalized(QuatMultiply(b.orientation, a.orientation)), Add(Rotate(b.orientation, a.position), b.position)};
}

SmoothingPose Invert(const SmoothingPose& pose) {
    const HeadQuaternion inverse = Conjugate(Normalized(pose.orientation));
    return {inverse, Scale(Rotate(inverse, pose.position), -1.0)};
}

double HeadPoseFilter::Alpha(double cutoff_hz, double dt_seconds) {
    const double tau = 1.0 / (2.0 * kPi * std::max(cutoff_hz, 1e-3));
    return 1.0 / (1.0 + tau / dt_seconds);
}

double HeadPoseFilter::AngleBetween(const HeadQuaternion& a, const HeadQuaternion& b) {
    const HeadQuaternion r = QuatMultiply(Conjugate(a), b);
    return 2.0 * std::atan2(std::sqrt(r.x * r.x + r.y * r.y + r.z * r.z), std::abs(r.w));
}

SmoothingPose HeadPoseFilter::Update(const SmoothingPose& raw, double seconds, const HeadSmoothingTuning& tuning) {
    SmoothingPose in = raw;
    in.orientation = Normalized(in.orientation);

    const double dt = seconds - last_seconds_;
    if (initialized_ && (!(dt > 0.0) || dt > kMaxGapSeconds)) {
        initialized_ = false;
    }
    if (initialized_) {
        // q and -q are the same rotation: stay in the last sample's hemisphere.
        if (Dot(in.orientation, last_raw_.orientation) < 0.0) {
            in.orientation = Negated(in.orientation);
        }
        if (AngleBetween(in.orientation, last_raw_.orientation) > kJumpRadians ||
            Length(Subtract(in.position, last_raw_.position)) > kJumpMeters) {
            initialized_ = false;
            ++jumps_;
        }
    }
    if (!initialized_) {
        initialized_ = true;
        last_seconds_ = seconds;
        last_raw_ = in;
        filtered_ = in;
        angular_speed_ = 0.0;
        linear_speed_ = 0.0;
        return filtered_;
    }

    const double angular_speed = AngleBetween(in.orientation, last_raw_.orientation) / dt;
    angular_speed_ += Alpha(tuning.rotation.d_cutoff_hz, dt) * (angular_speed - angular_speed_);
    const double rotation_cutoff = tuning.rotation.min_cutoff_hz + tuning.rotation.beta * angular_speed_;
    filtered_.orientation = Slerp(filtered_.orientation, in.orientation, Alpha(rotation_cutoff, dt));

    if (tuning.smooth_position) {
        const double linear_speed = Length(Subtract(in.position, last_raw_.position)) / dt;
        linear_speed_ += Alpha(tuning.position.d_cutoff_hz, dt) * (linear_speed - linear_speed_);
        const double position_cutoff = tuning.position.min_cutoff_hz + tuning.position.beta * linear_speed_;
        filtered_.position = Add(filtered_.position,
                                 Scale(Subtract(in.position, filtered_.position), Alpha(position_cutoff, dt)));
    } else {
        filtered_.position = in.position;
        linear_speed_ = 0.0;
    }

    last_seconds_ = seconds;
    last_raw_ = in;
    return filtered_;
}

SmoothingPose HeadViewCorrection(const SmoothingPose& head_in_space, const SmoothingPose& delta) {
    return Multiply(Invert(head_in_space), Multiply(delta, head_in_space));
}

SmoothingPose ViewSpaceCorrection(const SmoothingPose& offset, const SmoothingPose& delta) {
    return Multiply(offset, Multiply(delta, Invert(offset)));
}

HeadSmoothingFrames::Frame HeadSmoothingFrames::For(std::int64_t time,
                                                    const std::function<std::optional<SmoothingPose>()>& locate_head,
                                                    const HeadSmoothingTuning& tuning,
                                                    bool active) {
    for (const Frame& frame : frames_) {
        if (frame.time == time) {
            return frame;
        }
    }
    // An older frame not seen yet: the latest correction.
    if (time <= last_time_) {
        return latest_;
    }
    const std::optional<SmoothingPose> head = locate_head ? locate_head() : std::nullopt;
    if (!head) {
        return latest_;
    }
    last_time_ = time;
    if (first_time_ == 0) {
        first_time_ = time;
    }
    if (reset_pending_) {
        filter_.Reset();
        reset_pending_ = false;
    }

    const SmoothingPose filtered = filter_.Update(*head, static_cast<double>(time - first_time_) * 1e-9, tuning);
    Frame frame;
    frame.time = time;
    frame.active = active;
    frame.delta = active ? Multiply(filtered, Invert(*head)) : SmoothingIdentity();
    frames_.push_back(frame);
    while (frames_.size() > kKeptFrames) {
        frames_.pop_front();
    }
    latest_ = frame;
    return frame;
}

void HeadSmoothingFrames::Clear() {
    filter_.Reset();
    frames_.clear();
    latest_ = Frame{};
    last_time_ = 0;
    first_time_ = 0;
    reset_pending_ = false;
}

} // namespace depthxr
