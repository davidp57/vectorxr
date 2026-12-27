#include <windows.h>

#include "depthxr/openxr_layer.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <functional>
#include <iostream>
#include <map>
#include <mutex>
#include <optional>
#include <stdexcept>
#include <string>
#include <vector>

// Head Smoothing through the layer's own locates, against a stand-in runtime
// whose head shakes: every call that answers the head (xrLocateViews,
// xrLocateSpace, the batched xrLocateSpaces) must answer the same smoothed
// one, with Performance Crop and emulated quad views too.

namespace {

constexpr XrTime kMs = 1'000'000;
constexpr XrTime kFrame = 11 * kMs;
constexpr XrTime kStart = 2'000 * kMs;
constexpr XrSpaceLocationFlags kValidPose =
    XR_SPACE_LOCATION_ORIENTATION_VALID_BIT | XR_SPACE_LOCATION_POSITION_VALID_BIT;
const XrSession kSession = reinterpret_cast<XrSession>(std::uintptr_t{0x71});
const XrSpace kControllerSpace = reinterpret_cast<XrSpace>(std::uintptr_t{3});

void Expect(bool condition, const std::string& message) {
    if (!condition) {
        throw std::runtime_error(message);
    }
}

XrQuaternionf Multiply(const XrQuaternionf& a, const XrQuaternionf& b) {
    return {a.w * b.x + a.x * b.w + a.y * b.z - a.z * b.y, a.w * b.y - a.x * b.z + a.y * b.w + a.z * b.x,
            a.w * b.z + a.x * b.y - a.y * b.x + a.z * b.w, a.w * b.w - a.x * b.x - a.y * b.y - a.z * b.z};
}

XrVector3f Rotate(const XrQuaternionf& q, const XrVector3f& v) {
    const XrVector3f t{2 * (q.y * v.z - q.z * v.y), 2 * (q.z * v.x - q.x * v.z), 2 * (q.x * v.y - q.y * v.x)};
    return {v.x + q.w * t.x + q.y * t.z - q.z * t.y, v.y + q.w * t.y + q.z * t.x - q.x * t.z,
            v.z + q.w * t.z + q.x * t.y - q.y * t.x};
}

XrPosef Compose(const XrPosef& parent, const XrPosef& child) {
    const XrVector3f offset = Rotate(parent.orientation, child.position);
    return {Multiply(parent.orientation, child.orientation),
            {offset.x + parent.position.x, offset.y + parent.position.y, offset.z + parent.position.z}};
}

XrPosef Inverse(const XrPosef& pose) {
    const XrQuaternionf conjugate{-pose.orientation.x, -pose.orientation.y, -pose.orientation.z, pose.orientation.w};
    return {conjugate, Rotate(conjugate, {-pose.position.x, -pose.position.y, -pose.position.z})};
}

double Degrees(const XrPosef& a, const XrPosef& b) {
    const XrQuaternionf d =
        Multiply({-a.orientation.x, -a.orientation.y, -a.orientation.z, a.orientation.w}, b.orientation);
    const double axis = std::sqrt(static_cast<double>(d.x) * d.x + static_cast<double>(d.y) * d.y +
                                  static_cast<double>(d.z) * d.z);
    return 2.0 * std::atan2(axis, std::abs(static_cast<double>(d.w))) * 180.0 / 3.14159265358979323846;
}

double Meters(const XrPosef& a, const XrPosef& b) {
    return std::sqrt(std::pow(a.position.x - b.position.x, 2) + std::pow(a.position.y - b.position.y, 2) +
                     std::pow(a.position.z - b.position.z, 2));
}

bool Same(const XrPosef& a, const XrPosef& b) {
    return Degrees(a, b) < 2e-3 && Meters(a, b) < 1e-5;
}

struct FakeRuntime {
    inline static std::map<XrSpace, XrReferenceSpaceType> spaces;
    inline static std::uintptr_t next_handle = 0x100;

