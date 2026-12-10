#include <algorithm>
#include <chrono>
#include <cmath>

#include "fovea/core/attitude.hpp"
#include "fovea/core/dead_reckoning.hpp"
#include "fovea/core/geodesy.hpp"
#include "fovea/core/projection.hpp"
#include "fovea/render/renderer.hpp"

namespace fovea {

namespace {

// The eye a view looks from: its position, and its axes (x forward, y right,
// z down) to ECEF.
struct Eye {
    DVec3 ecef{0.0};
    DQuat to_ecef{1.0, 0.0, 0.0, 0.0};
};

// The eye of a view riding a body (an entity) at this pose: the channel's
// offset and rotation are in the body's axes.
Eye eye_on(const ViewDesc& view, const DVec3& body_ecef, const DQuat& body_to_ecef) {
    return {body_ecef + body_to_ecef * view.pose.offset_m, body_to_ecef * eye_to_body(view.pose)};
}

// With no host: a body level and facing north, eye_height_m above the
// origin, as in milestone 1.
Eye default_eye(const ViewDesc& view, const ReferenceScene& scene, double geoid_height_m) {
    const Geodetic g{scene.origin.lat_deg, scene.origin.lon_deg,
                     scene.origin.alt_m + geoid_height_m + scene.eye_height_m};
    return eye_on(view, geodetic_to_ecef(g), body_to_ecef(g, Euler{}));
}

// The ground: the reference scene's grid follows the Earth's curve, at the
// origin's altitude, as real ground would. Its grid coordinates are
// distances north and east of the origin, from latitude and longitude
// (scaled by the curvature radii at the origin): lines run along parallels
// and meridians, exactly the grid spacing apart near the origin.
struct Ground {
    Geodetic origin;
    double north_m_per_rad = 0.0;  // meridian radius of curvature at the origin
    double east_m_per_rad = 0.0;   // prime vertical radius times cos(latitude)
};

Ground ground(const ReferenceScene& scene, double geoid_height_m) {
    Ground g;
    g.origin = {scene.origin.lat_deg, scene.origin.lon_deg, scene.origin.alt_m + geoid_height_m};
    const double lat = glm::radians(g.origin.lat_deg);
    const double w = 1.0 - wgs84::kE2 * std::sin(lat) * std::sin(lat);
    g.north_m_per_rad = wgs84::kA * (1.0 - wgs84::kE2) / (w * std::sqrt(w));
    g.east_m_per_rad = wgs84::kA / std::sqrt(w) * std::cos(lat);
    return g;
}

// Below this the eye counts as on the ground (the shader divides by the
// eye's height); such views are counted.
constexpr double kMinEyeHeightM = 1e-3;

// The difference of two longitudes, in (-180, 180].
double lon_difference(double a, double b) {
    double d = a - b;
    d -= 360.0 * std::round(d / 360.0);
    return d;
}

SceneView scene_view(const ViewDesc& view, const ReferenceScene& scene, const Ground& g,
                     const Eye& eye, bool* below_ground = nullptr) {
    // Double precision throughout; the GPU gets floats only of what stays
    // small: the eye's rotation against its own local level, its height, and
    // its offset from the nearest grid crossing (the grid repeats), so
    // precision holds any distance from the origin.
    const Geodetic at = ecef_to_geodetic(eye.ecef);
    const DMat3 ecef_to_level = glm::transpose(ned_to_ecef(at.lat_deg, at.lon_deg));
    const DMat3 eye_to_local = ecef_to_level * glm::mat3_cast(eye.to_ecef);
    const DMat4 inverse_projection =
        glm::inverse(off_axis_projection(view.projection.frustum, view.projection.near_m));
    const double height = at.alt_m - g.origin.alt_m;
    if (below_ground != nullptr) {
        *below_ground = height < kMinEyeHeightM;
    }
    const double north = glm::radians(at.lat_deg - g.origin.lat_deg) * g.north_m_per_rad;
    const double east =
        glm::radians(lon_difference(at.lon_deg, g.origin.lon_deg)) * g.east_m_per_rad;
    SceneView v;
    v.clip_to_local = Mat4(DMat4(eye_to_local) * inverse_projection);
    v.eye_height_m = static_cast<float>(std::max(height, kMinEyeHeightM));
    // To the nearest whole cell: within half a cell either way, and exactly
    // the eye's offset near the origin.
    const double cell = scene.grid_spacing_m;
    v.eye_offset_m = Vec3(static_cast<float>(north - std::round(north / cell) * cell),
                          static_cast<float>(east - std::round(east / cell) * cell), 0.0F);
    v.grid_spacing_m = static_cast<float>(cell);
    v.exposure = static_cast<float>(std::exp2(scene.exposure_ev));
    v.infrared = view.mode == RenderMode::infrared;
    v.sensor = view.post.sensor;
    v.eye_ecef = eye.ecef;
    const DMat4 ecef_to_eye(glm::transpose(glm::mat3_cast(eye.to_ecef)));
    v.ecef_to_clip =
        Mat4(off_axis_projection(view.projection.frustum, view.projection.near_m) * ecef_to_eye);
    const Frustum& f = view.projection.frustum;
    v.tan_height = static_cast<float>(std::tan(glm::radians(f.top_deg)) -
                                      std::tan(glm::radians(f.bottom_deg)));
    return v;
}

}  // namespace

SceneView reference_scene_view(const ViewDesc& view, const ReferenceScene& scene,
                               double geoid_height_m) {
    return scene_view(view, scene, ground(scene, geoid_height_m),
                      default_eye(view, scene, geoid_height_m));
}

std::vector<SceneView> reference_scene_views(const DisplayConfig& config) {
    const double geoid = config.host ? config.host->geoid_height_m : 0.0;
    std::vector<SceneView> views;
    for (const ViewDesc& view : views_from_config(config)) {
        views.push_back(reference_scene_view(view, config.reference_scene, geoid));
    }
    return views;
}

namespace {

// Samples further apart than this give no velocity (a host that paused).
constexpr double kMaxSampleGapS = 0.5;
// Faster than any vehicle: two samples this far apart in this little time
// are a reposition, not motion.
constexpr double kMaxSpeedMps = 1000.0;
constexpr double kMaxTurnDps = 720.0;

}  // namespace

double view_heading_deg(const SceneView& view) {
    const Vec4 ray = view.clip_to_local * Vec4(0.0F, 0.0F, 1.0F, 1.0F);
    return glm::degrees(std::atan2(static_cast<double>(ray.y), static_cast<double>(ray.x)));
}

Pose pose_at(const EntityState& e, LocalTime at, bool allowed) {
    const Pose& cur = e.cur;
    const Pose& prev = e.prev;
    const double span = std::chrono::duration<double>(cur.sample_t - prev.sample_t).count();
    if (!allowed || !e.smooth || span <= 1e-4 || span > kMaxSampleGapS ||
        cur.host_t.valid != prev.host_t.valid) {
        return cur;
    }
    // The rotation from the earlier sample to the newer (in ECEF axes,
    // applied after the earlier one).
    DQuat step = cur.orientation * glm::inverse(prev.orientation);
    if (step.w < 0.0) {
        step = -step;  // the short way round
    }
    // The angle from the axis part's length and w together (D-047): from w
    // alone, two equal samples (a frozen host's) whose product's w rounds
    // below 1 gave a small angle with an axis of exactly zero, and its
    // direction, NaN: the eye nowhere while frozen.
    const DVec3 axis_part(step.x, step.y, step.z);
    const double axis_length = glm::length(axis_part);
    const double angle = 2.0 * std::atan2(axis_length, step.w);
    if (glm::length(cur.ecef - prev.ecef) / span > kMaxSpeedMps ||
        glm::degrees(angle) / span > kMaxTurnDps) {
        return cur;  // a jump, not motion: the host moved it
    }
    const double lead = std::clamp(std::chrono::duration<double>(at - cur.sample_t).count(), -span,
                                   kMaxExtrapolationS);
    const double f = lead / span;  // negative: between the samples
    Pose p = cur;
    p.ecef = cur.ecef + (cur.ecef - prev.ecef) * f;
    if (axis_length > 0.0) {
        const DVec3 axis = axis_part / axis_length;
        p.orientation = glm::normalize(glm::angleAxis(angle * f, axis) * cur.orientation);
    }
    return p;
}

namespace {

// The remote entity keyed `key` in `frame`, or null.
const RemoteEntity* find_remote(const RemoteFrame* frame, std::uint64_t key) {
    if (frame == nullptr) {
        return nullptr;
    }
    const std::size_t n = std::min(frame->count, frame->entities.size());
    for (std::size_t i = 0; i < n; ++i) {
        if (frame->entities[i].key == key) {
            return &frame->entities[i];
        }
    }
    return nullptr;
}

}  // namespace

std::size_t ride_entities(const ViewRig& rig, const SceneSnapshot& snapshot,
                          std::span<SceneView> out, LocalTime at, double observer_dt_s,
                          const RemoteFrame* remote) {
    const Ground g = ground(rig.scene, rig.geoid_height_m);
    const std::size_t n = std::min(rig.views.size(), out.size());
    std::size_t below = 0;
    // The observer's camera, a frame on (D-057): once, for every observer view.
    const ObserverState* observer =
        rig.observer != nullptr ? &rig.observer->advance(observer_dt_s) : nullptr;
    // What it watches (D-071): its own entity, or a remote one the operator
    // stepped to, from where its own entity is; one gone from the network
    // gives way to its own.
    const RemoteEntity* target = nullptr;
    DeadReckoned target_now;
    if (rig.observer != nullptr) {
        ObserverControls& c = *rig.observer;
        const EntityState* own = nullptr;
        for (std::size_t i = 0; i < n && own == nullptr; ++i) {
            if (rig.views[i].pose.kind == PoseSource::Kind::observer) {
                own = find_entity(snapshot, rig.views[i].pose.entity);
            }
        }
        const DVec3 from = own != nullptr && own->active
                               ? pose_at(*own, at, snapshot.smoothing_allowed).ecef
                               : DVec3(0.0);
        // Steps are taken only when they can be: without its own entity
        // (none yet, or inactive) they wait for it.
        if (remote != nullptr && own != nullptr && own->active) {
            const int steps = c.take_target_steps();
            for (int s = 0; s < std::abs(steps); ++s) {
                c.target = observer_next_target(*remote, from, c.target, steps > 0 ? 1 : -1);
            }
        }
        if (c.target) {
            target = find_remote(remote, *c.target);
            if (target == nullptr) {
                c.target.reset();  // gone: back to its own
            }
        }
        c.watching = ObserverWatching{};
        if (target != nullptr) {
            // Where its dead reckoning has it when the frame is seen (D-067),
            // as it's drawn (D-068): the camera's and the label's.
            target_now =
                dead_reckon(*target, std::chrono::duration<double>(at - target->sample_t).count());
            const bool known = own != nullptr && own->active;
            c.watching = {true,
                          target->key,
                          target->type,
                          target->name,
                          known ? glm::length(target_now.ecef - from) : 0.0,
                          known};
        }
    }
    for (std::size_t i = 0; i < n; ++i) {
        const ViewDesc& view = rig.views[i];
        Eye eye;
        if (view.pose.kind == PoseSource::Kind::world) {
            eye = {view.pose.world_ecef, view.pose.world_orientation};
        } else if (view.pose.kind == PoseSource::Kind::observer) {
            if (observer == nullptr) {
                continue;  // keeps its last view
            }
            if (target != nullptr) {
                const ObserverEye cam =
                    observer_eye(*observer, target_now.ecef, target_now.to_ecef);
                eye = {cam.ecef, cam.to_ecef * eye_to_body(view.pose)};
            } else {
                const EntityState* e = find_entity(snapshot, view.pose.entity);
                if (e == nullptr || !e->active) {
                    continue;  // keeps its last view
                }
                const Pose p = pose_at(*e, at, snapshot.smoothing_allowed);
                const ObserverEye cam = observer_eye(*observer, p.ecef, p.orientation);
                eye = {cam.ecef, cam.to_ecef * eye_to_body(view.pose)};
            }
        } else if (const EntityState* e = find_entity(snapshot, view.pose.entity);
                   e != nullptr && e->active) {
            const Pose p = pose_at(*e, at, snapshot.smoothing_allowed);
            eye = eye_on(view, p.ecef, p.orientation);
        } else {
            continue;  // keeps its last view: a missing entity doesn't snap it away
        }
        bool under = false;
        out[i] = scene_view(view, rig.scene, g, eye, &under);
        out[i].shows_entity_models = view.pose.kind == PoseSource::Kind::observer;
        below += under ? 1 : 0;
    }
    return below;
}

PartMotion part_motion(const DMat3& axes, const Articulation& a) {
    // CIGI's submodel axes in the node's (glTF) frame, as columns.
    const DMat3 cigi_to_node(DVec3(0.0, 0.0, 1.0), DVec3(-1.0, 0.0, 0.0), DVec3(0.0, -1.0, 0.0));
    const DMat3 turn_cigi = glm::mat3_cast(body_to_ned(a.angles));  // yaw, pitch, roll
    const DMat3 to_model = axes * cigi_to_node;
    PartMotion m;
    m.turn = to_model * turn_cigi * glm::transpose(to_model);
    m.shift = to_model * a.offset_m;
    return m;
}

std::uint32_t blur_copies(const Articulation& a, double frame_period_s, double radius_m) {
    const double rate = std::max({std::abs(a.rate_dps.yaw_deg), std::abs(a.rate_dps.pitch_deg),
                                  std::abs(a.rate_dps.roll_deg)});
    const double arc = glm::radians(rate * std::max(frame_period_s, 0.0)) * std::max(radius_m, 0.0);
    if (!(arc > kBlurArcM)) {
        return 1;  // NaN too
    }
    return static_cast<std::uint32_t>(
        std::min(std::ceil(arc / kBlurArcM), static_cast<double>(kMaxBlurCopies)));
}

std::size_t entity_poses(const SceneSnapshot& snapshot, LocalTime at,
                         std::span<const EntityModelConfig> models, std::span<EntityPose> out) {
    std::size_t n = 0;
    for (const EntityModelConfig& m : models) {
        if (n == out.size()) {
            break;
        }
        const EntityState* e = find_entity(snapshot, m.entity);
        if (e == nullptr || !e->active) {
            continue;
        }
        const Pose p = pose_at(*e, at, snapshot.smoothing_allowed);
        out[n] = {m.entity, p.ecef, p.orientation, e->parts};
        for (Articulation& a : out[n].parts) {
            a = articulation_at(a, at);  // carried on by its rates (D-064)
        }
        ++n;
    }
    return n;
}

std::vector<ViewDesc> views_from_config(const DisplayConfig& config) {
    std::vector<ViewDesc> views;
    views.reserve(config.channels.size());
    for (std::size_t i = 0; i < config.channels.size(); ++i) {
        views.push_back(view_from_channel(config.channels[i], config, i));
    }
    return views;
}

}  // namespace fovea
