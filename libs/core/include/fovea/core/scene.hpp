#pragma once

// Protocol-neutral scene state (foundational decision 5): what the renderer
// draws, written by host adapters (CIGI now, others later) and handed to the
// render thread through a triple buffer. Nothing here knows about packets,
// or what the entities are (D-011): a vehicle, a person, a sensor mount.
// Views attach their viewpoint to an entity, or fix it in the world.

#include <array>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <optional>
#include <utility>

#include "fovea/core/attitude.hpp"
#include "fovea/core/celestial.hpp"
#include "fovea/core/containers.hpp"
#include "fovea/core/math.hpp"
#include "fovea/core/time.hpp"

namespace fovea {

// Time as the host states it, in seconds; its origin is the host's.
struct HostTime {
    double seconds = 0.0;
    bool valid = false;  // the host stamped this sample (CIGI: Timestamp Valid)
};

using EntityId = std::uint32_t;
using ModelId = std::uint32_t;

// One timestamped position and attitude.
struct Pose {
    DVec3 ecef{0.0};
    DQuat orientation{1.0, 0.0, 0.0, 0.0};  // body to ECEF
    HostTime host_t;
    LocalTime recv_t;
    // When the pose held, on this computer's clock: the host's timestamp
    // mapped across (or recv_t without one). Frames are timed on the same
    // clock, so a renderer can extrapolate samples to its frame time.
    LocalTime sample_t;
};

// An articulated part (a rotor, a gear leg), relative to its model's rest
// pose (D-063): shown or not, offset along and turned about the part's own
// axes (the submodel's, which its model defines: ICD 3.4.3, p. 28), yaw,
// then pitch, then roll. Kept until the host changes it or the entity goes.
struct Articulation {
    std::uint8_t part = 0;
    bool enabled = true;  // drawn (the IG's default until the host says)
    DVec3 offset_m{0.0};  // along x, y, z
    Euler angles;         // degrees: yaw about z, pitch about y, roll about x
    // Rate Control (D-064): carried on from offset_m and angles, as they
    // were at set_at, at these rates until the host changes them.
    DVec3 offset_rate_mps{0.0};
    Euler rate_dps;  // yaw, pitch and roll rates
    LocalTime set_at;
};

// A part where its rates have carried it by `at` (D-064): its offsets and
// angles advanced from set_at; yaw kept in [0, 360), pitch and roll in
// [-180, 180) (the same rotation). Set at `at` too.
inline Articulation articulation_at(const Articulation& a, LocalTime at) {
    Articulation out = a;
    out.set_at = at;
    const double dt = std::chrono::duration<double>(at - a.set_at).count();
    if (dt == 0.0 || (a.offset_rate_mps == DVec3(0.0) && a.rate_dps.yaw_deg == 0.0 &&
                      a.rate_dps.pitch_deg == 0.0 && a.rate_dps.roll_deg == 0.0)) {
        return out;
    }
    const auto wrap = [](double deg, double low) {
        double d = std::fmod(deg - low, 360.0);
        d += d < 0.0 ? 360.0 : 0.0;
        return (d >= 360.0 ? 0.0 : d) + low;  // a hair under 0 rounds to 360
    };
    out.offset_m += a.offset_rate_mps * dt;
    out.angles.yaw_deg = wrap(a.angles.yaw_deg + a.rate_dps.yaw_deg * dt, 0.0);
    out.angles.pitch_deg = wrap(a.angles.pitch_deg + a.rate_dps.pitch_deg * dt, -180.0);
    out.angles.roll_deg = wrap(a.angles.roll_deg + a.rate_dps.roll_deg * dt, -180.0);
    return out;
}

inline constexpr std::size_t kMaxArticulations = 8;
inline constexpr std::size_t kMaxEntities = 1024;

struct EntityState {
    EntityId id = 0;
    ModelId model = 0;
    // An inactive entity is kept (its model stays loaded) but not drawn, and
    // views can't ride it until it is active again.
    bool active = true;
    // The host allows the renderer to extrapolate or interpolate this
    // entity's samples (CIGI: the entity's Extrapolation/Interpolation
    // Enable); SceneSnapshot::smoothing_allowed must allow it too.
    bool smooth = false;
    // The last two samples, so the renderer can interpolate or extrapolate
    // to its own frame time without the writer knowing about frames.
    Pose cur;
    Pose prev;
    FixedArray<Articulation, kMaxArticulations> parts;
};

// A global weather layer (milestone 6 step 6, D-034): a band of fog, rain
// or snow, its visibility the air's within it; or a cloud layer, its base,
// thickness and coverage kept for when clouds are drawn (#73: not yet).
// Heights are above the WGS-84 ellipsoid: writers convert sea-level heights
// with the geoid's (D-020).
enum class WeatherKind : std::uint8_t { cloud, fog, rain, snow };

struct WeatherLayer {
    WeatherKind kind = WeatherKind::cloud;
    double base_m = 0.0;
    double thickness_m = 0.0;
    double coverage = 1.0;         // clouds: the fraction of the sky they cover, 0 to 1
    double visibility_m = 1000.0;  // fog, rain and snow: within the band
    // Which layer it is, so a writer can replace or remove it alone: fog 0,
    // clouds 1 to 3, rain 4, snow 5 (as hosts number them, CIGI's Layer
    // IDs among them). One layer each.
    std::uint8_t id = 0;
};

// Fog, three cloud layers, rain and snow at once: CIGI's global layers less
// its rarer ones (sleet, hail, sand, dust).
inline constexpr std::size_t kMaxWeatherLayers = 6;

// The kind of layer each WeatherLayer::id is, or nothing beyond them.
inline std::optional<WeatherKind> weather_kind_of(std::uint8_t id) noexcept {
    constexpr std::array<WeatherKind, kMaxWeatherLayers> kKinds = {
        WeatherKind::fog,   WeatherKind::cloud, WeatherKind::cloud,
        WeatherKind::cloud, WeatherKind::rain,  WeatherKind::snow};
    return id < kKinds.size() ? std::optional(kKinds.at(id)) : std::nullopt;
}

// The date and time, and the weather (milestone 6, D-029). The time is
// the UTC Julian date it was at set_at, on this computer's clock: while time
// runs, every frame (and every channel) takes it plus the time since, so a
// writer that doesn't change the time leaves a running clock running.
struct EnvironmentState {
    double julian_date = fovea::julian_date(2026, 3, 20, 15.5 * 3600.0);
    LocalTime set_at;
    // Frozen unless a writer starts it (config's default does), so state
    // made in code, tests' included, draws the same every time.
    bool time_runs = false;
    double visibility_m = 50000.0;  // drawn from step 3
    // The air at the ground (D-061, D-062: infrared views): the day's mean
    // and range at 2 m, its mean relative humidity, and the wind at 2 m.
    double air_temperature_c = 15.0;
    double air_temperature_range_k = 12.0;
    double relative_humidity_pct = 60.0;
    double surface_wind_mps = 2.0;
    FixedArray<WeatherLayer, kMaxWeatherLayers> layers;  // step 6
};

// The UTC Julian date at t.
inline double julian_date_at(const EnvironmentState& e, LocalTime t) noexcept {
    return e.time_runs
               ? e.julian_date + std::chrono::duration<double>(t - e.set_at).count() / 86400.0
               : e.julian_date;
}

struct SceneSnapshot {
    FixedArray<EntityState, kMaxEntities> entities;
    EnvironmentState environment;
    // The host allows smoothing at all (CIGI: IG Control's Extrapolation/
    // Interpolation Enable); off turns it off for every entity.
    bool smoothing_allowed = false;
    std::uint64_t sequence = 0;  // incremented by every publish
};

// The entity with this id, or nullptr. A linear search: fine for the
// tens of entities views attach to, once per view per frame.
inline const EntityState* find_entity(const SceneSnapshot& scene, EntityId id) {
    for (const EntityState& e : scene.entities) {
        if (e.id == id) {
            return &e;
        }
    }
    return nullptr;
}

// The writer's (adapter's) version, on the working snapshot.
inline EntityState* find_entity(SceneSnapshot& scene, EntityId id) {
    return const_cast<EntityState*>(find_entity(std::as_const(scene), id));
}

// One writer thread, one reader thread. Fixed size: publishing and reading
// never allocate. About 1.5 MB, so create it on the heap, once.
class SceneState {
public:
    // Writer side. The working copy keeps its contents between publishes, so
    // an adapter only changes what a packet changed.
    SceneSnapshot& edit() noexcept { return working_; }

    // Hands a copy of the working state to the reader.
    void publish() noexcept {
        ++working_.sequence;
        buffer_.write_slot() = working_;
        buffer_.publish();
    }

    // Reader side: the latest published snapshot. Sequence 0 means nothing
    // has been published yet. The reference is valid only until the next
    // latest() call, which hands the slot back to the writer: call it once
    // per frame and pass the result on (FrameContext::scene).
    const SceneSnapshot& latest() noexcept { return buffer_.read(); }

private:
    SceneSnapshot working_;
    TripleBuffer<SceneSnapshot> buffer_;
};

}  // namespace fovea