    // Held still, but for a tremor: one frame a degree and two millimetres to
    // one side, the next to the other.
    static XrPosef Head(XrTime time) {
        const float side = ((time - kStart) / kFrame) % 2 == 0 ? 1.0f : -1.0f;
        const float half = side * 0.5f * 3.14159265f / 180.0f;
        return {{0.0f, std::sin(half), 0.0f, std::cos(half)}, {side * 0.002f, 1.2f, 0.0f}};
    }
    static XrPosef EyeOffset(uint32_t eye) {
        return {{0.0f, 0.0f, 0.0f, 1.0f}, {eye == 0 ? -0.032f : 0.032f, 0.0f, 0.0f}};
    }
    static bool IsView(XrSpace space) {
        const auto found = spaces.find(space);
        return found != spaces.end() && found->second == XR_REFERENCE_SPACE_TYPE_VIEW;
    }
    static XrPosef Located(XrSpace space, XrSpace base, XrTime time) {
        const XrPosef identity{{0.0f, 0.0f, 0.0f, 1.0f}, {0.0f, 0.0f, 0.0f}};
        const XrPosef controller{{0.0f, 0.0f, 0.0f, 1.0f}, {0.1f, 0.9f, -0.3f}};
        const auto in_world = [&](XrSpace s) {
            return IsView(s) ? Head(time) : s == kControllerSpace ? controller : identity;
        };
        return Compose(Inverse(in_world(base)), in_world(space));
    }

    static XrResult XRAPI_CALL CreateReferenceSpace(XrSession, const XrReferenceSpaceCreateInfo* info, XrSpace* space) {
        *space = reinterpret_cast<XrSpace>(next_handle++);
        spaces[*space] = info->referenceSpaceType;
        return XR_SUCCESS;
    }
    static XrResult XRAPI_CALL DestroySpace(XrSpace space) {
        spaces.erase(space);
        return XR_SUCCESS;
    }
    static XrResult XRAPI_CALL LocateSpace(XrSpace space, XrSpace base, XrTime time, XrSpaceLocation* location) {
        location->locationFlags = kValidPose;
        location->pose = Located(space, base, time);
        return XR_SUCCESS;
    }
    static XrResult XRAPI_CALL LocateSpaces(XrSession, const XrSpacesLocateInfo* info, XrSpaceLocations* locations) {
        for (uint32_t i = 0; i < info->spaceCount; ++i) {
            locations->locations[i] = {kValidPose, Located(info->spaces[i], info->baseSpace, info->time)};
        }
        return XR_SUCCESS;
    }
    static XrResult XRAPI_CALL LocateViews(XrSession, const XrViewLocateInfo* info, XrViewState* state,
                                           uint32_t capacity, uint32_t* count, XrView* views) {
        *count = 2;
        state->viewStateFlags = XR_VIEW_STATE_ORIENTATION_VALID_BIT | XR_VIEW_STATE_POSITION_VALID_BIT;
        const XrPosef head = IsView(info->space) ? XrPosef{{0.0f, 0.0f, 0.0f, 1.0f}, {0.0f, 0.0f, 0.0f}}
                                                 : Head(info->displayTime);
        for (uint32_t eye = 0; views && eye < std::min(capacity, 2u); ++eye) {
            views[eye].pose = Compose(head, EyeOffset(eye));
            views[eye].fov = {-0.8f, 0.8f, 0.8f, -0.8f};
        }
        return XR_SUCCESS;
    }
};

} // namespace

namespace depthxr {

class HeadSmoothingTestPeer {
public:
    inline static XrSpace view_space = XR_NULL_HANDLE;
    inline static XrSpace local_space = XR_NULL_HANDLE;

    static OpenXrLayer& Layer() { return OpenXrLayer::Instance(); }

    static void Reset(bool smoothing) {
        auto& layer = Layer();
        layer.ResetInstanceState();
        layer.ResetSessionState();
        {
            std::scoped_lock lock(layer.mutex_);
            layer.ClearNextInstanceFunctionsLocked();
        }
        FakeRuntime::spaces.clear();
        layer.config_ = {};
        layer.has_loaded_config_ = true;
        layer.active_session_ = kSession;
        layer.resolved_settings_ = {};
        layer.resolved_settings_.core.enabled = true;
        layer.resolved_settings_generation_ = layer.config_generation_;
        layer.resolved_settings_session_ = layer.active_session_;
        layer.performance_crop_.applying = false;
        layer.next_create_reference_space_ = &FakeRuntime::CreateReferenceSpace;
        layer.next_destroy_space_ = &FakeRuntime::DestroySpace;
        layer.next_locate_space_ = &FakeRuntime::LocateSpace;
        layer.next_locate_spaces_ = &FakeRuntime::LocateSpaces;
        layer.next_locate_spaces_khr_ = &FakeRuntime::LocateSpaces;
        layer.next_locate_views_ = &FakeRuntime::LocateViews;
        layer.InstallHeadSmoothingRelay();
        layer.StartHeadSmoothing(kSession);
        XrReferenceSpaceCreateInfo info{XR_TYPE_REFERENCE_SPACE_CREATE_INFO};
        info.poseInReferenceSpace.orientation.w = 1.0f;
        info.referenceSpaceType = XR_REFERENCE_SPACE_TYPE_VIEW;
        Expect(layer.next_create_reference_space_(kSession, &info, &view_space) == XR_SUCCESS, "VIEW space");
        info.referenceSpaceType = XR_REFERENCE_SPACE_TYPE_LOCAL;
        Expect(layer.next_create_reference_space_(kSession, &info, &local_space) == XR_SUCCESS, "LOCAL space");
        layer.tracked_view_spaces_ = {view_space};
        layer.tracked_local_spaces_ = {local_space};
        layer.internal_view_space_ = view_space;
        const ResolvedRuntimeConfig previous = layer.resolved_settings_;
        layer.resolved_settings_.headsmoothing.enabled = smoothing;
        std::scoped_lock lock(layer.mutex_);
        layer.UpdateHeadSmoothingSettingsLocked(previous);
    }

