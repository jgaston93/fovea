#pragma once

// An observer's camera (D-057): watching an entity from outside rather than
// riding it, steered by an operator. The state is a bearing, an elevation and
// a distance from the entity in one of three modes (config.hpp's
// ObserverMode); the operator's input moves it at rates, clamped; the camera
// looks at the entity (straight down in top_down).
//
// ObserverControls carries the input across threads: the main thread (which
// reads the keyboard, the mouse and a 3D mouse) writes rates and one-off
// nudges, lock-free; the render thread advances the state once a frame. No
// allocation on either side.

#include <array>
#include <atomic>
#include <cstdint>
#include <optional>

#include "fovea/core/config.hpp"
#include "fovea/core/math.hpp"
#include "fovea/core/remote_entities.hpp"

namespace fovea {

struct ObserverState {
    ObserverMode mode = ObserverMode::orbit;
    double distance_m = 60.0;
    double azimuth_deg = 180.0;  // [0, 360)
    double elevation_deg = 20.0;
};

ObserverState observer_start(const ObserverConfig& config);

// How the operator is moving it: degrees a second round and up, and the
// distance's rate as a fraction a second (positive: away; the distance
// times e^(zoom dt), so a zoom is the same speed near and far).
struct ObserverRates {
    double azimuth_dps = 0.0;
    double elevation_dps = 0.0;
    double zoom_per_s = 0.0;
};

// The state after `dt_s` of these rates plus one-off nudges (degrees, and
// the distance's log): the azimuth wrapped to [0, 360), the elevation and
// distance clamped to config.hpp's limits.
ObserverState observer_step(ObserverState s, const ObserverRates& rates, double dt_s,
                            double nudge_azimuth_deg = 0.0, double nudge_elevation_deg = 0.0,
                            double nudge_log_distance = 0.0);

// The camera for this state watching an entity at `target_ecef` with body
// axes `target_to_ecef`: its position, and its frame (x forward, y right,
// z down) to ECEF. Orbit and tether look at the target, level (no roll);
// top_down looks straight down, north at the top of the view.
struct ObserverEye {
    DVec3 ecef{0.0};
    DQuat to_ecef{1.0, 0.0, 0.0, 0.0};
};
ObserverEye observer_eye(const ObserverState& s, const DVec3& target_ecef,
                         const DQuat& target_to_ecef);

// The remote entity the observer watches next (D-071), by its key, or none
// (its own entity, the ownship): stepping +1 from `current` (none: the
// ownship) gives the nearest entity to `from` farther than the current one
// (by distance, then key), and past the farthest, none again; -1 the other
// way. A `current` not in the frame counts as none. Linear in the frame's
// entities; no allocation.
std::optional<std::uint64_t> observer_next_target(const RemoteFrame& frame, const DVec3& from,
                                                  std::optional<std::uint64_t> current, int step);

// What the observer watches, for its label (D-071): set by the render
// thread each frame.
struct ObserverWatching {
    bool remote = false;  // a remote entity; else its own (the ownship)
    std::uint64_t key = 0;
    std::uint64_t type = 0;
    std::array<char, 12> name{};
    double distance_m = 0.0;      // from its own entity, where both are this frame
    bool distance_known = false;  // its own entity active
};

// The operator's input, across threads. Main thread: set_rates (held keys,
// a 3D mouse), nudge (a mouse drag or wheel), request_mode, request_reset.
// Render thread: advance, once a frame.
class ObserverControls {
public:
    explicit ObserverControls(const ObserverConfig& start);

    // Main thread.
    void set_rates(const ObserverRates& rates);
    void nudge(double azimuth_deg, double elevation_deg, double log_distance);
    void request_mode(ObserverMode mode);
    void request_reset();  // back to the config's start, and to its own entity
    // The next (+1) or previous (-1) remote entity to watch (D-071); steps
    // add up until the render thread takes them.
    void request_target(int step);

    // Render thread: the state after `dt_s` (clamped to 0.1 s, so a stall
    // doesn't fling the camera).
    const ObserverState& advance(double dt_s);
    const ObserverState& state() const { return state_; }
    // Render thread: the target steps asked for since the last call.
    int take_target_steps() { return target_steps_.exchange(0, std::memory_order_relaxed); }
    // Render thread: the remote entity watched (none: its own entity),
    // cleared by a reset in advance().
    std::optional<std::uint64_t> target;
    ObserverWatching watching;

private:
    ObserverConfig start_;
    ObserverState state_;
    std::atomic<double> azimuth_dps_{0.0};
    std::atomic<double> elevation_dps_{0.0};
    std::atomic<double> zoom_per_s_{0.0};
    std::atomic<double> nudge_azimuth_{0.0};
    std::atomic<double> nudge_elevation_{0.0};
    std::atomic<double> nudge_log_distance_{0.0};
    std::atomic<int> mode_request_{-1};
    std::atomic<bool> reset_request_{false};
    std::atomic<int> target_steps_{0};
};

}  // namespace fovea