    static std::vector<XrView> Views(XrTime time, XrSpace space, bool quad = false) {
        XrViewLocateInfo info{XR_TYPE_VIEW_LOCATE_INFO};
        info.viewConfigurationType = quad ? XR_VIEW_CONFIGURATION_TYPE_PRIMARY_STEREO_WITH_FOVEATED_INSET
                                          : XR_VIEW_CONFIGURATION_TYPE_PRIMARY_STEREO;
        info.displayTime = time;
        info.space = space;
        XrViewState state{XR_TYPE_VIEW_STATE};
        std::vector<XrView> views(quad ? 4 : 2, XrView{XR_TYPE_VIEW});
        uint32_t count = 0;
        Expect(Layer().LocateViews(kSession, &info, &state, static_cast<uint32_t>(views.size()), &count,
                                   views.data()) == XR_SUCCESS &&
                   count == views.size(),
               "xrLocateViews must succeed");
        return views;
    }
    static XrPosef Head(const std::vector<XrView>& views) {
        return Compose(views[0].pose, Inverse(FakeRuntime::EyeOffset(0)));
    }
    static XrPosef Space(XrSpace space, XrSpace base, XrTime time) {
        XrSpaceLocation location{XR_TYPE_SPACE_LOCATION};
        Expect(Layer().LocateSpace(space, base, time, &location) == XR_SUCCESS, "xrLocateSpace must succeed");
        return location.pose;
    }
    static std::vector<XrPosef> Batch(const std::vector<XrSpace>& spaces, XrSpace base, XrTime time, bool khr) {
        XrSpacesLocateInfo info{XR_TYPE_SPACES_LOCATE_INFO};
        info.baseSpace = base;
        info.time = time;
        info.spaceCount = static_cast<uint32_t>(spaces.size());
        info.spaces = spaces.data();
        std::vector<XrSpaceLocationData> data(spaces.size());
        XrSpaceLocations locations{XR_TYPE_SPACE_LOCATIONS};
        locations.locationCount = static_cast<uint32_t>(data.size());
        locations.locations = data.data();
        Expect(Layer().LocateSpaces(kSession, &info, &locations, khr) == XR_SUCCESS, "xrLocateSpaces must succeed");
        std::vector<XrPosef> poses;
        for (const XrSpaceLocationData& location : data) {
            poses.push_back(location.pose);
        }
        return poses;
    }
    // Pivot's own locate of its head: at a time held back (sequenced Turbo),
    // for the frame of another.
    static XrPosef PivotHead(XrTime time, XrTime frame_time) {
        XrSpaceLocation location{XR_TYPE_SPACE_LOCATION};
        Expect(Layer().LocateInternalViewSpace(view_space, local_space, time, frame_time, &location) == XR_SUCCESS,
               "Pivot's locate must succeed");
        return location.pose;
    }
    static XrPosef ProbedHead(XrTime time) {
        XrViewLocateInfo info{XR_TYPE_VIEW_LOCATE_INFO};
        info.viewConfigurationType = XR_VIEW_CONFIGURATION_TYPE_PRIMARY_STEREO;
        info.displayTime = time;
        info.space = local_space;
        XrViewState state{XR_TYPE_VIEW_STATE};
        std::vector<XrView> views(2, XrView{XR_TYPE_VIEW});
        uint32_t count = 0;
        Expect(Layer().RawLocateViews()(kSession, &info, &state, 2, &count, views.data()) == XR_SUCCESS, "probe");
        return Head(views);
    }
    static void Crop() {
        auto& crop = Layer().performance_crop_;
        crop.applying = true;
        crop.settings = {};
        crop.settings.top = 20.0;
        crop.settings.outer = 10.0;
    }
    static void EmulateQuadViews() {
        auto& layer = Layer();
        layer.resolved_settings_.quadviews.enabled = true;
        layer.resolved_settings_.quadviews.tracking_mode = QuadViewsTrackingMode::Head;
        layer.quadviews_session_active_ = true;
        layer.application_can_select_quad_views_ = true;
        layer.d3d11_graphics_extension_requested_ = true;
        layer.varjo_compatible_quadviews_active_ = false;
    }
    static void EndInstance() {
        std::scoped_lock lock(Layer().mutex_);
        Layer().ClearNextInstanceFunctionsLocked();
    }
    static bool RelayCleared() {
        const auto& relay = Layer().head_smoothing_;
        return !relay.create_reference_space && !relay.destroy_space && !relay.locate_space && !relay.locate_spaces &&
               !relay.locate_spaces_khr && !relay.locate_views && relay.session == XR_NULL_HANDLE &&
               relay.view_spaces.empty();
    }
};

} // namespace depthxr

namespace {

using Peer = depthxr::HeadSmoothingTestPeer;

// The game's frames up to `frames`, as it asks for them.
XrTime Play(int frames, bool quad = false) {
    XrTime time = kStart;
    for (int i = 0; i < frames; ++i) {
        time = kStart + i * kFrame;
        (void)Peer::Views(time, Peer::local_space, quad);
    }
    return time;
}

void OffAnswersTheRuntimes() {
    Peer::Reset(false);
    const XrTime time = Play(20);
    Expect(Same(Peer::Head(Peer::Views(time, Peer::local_space)), FakeRuntime::Head(time)) &&
               Same(Peer::Space(Peer::view_space, Peer::local_space, time), FakeRuntime::Head(time)) &&
               Same(Peer::Batch({Peer::view_space}, Peer::local_space, time, false)[0], FakeRuntime::Head(time)),
           "off, every locate must answer the runtime's head");
}

void EveryLocateAnswersOneSmoothedHead() {
    Peer::Reset(true);
    const XrTime time = Play(60);
    const XrPosef real = FakeRuntime::Head(time);
    const std::vector<XrView> views = Peer::Views(time, Peer::local_space);
    const XrPosef head = Peer::Head(views);
    Expect(Degrees(head, real) > 0.5 && Meters(head, real) > 0.001,
           "the tremor must be filtered out (" + std::to_string(Degrees(head, real)) + " deg and " + std::to_string(Meters(head, real)) +
               " m from the real head)");
    Expect(Same(Compose(head, FakeRuntime::EyeOffset(1)), views[1].pose), "both eyes must take one rigid correction");
    Expect(Same(Peer::Space(Peer::view_space, Peer::local_space, time), head), "xrLocateSpace must agree with the views");
    Expect(Same(Inverse(Peer::Space(Peer::local_space, Peer::view_space, time)), head),
           "xrLocateSpace the other way round must agree");
    for (const bool khr : {false, true}) {
        const std::string name = khr ? "xrLocateSpacesKHR" : "xrLocateSpaces";
        const auto in_world = Peer::Batch({kControllerSpace, Peer::view_space}, Peer::local_space, time, khr);
        Expect(Same(in_world[1], head), name + " must answer the views' head");
        Expect(Same(in_world[0], FakeRuntime::Located(kControllerSpace, Peer::local_space, time)),
               name + " must leave a controller in the world alone");
        const auto in_head = Peer::Batch({Peer::local_space, kControllerSpace, Peer::view_space}, Peer::view_space, time, khr);
        Expect(Same(Inverse(in_head[0]), head), name + " in VIEW must agree");
        Expect(Same(in_head[1], Peer::Space(kControllerSpace, Peer::view_space, time)),
               name + " and xrLocateSpace must put a controller at one place from the head");
        Expect(Same(in_head[2], {{0.0f, 0.0f, 0.0f, 1.0f}, {0.0f, 0.0f, 0.0f}}), name + ": VIEW in VIEW stays identity");
    }
    Expect(Same(Peer::Views(time, Peer::view_space)[0].pose, FakeRuntime::EyeOffset(0)),
           "views located in VIEW are the runtime's");
}

void PivotsHeadTakesItsFramesCorrection() {
    Peer::Reset(true);
    const XrTime time = Play(60);
    const XrPosef head = Peer::Head(Peer::Views(time, Peer::local_space));
    Expect(Same(Peer::PivotHead(time, time), head), "Pivot's head must be the views'");
    // Located a frame earlier (on the tremor's other side), corrected as its own frame's views.
    const XrPosef earlier = Peer::PivotHead(time - kFrame, time);
    const XrPosef local_correction = Compose(Inverse(FakeRuntime::Head(time - kFrame)), earlier);
    const XrPosef frame_correction = Compose(Inverse(FakeRuntime::Head(time)), head);
    const XrPosef other_frame = Peer::PivotHead(time - kFrame, time - kFrame);
    Expect(Degrees(local_correction, frame_correction) < 0.05 && Degrees(earlier, other_frame) > 0.5,
           "a held-back locate must take the correction of its frame, not of its own time");
}

void ProbesSeeTheRealHeadAndDoNotStepTheFilter() {
    Peer::Reset(true);
    const XrTime end = Play(40);
    const XrPosef expected = Peer::Head(Peer::Views(end + kFrame, Peer::local_space));
    Peer::Reset(true);
    for (int i = 0; i < 40; ++i) {
        const XrTime time = kStart + i * kFrame;
        (void)Peer::Views(time, Peer::local_space);
        // Frame Generation's probe: a refresh past the game's own frame.
        const XrTime refresh = time + kFrame / 2;
        Expect(Same(Peer::ProbedHead(refresh), FakeRuntime::Head(refresh)), "a probe must see the real head");
        Expect(Same(Peer::ProbedHead(time + 3 * kFrame), FakeRuntime::Head(time + 3 * kFrame)), "a later one too");
    }
    Expect(Same(Peer::Head(Peer::Views(end + kFrame, Peer::local_space)), expected),
           "the probes must not move the game's smoothed head");
}

void PerformanceCropKeepsTheSmoothedHead() {
    Peer::Reset(true);
    const XrTime time = Play(60);
    const XrPosef head = Peer::Head(Peer::Views(time, Peer::local_space));
    Peer::Reset(true);
    Peer::Crop();
    (void)Play(60);
    const std::vector<XrView> cropped = Peer::Views(time, Peer::local_space);
    Expect(cropped[0].fov.angleUp < 0.79f && cropped[0].fov.angleLeft > -0.79f, "the views must be cropped");
    Expect(Same(Peer::Head(cropped), head), "the crop must not change the smoothed head");
    Peer::Reset(true);
    Peer::Crop();
    Peer::EmulateQuadViews();
    (void)Play(60, true);
    const std::vector<XrView> quad = Peer::Views(time, Peer::local_space, true);
    Expect(quad[0].fov.angleUp < 0.79f, "the peripheral views must be cropped");
    for (uint32_t view = 0; view < 4; ++view) {
        Expect(Same(quad[view].pose, Compose(head, FakeRuntime::EyeOffset(view % 2))),
               "each quad view must sit on the smoothed head (view " + std::to_string(view) + ")");
    }
}

void TheInstancesEndClearsTheRelay() {
    Peer::Reset(true);
    (void)Play(5);
    Expect(!Peer::RelayCleared(), "the relay must be in place");
    Peer::EndInstance();
    Expect(Peer::RelayCleared(), "nothing of the instance may be left in the relay");
}

struct Scenario {
    const char* name;
    std::function<void()> run;
};

} // namespace

int main() {
    const std::vector<Scenario> scenarios = {
        {"off, the runtime's answers", OffAnswersTheRuntimes},
        {"every locate answers one smoothed head", EveryLocateAnswersOneSmoothedHead},
        {"Pivot's head takes its frame's correction", PivotsHeadTakesItsFramesCorrection},
        {"probes see the real head and do not step the filter", ProbesSeeTheRealHeadAndDoNotStepTheFilter},
        {"Performance Crop keeps the smoothed head", PerformanceCropKeepsTheSmoothedHead},
        {"the instance's end clears the relay", TheInstancesEndClearsTheRelay},
    };
    int failures = 0;
    for (const Scenario& scenario : scenarios) {
        try {
            scenario.run();
            std::cout << "PASS " << scenario.name << '\n';
        } catch (const std::exception& error) {
            ++failures;
            std::cout << "FAIL " << scenario.name << ": " << error.what() << '\n';
        }
    }
    std::cout << (scenarios.size() - failures) << "/" << scenarios.size() << " head smoothing layer scenarios passed\n";
    return failures == 0 ? 0 : 1;
}
