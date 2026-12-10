#include <chrono>
#include <cmath>
#include <limits>
#include <memory>
#include <utility>
#include <vector>

#include <gtest/gtest.h>

#include "fovea/core/attitude.hpp"
#include "fovea/core/geodesy.hpp"
#include "fovea/render/renderer.hpp"
#include "fovea/render/view.hpp"
#include "support/alloc_counter.hpp"

namespace fovea {
namespace {

// Near Huntsville; any point would do.
ReferenceScene test_scene() {
    ReferenceScene s;
    s.origin = {34.6, -86.8, 190.0};
    s.eye_height_m = 2.0;
    s.grid_spacing_m = 100.0;
    return s;
}

ViewDesc test_view(Euler rotation = {}, DVec3 offset = DVec3(0.0)) {
    ViewDesc v;
    v.pose.kind = PoseSource::Kind::entity;
    v.pose.entity = 0;
    v.pose.rotation = rotation;
    v.pose.offset_m = offset;
    v.projection.frustum = {-30.0, 30.0, 20.0, -20.0};
    return v;
}

// Grid coordinates (the grid follows the Earth): metres north and east of
// the origin, from latitude and longitude scaled by the curvature radii at
// the origin; height above the origin's altitude.
Geodetic grid_point(const ReferenceScene& s, double north, double east, double height) {
    const double lat = glm::radians(s.origin.lat_deg);
    const double w = 1.0 - wgs84::kE2 * std::sin(lat) * std::sin(lat);
    const double m = wgs84::kA * (1.0 - wgs84::kE2) / (w * std::sqrt(w));
    const double n = wgs84::kA / std::sqrt(w) * std::cos(lat);
    return {s.origin.lat_deg + glm::degrees(north / m), s.origin.lon_deg + glm::degrees(east / n),
            s.origin.alt_m + height};
}

// An entity at a grid point, with an attitude relative to its own local
// level.
EntityState entity_at(const ReferenceScene& s, double north, double east, double height,
                      const Euler& attitude) {
    const Geodetic g = grid_point(s, north, east, height);
    EntityState e;
    e.id = 0;
    e.cur.ecef = geodetic_to_ecef(g);
    e.cur.orientation = body_to_ecef(g, attitude);
    return e;
}

// One view through the rig, starting from the no-host view (as FrameLoop
// starts).
SceneView ride(const ReferenceScene& s, const ViewDesc& view, const SceneSnapshot& snapshot,
               std::size_t* below = nullptr) {
    const ViewRig rig{std::span<const ViewDesc>(&view, 1), s, 0.0};
    SceneView out = reference_scene_view(view, s);
    const std::size_t n = ride_entities(rig, snapshot, std::span<SceneView>(&out, 1), LocalTime{});
    if (below != nullptr) {
        *below = n;
    }
    return out;
}

void expect_same(const SceneView& a, const SceneView& b, float tol) {
    for (int c = 0; c < 4; ++c) {
        for (int r = 0; r < 4; ++r) {
            EXPECT_NEAR(a.clip_to_local[c][r], b.clip_to_local[c][r], tol) << c << "," << r;
        }
    }
    EXPECT_NEAR(a.eye_height_m, b.eye_height_m, tol);
    EXPECT_NEAR(a.eye_offset_m.x, b.eye_offset_m.x, tol);
    EXPECT_NEAR(a.eye_offset_m.y, b.eye_offset_m.y, tol);
}

TEST(RideEntities, AViewWithoutItsEntityKeepsItsLastView) {
    const auto s = test_scene();
    const ViewDesc v = test_view({20.0, 5.0, 0.0}, {1.0, 2.0, -0.5});
    auto snapshot = std::make_unique<SceneSnapshot>();
    // Before the host's entity appears: the no-host view.
    expect_same(ride(s, v, *snapshot), reference_scene_view(v, s), 0.0F);
    // Once it was seen, a frame without it (or with it inactive) keeps the
    // last view rather than snapping back to the origin.
    const ViewRig rig{std::span<const ViewDesc>(&v, 1), s, 0.0};
    SceneView out = reference_scene_view(v, s);
    ASSERT_TRUE(snapshot->entities.push_back(entity_at(s, 500.0, 0.0, 50.0, {})));
    (void)ride_entities(rig, *snapshot, std::span<SceneView>(&out, 1), LocalTime{});
    const SceneView seen = out;
    EXPECT_NEAR(seen.eye_height_m, 50.0F - 0.5F * -1.0F, 1e-3F);
    snapshot->entities[0].active = false;
    (void)ride_entities(rig, *snapshot, std::span<SceneView>(&out, 1), LocalTime{});
    expect_same(out, seen, 0.0F);
    snapshot->entities.clear();
    (void)ride_entities(rig, *snapshot, std::span<SceneView>(&out, 1), LocalTime{});
    expect_same(out, seen, 0.0F);
}

TEST(RideEntities, AnEntityAtTheNoHostPoseGivesTheSameView) {
    const auto s = test_scene();
    const ViewDesc v = test_view({20.0, 5.0, 3.0}, {1.0, 2.0, -0.5});
    auto snapshot = std::make_unique<SceneSnapshot>();
    ASSERT_TRUE(snapshot->entities.push_back(entity_at(s, 0.0, 0.0, s.eye_height_m, {})));
    expect_same(ride(s, v, *snapshot), reference_scene_view(v, s), 1e-5F);
}

TEST(RideEntities, MovingTheEntityMovesTheEye) {
    const auto s = test_scene();
    auto snapshot = std::make_unique<SceneSnapshot>();
    // 230 m north, 70 m east, 120 m up: the eye is 120 m above the ground,
    // and from the nearest grid crossing (every 100 m) 30 m north and 30 m
    // west.
    ASSERT_TRUE(snapshot->entities.push_back(entity_at(s, 230.0, 70.0, 120.0, {})));
    const SceneView view = ride(s, test_view(), *snapshot);
    EXPECT_NEAR(view.eye_height_m, 120.0F, 1e-5F);
    EXPECT_NEAR(view.eye_offset_m.x, 30.0F, 1e-5F);
    EXPECT_NEAR(view.eye_offset_m.y, -30.0F, 1e-5F);
}

TEST(RideEntities, EachRotationAxisTurnsTheViewLikeTheChannelRotation) {
    // Turning the entity turns the eye as a channel rotation of the same
    // angles does (the channel rotation's rendering is checked on the GPU).
    const auto s = test_scene();
    for (const Euler a : {Euler{90.0, 0.0, 0.0}, Euler{0.0, 30.0, 0.0}, Euler{0.0, 0.0, -40.0},
                          Euler{215.0, -12.0, 70.0}}) {
        auto snapshot = std::make_unique<SceneSnapshot>();
        ASSERT_TRUE(snapshot->entities.push_back(entity_at(s, 0.0, 0.0, s.eye_height_m, a)));
        SCOPED_TRACE(testing::Message() << a.yaw_deg << " " << a.pitch_deg << " " << a.roll_deg);
        expect_same(ride(s, test_view(), *snapshot), reference_scene_view(test_view(a), s), 1e-5F);
    }
}

TEST(RideEntities, TheChannelOffsetRidesTheBodyAxes) {
    // Facing east (yaw 90), an eye 10 m forward and 3 m up is 10 m east of
    // the entity and 3 m higher.
    const auto s = test_scene();
    auto snapshot = std::make_unique<SceneSnapshot>();
    ASSERT_TRUE(snapshot->entities.push_back(entity_at(s, 0.0, 0.0, 50.0, {90.0, 0.0, 0.0})));
    const SceneView view = ride(s, test_view({}, {10.0, 0.0, -3.0}), *snapshot);
    // To a millimetre: 10 m out along the level at 243 m above the
    // ellipsoid is 10 * R / (R + 243 m) = 9.9996 m along the ground below.
    EXPECT_NEAR(view.eye_height_m, 53.0F, 1e-3F);
    EXPECT_NEAR(view.eye_offset_m.x, 0.0F, 1e-3F);
    EXPECT_NEAR(view.eye_offset_m.y, 10.0F, 1e-3F);
}

TEST(RideEntities, PrecisionHolds100KilometresOut) {
    // An eye 100 km north and 100 km east, a whole number of grid cells out
    // and at the same height and local attitude, sees what an eye at the
    // origin sees: what the GPU gets stays small and exact.
    const auto s = test_scene();
    const Euler a{33.0, 4.0, -2.0};
    auto here = std::make_unique<SceneSnapshot>();
    auto far = std::make_unique<SceneSnapshot>();
    ASSERT_TRUE(here->entities.push_back(entity_at(s, 0.0, 0.0, 300.0, a)));
    ASSERT_TRUE(far->entities.push_back(entity_at(s, 100000.0, 100000.0, 300.0, a)));
    const SceneView near_view = ride(s, test_view(), *here);
    const SceneView far_view = ride(s, test_view(), *far);
    expect_same(near_view, far_view, 2e-5F);
    // The offset from the nearest grid crossing: under a millimetre.
    EXPECT_LT(std::abs(far_view.eye_offset_m.x), 1e-3F);
    EXPECT_LT(std::abs(far_view.eye_offset_m.y), 1e-3F);
}

TEST(RideEntities, EyesBelowTheGridAreCounted) {
    // A host 20 m below the origin's altitude: drawn from just above the
    // grid, and counted (FrameLoop's summary reports it).
    const auto s = test_scene();
    auto snapshot = std::make_unique<SceneSnapshot>();
    ASSERT_TRUE(snapshot->entities.push_back(entity_at(s, 0.0, 0.0, -20.0, {})));
    std::size_t below = 0;
    const SceneView view = ride(s, test_view(), *snapshot, &below);
    EXPECT_EQ(below, 1U);
    EXPECT_LT(view.eye_height_m, 0.01F);
    ASSERT_TRUE(snapshot->entities.push_back(entity_at(s, 0.0, 0.0, 20.0, {})));
    snapshot->entities[0] = snapshot->entities[1];
    (void)ride(s, test_view(), *snapshot, &below);
    EXPECT_EQ(below, 0U);
}

TEST(RideEntities, LevelFlightFarAwayStaysLevelAndAtItsHeight) {
    // A host flying wings level at a constant 300 m above sea level, at
    // increasing distances north of the origin (at 190 m): the eye stays
    // 110 m above the grid, and its horizon level, everywhere (the grid
    // follows the Earth's curve, as the ground does).
    const auto s = test_scene();
    auto here = std::make_unique<SceneSnapshot>();
    {
        EntityState e;
        const Geodetic g{s.origin.lat_deg, s.origin.lon_deg, 300.0};
        e.cur.ecef = geodetic_to_ecef(g);
        e.cur.orientation = body_to_ecef(g, Euler{});
        ASSERT_TRUE(here->entities.push_back(e));
    }
    const SceneView at_origin = ride(s, test_view(), *here);
    for (const double km : {20.0, 62.0, 100.0, 300.0}) {
        auto snapshot = std::make_unique<SceneSnapshot>();
        EntityState e;
        const Geodetic g{s.origin.lat_deg + km / 111.0, s.origin.lon_deg, 300.0};
        e.cur.ecef = geodetic_to_ecef(g);
        e.cur.orientation = body_to_ecef(g, Euler{});
        ASSERT_TRUE(snapshot->entities.push_back(e));
        const SceneView far_view = ride(s, test_view(), *snapshot);
        SCOPED_TRACE(testing::Message() << km << " km north");
        EXPECT_NEAR(far_view.eye_height_m, 110.0F, 1e-3F);
        // Level: the eye's rotation into the grid's frame is the same as at
        // the origin (to about 0.001 degrees).
        for (int c = 0; c < 4; ++c) {
            for (int r = 0; r < 4; ++r) {
                EXPECT_NEAR(far_view.clip_to_local[c][r], at_origin.clip_to_local[c][r], 2e-5F);
            }
        }
    }
}

TEST(RideEntities, WorldFixedViewsStayPut) {
    const auto s = test_scene();
    ViewDesc v = test_view();
    v.pose.kind = PoseSource::Kind::world;
    const Geodetic tower{s.origin.lat_deg, s.origin.lon_deg, s.origin.alt_m + 40.0};
    v.pose.world_ecef = geodetic_to_ecef(tower);
    v.pose.world_orientation = body_to_ecef(tower, Euler{180.0, -10.0, 0.0});
    auto snapshot = std::make_unique<SceneSnapshot>();
    ASSERT_TRUE(snapshot->entities.push_back(entity_at(s, 500.0, 0.0, 50.0, {})));
    const SceneView view = ride(s, v, *snapshot);
    EXPECT_NEAR(view.eye_height_m, 40.0F, 1e-6F);
    expect_same(view, reference_scene_view(test_view({180.0, -10.0, 0.0}, {0.0, 0.0, -38.0}), s),
                1e-5F);
}

// An entity whose last two samples are 1/60 s apart, `move` metres north
// and `turn` degrees of yaw from the first to the second.
EntityState moving(const ReferenceScene& s, double move, double turn, LocalTime t1,
                   bool smooth = true) {
    const auto dt =
        std::chrono::duration_cast<LocalTime::duration>(std::chrono::duration<double>(1.0 / 60.0));
    EntityState prev = entity_at(s, 0.0, 0.0, 100.0, {10.0, 0.0, 0.0});
    EntityState cur = entity_at(s, move, 0.0, 100.0, {10.0 + turn, 0.0, 0.0});
    EntityState e = cur;
    e.prev = prev.cur;
    e.prev.sample_t = t1 - dt;
    e.cur.sample_t = t1;
    e.smooth = smooth;
    return e;
}

TEST(PoseAt, ExtrapolatesAtTheSamplesVelocity) {
    const auto s = test_scene();
    const LocalTime t1 = LocalTime{} + std::chrono::seconds(100);
    const EntityState e = moving(s, 1.0, 0.5, t1);  // 60 m/s north, 30 deg/s right
    // Two sample intervals past the newest: 2 m further, 1 degree more.
    const auto ahead =
        std::chrono::duration_cast<LocalTime::duration>(std::chrono::duration<double>(2.0 / 60.0));
    const Pose p = pose_at(e, t1 + ahead);
    const Geodetic g = ecef_to_geodetic(p.ecef);
    const Geodetic expected = grid_point(s, 3.0, 0.0, 100.0);
    EXPECT_NEAR(glm::length(p.ecef - geodetic_to_ecef(expected)), 0.0, 1e-3);
    const Euler a =
        to_euler(glm::inverse(glm::quat_cast(ned_to_ecef(g.lat_deg, g.lon_deg))) * p.orientation);
    EXPECT_NEAR(a.yaw_deg, 11.5, 1e-3);
    // Between the samples it interpolates.
    const Pose mid = pose_at(e, t1 - ahead / 4);
    EXPECT_NEAR(glm::length(mid.ecef - geodetic_to_ecef(grid_point(s, 0.5, 0.0, 100.0))), 0.0,
                1e-3);
}

// A host that freezes sends the same pose again and again (D-047): the
// rotation between two equal samples, cur x inverse(prev), has its axis
// exactly zero but its w can round below 1, and an angle taken from w alone
// asked for a zero axis's direction: NaN, the eye nowhere for as long as
// the freeze, and the exposure (D-031) driven white by it. At every
// attitude, the pose stays finite and where the samples are.
TEST(PoseAt, AFrozenEntityStaysFiniteAtEveryAttitude) {
    const auto s = test_scene();
    const LocalTime t1 = LocalTime{} + std::chrono::seconds(100);
    const auto dt =
        std::chrono::duration_cast<LocalTime::duration>(std::chrono::duration<double>(1.0 / 60.0));
    int checked = 0;
    for (double yaw = 0.0; yaw < 360.0; yaw += 7.3) {
        for (double pitch = -20.0; pitch <= 20.0; pitch += 4.1) {
            for (double roll = -30.0; roll <= 30.0; roll += 6.7) {
                EntityState e = entity_at(s, 100.0, 50.0, 300.0, {yaw, pitch, roll});
                e.prev = e.cur;
                e.prev.sample_t = t1 - dt;
                e.cur.sample_t = t1;
                e.smooth = true;
                const Pose p = pose_at(e, t1 + dt / 2);
                const bool finite =
                    std::isfinite(p.ecef.x) && std::isfinite(p.ecef.y) && std::isfinite(p.ecef.z) &&
                    std::isfinite(p.orientation.w) && std::isfinite(p.orientation.x) &&
                    std::isfinite(p.orientation.y) && std::isfinite(p.orientation.z);
                ASSERT_TRUE(finite) << "yaw " << yaw << ", pitch " << pitch << ", roll " << roll;
                EXPECT_NEAR(glm::length(p.ecef - e.cur.ecef), 0.0, 1e-9);
                EXPECT_NEAR(std::abs(glm::dot(p.orientation, e.cur.orientation)), 1.0, 1e-12);
                ++checked;
            }
        }
    }
    EXPECT_EQ(checked, 50 * 10 * 9);  // 4500 attitudes
}

TEST(PoseAt, HoldsWhenNotAllowedOrTooFarAhead) {
    const auto s = test_scene();
    const LocalTime t1 = LocalTime{} + std::chrono::seconds(100);
    const EntityState plain = moving(s, 1.0, 0.5, t1, false);
    EXPECT_EQ(pose_at(plain, t1 + std::chrono::milliseconds(30)).ecef, plain.cur.ecef);
    // A host gone quiet: extrapolation stops kMaxExtrapolationS past the
    // newest sample (6 m at 60 m/s), not at the frame's time.
    const EntityState e = moving(s, 1.0, 0.0, t1);
    const Pose far = pose_at(e, t1 + std::chrono::seconds(5));
    EXPECT_NEAR(glm::length(far.ecef - e.cur.ecef), 60.0 * kMaxExtrapolationS, 1e-3);
}

TEST(PoseAt, ARepositionIsNotExtrapolated) {
    // The host moves the entity 10 km between two samples 1/60 s apart: a
    // jump, not 600 km/s of motion. Drawn where it was put.
    const auto s = test_scene();
    const LocalTime t1 = LocalTime{} + std::chrono::seconds(100);
    const EntityState jump = moving(s, 10000.0, 0.0, t1);
    EXPECT_EQ(pose_at(jump, t1 + std::chrono::milliseconds(10)).ecef, jump.cur.ecef);
    const EntityState spin = moving(s, 1.0, 90.0, t1);  // 5400 deg/s
    EXPECT_EQ(pose_at(spin, t1 + std::chrono::milliseconds(10)).orientation, spin.cur.orientation);
}

TEST(PoseAt, NeverFurtherBackThanTheEarlierSample) {
    // A frame time long before the samples (a stale clock, a caller's
    // mistake): the earlier sample, not an extrapolation back in time.
    const auto s = test_scene();
    const LocalTime t1 = LocalTime{} + std::chrono::seconds(100);
    const EntityState e = moving(s, 1.0, 0.5, t1);
    EXPECT_LT(glm::length(pose_at(e, LocalTime{}).ecef - e.prev.ecef), 1e-6);
}

TEST(PoseAt, NeedsSamplesOnOneClockAndTheScenesLeave) {
    const auto s = test_scene();
    const LocalTime t1 = LocalTime{} + std::chrono::seconds(100);
    EntityState e = moving(s, 1.0, 0.5, t1);
    const LocalTime later = t1 + std::chrono::milliseconds(10);
    EXPECT_NE(pose_at(e, later).ecef, e.cur.ecef);         // smoothed
    EXPECT_EQ(pose_at(e, later, false).ecef, e.cur.ecef);  // the host's global flag off
    e.cur.host_t.valid = true;                             // stamped; the earlier wasn't
    EXPECT_EQ(pose_at(e, later).ecef, e.cur.ecef);
}

TEST(RideEntities, SmoothingRemovesTheJudderOfDriftingClocks) {
    // What the owner saw: a host turning steadily, sending at exactly 60 Hz,
    // drawn by frames at 59.95 Hz; samples land 0 or 2 to a frame. Without
    // smoothing the view's heading steps unevenly; with it, evenly.
    const auto s = test_scene();
    const ViewDesc v = test_view();
    const ViewRig rig{std::span<const ViewDesc>(&v, 1), s, 0.0};
    const double turn_dps = 12.0;
    auto spread = [&](bool smooth) {
        auto snapshot = std::make_unique<SceneSnapshot>();
        const LocalTime origin = LocalTime{} + std::chrono::seconds(100);
        auto at = [&](double seconds) {
            return origin + std::chrono::duration_cast<LocalTime::duration>(
                                std::chrono::duration<double>(seconds));
        };
        auto sample = [&](int k) {
            EntityState e = entity_at(s, 0.0, 0.0, 100.0, {turn_dps * k / 60.0, 0.0, 0.0});
            e.cur.sample_t = at(k / 60.0);
            return e.cur;
        };
        snapshot->entities.push_back(entity_at(s, 0.0, 0.0, 100.0, {}));
        snapshot->smoothing_allowed = true;
        EntityState& e = snapshot->entities[0];
        e.smooth = smooth;
        e.prev = sample(-1);
        e.cur = sample(0);
        int next = 1;
        double last_heading = 0.0;
        double min_step = 1e9;
        double max_step = -1e9;
        for (int f = 0; f < 600; ++f) {
            const double t = 0.002 + f / 59.95;  // frame starts
            while (next / 60.0 + 0.003 <= t) {   // samples that arrived (3 ms on the way)
                e.prev = e.cur;
                e.cur = sample(next++);
            }
            SceneView out = reference_scene_view(v, s);
            (void)ride_entities(rig, *snapshot, std::span<SceneView>(&out, 1), at(t));
            const double heading = view_heading_deg(out);
            if (f > 0) {
                min_step = std::min(min_step, heading - last_heading);
                max_step = std::max(max_step, heading - last_heading);
            }
            last_heading = heading;
        }
        return std::pair{min_step, max_step};
    };
    const double per_frame = turn_dps / 59.95;
    const auto [raw_min, raw_max] = spread(false);
    EXPECT_NEAR(raw_min, 0.0, 1e-6);                    // a repeated sample
    EXPECT_NEAR(raw_max, 2.0 * turn_dps / 60.0, 1e-4);  // two at once
    const auto [smooth_min, smooth_max] = spread(true);
    EXPECT_NEAR(smooth_min, per_frame, 1e-3);
    EXPECT_NEAR(smooth_max, per_frame, 1e-3);
}

// D-057: an observer view is the world-fixed view at the observer's eye,
// turned by its view_rotation; with its entity gone it keeps its last view;
// the controls step once a frame by the time given, however many views.
TEST(RideEntities, AnObserverViewLooksFromTheObserversEye) {
    const auto s = test_scene();
    auto snapshot = std::make_unique<SceneSnapshot>();
    const EntityState e = entity_at(s, 100.0, -50.0, 40.0, {70.0, 5.0, -10.0});
    ASSERT_TRUE(snapshot->entities.push_back(e));
    ObserverConfig oc;
    oc.mode = ObserverMode::tether;
    oc.distance_m = 120.0;
    oc.azimuth_deg = 150.0;
    oc.elevation_deg = 15.0;
    ObserverControls controls(oc);
    ViewDesc observer = test_view({20.0, -5.0, 0.0});
    observer.pose.kind = PoseSource::Kind::observer;
    const std::vector<ViewDesc> views{observer, observer};
    const ViewRig rig{views, s, 0.0, &controls};
    std::vector<SceneView> out{reference_scene_view(observer, s),
                               reference_scene_view(observer, s)};
    controls.set_rates({30.0, 0.0, 0.0});
    (void)ride_entities(rig, *snapshot, out, LocalTime{}, 0.05);
    EXPECT_NEAR(controls.state().azimuth_deg, 151.5, 1e-9);  // stepped once (two views), by 0.05 s

    const ObserverEye cam = observer_eye(controls.state(), e.cur.ecef, e.cur.orientation);
    ViewDesc fixed = test_view();
    fixed.pose.kind = PoseSource::Kind::world;
    fixed.pose.world_ecef = cam.ecef;
    fixed.pose.world_orientation = cam.to_ecef * body_to_ned(observer.pose.rotation);
    expect_same(out[0], ride(s, fixed, *snapshot), 1e-4F);
    expect_same(out[1], out[0], 0.0F);
    EXPECT_TRUE(out[0].shows_entity_models);  // D-059
    EXPECT_FALSE(ride(s, test_view(), *snapshot).shows_entity_models);

    // Gone: kept.
    const SceneView before = out[0];
    snapshot->entities.clear();
    (void)ride_entities(rig, *snapshot, out, LocalTime{}, 0.5);
    expect_same(out[0], before, 0.0F);

    // No allocation on the way.
    ASSERT_TRUE(snapshot->entities.push_back(e));
    const test::AllocationCounter counter;
    for (int i = 0; i < 100; ++i) {
        (void)ride_entities(rig, *snapshot, out, LocalTime{}, 1.0 / 60.0);
    }
    EXPECT_EQ(counter.count(), 0U);
}

// D-071: the observer watching a remote entity the operator stepped to,
// nearest first, from where its own entity is: the same view as watching
// an entity of the scene there, dead reckoned to the frame's time; one gone
// from the network gives way to its own; a reset goes back to its own;
// nothing allocates.
TEST(RideEntities, AnObserverWatchesARemoteEntityItStepsTo) {
    const auto s = test_scene();
    auto snapshot = std::make_unique<SceneSnapshot>();
    const EntityState own = entity_at(s, 0.0, 0.0, 40.0, {0.0, 0.0, 0.0});
    ASSERT_TRUE(snapshot->entities.push_back(own));
    ObserverConfig oc;
    oc.mode = ObserverMode::tether;
    oc.distance_m = 80.0;
    ObserverControls controls(oc);
    ViewDesc observer = test_view();
    observer.pose.kind = PoseSource::Kind::observer;
    const std::vector<ViewDesc> views{observer};
    const ViewRig rig{views, s, 0.0, &controls};
    std::vector<SceneView> out{reference_scene_view(observer, s)};
    // Two remote entities, 300 m and 120 m from it; the far one moving
    // north at 20 m/s in world axes.
    const EntityState far = entity_at(s, 300.0, 0.0, 60.0, {90.0, 0.0, 0.0});
    const EntityState near = entity_at(s, 0.0, 120.0, 50.0, {180.0, 0.0, 0.0});
    RemoteFrame frame;
    frame.entities.resize(2);
    const LocalTime t0 = LocalTime{} + std::chrono::seconds(100);
    const auto remote = [&](const EntityState& e, std::uint64_t key) {
        RemoteEntity r;
        r.key = key;
        r.type = 0x0102'00E1'1502'0100ULL;
        r.ecef = e.cur.ecef;
        r.to_ecef = e.cur.orientation;
        r.sample_t = t0;
        r.name = {'U', 'H', '6', '0'};
        return r;
    };
    frame.entities[0] = remote(far, 7);
    frame.entities[1] = remote(near, 9);
    frame.count = 2;
    const DMat3 ned = ned_to_ecef(s.origin.lat_deg, s.origin.lon_deg);
    frame.entities[0].motion = Motion{Motion::Axes::world, false, false};
    frame.entities[0].velocity = Vec3(ned * DVec3(20.0, 0.0, 0.0));
    const auto watching = [&](const DVec3& ecef, const DQuat& to_ecef) {
        const ObserverEye cam = observer_eye(controls.state(), ecef, to_ecef);
        ViewDesc fixed = test_view();
        fixed.pose.kind = PoseSource::Kind::world;
        fixed.pose.world_ecef = cam.ecef;
        fixed.pose.world_orientation = cam.to_ecef;
        return ride(s, fixed, *snapshot);
    };
    // Tab: the nearer first, as it is now (its state's time).
    controls.request_target(1);
    (void)ride_entities(rig, *snapshot, out, t0, 0.0, &frame);
    ASSERT_TRUE(controls.target.has_value());
    EXPECT_EQ(*controls.target, 9U);
    expect_same(out[0], watching(near.cur.ecef, near.cur.orientation), 1e-4F);
    EXPECT_TRUE(controls.watching.remote);
    EXPECT_EQ(controls.watching.key, 9U);
    EXPECT_STREQ(controls.watching.name.data(), "UH60");
    EXPECT_NEAR(controls.watching.distance_m, glm::length(near.cur.ecef - own.cur.ecef), 1e-6);
    EXPECT_TRUE(controls.watching.distance_known);
    // Tab again: the farther, 2 s after its state, carried 40 m north.
    controls.request_target(1);
    const LocalTime t2 = t0 + std::chrono::seconds(2);
    (void)ride_entities(rig, *snapshot, out, t2, 0.0, &frame);
    EXPECT_EQ(*controls.target, 7U);
    expect_same(out[0], watching(far.cur.ecef + ned * DVec3(40.0, 0.0, 0.0), far.cur.orientation),
                1e-4F);
    // The distance where the farther is now (dead reckoned), not its state's.
    EXPECT_NEAR(controls.watching.distance_m,
                glm::length(far.cur.ecef + ned * DVec3(40.0, 0.0, 0.0) - own.cur.ecef), 1e-4);
    // Tab past the farthest: its own again.
    controls.request_target(1);
    (void)ride_entities(rig, *snapshot, out, t0, 0.0, &frame);
    EXPECT_FALSE(controls.target.has_value());
    EXPECT_FALSE(controls.watching.remote);
    expect_same(out[0], watching(own.cur.ecef, own.cur.orientation), 1e-4F);
    // Shift+Tab from its own: the farthest.
    controls.request_target(-1);
    (void)ride_entities(rig, *snapshot, out, t0, 0.0, &frame);
    EXPECT_EQ(*controls.target, 7U);
    // It leaves the network: its own.
    frame.entities[0] = frame.entities[1];
    frame.count = 1;
    (void)ride_entities(rig, *snapshot, out, t0, 0.0, &frame);
    EXPECT_FALSE(controls.target.has_value());
    expect_same(out[0], watching(own.cur.ecef, own.cur.orientation), 1e-4F);
    // Two steps in one frame: two along (from its own: the nearer, then the
    // farther), both back on the network.
    frame.entities[0] = remote(far, 7);
    frame.entities[1] = remote(near, 9);
    frame.count = 2;
    controls.request_reset();
    (void)ride_entities(rig, *snapshot, out, t0, 0.0, &frame);
    controls.request_target(1);
    controls.request_target(1);
    (void)ride_entities(rig, *snapshot, out, t0, 0.0, &frame);
    ASSERT_TRUE(controls.target.has_value());
    EXPECT_EQ(*controls.target, 7U);
    controls.request_reset();
    (void)ride_entities(rig, *snapshot, out, t0, 0.0, &frame);
    // Its own entity inactive: a step waits for it, not lost.
    snapshot->entities[0].active = false;
    controls.request_target(1);
    (void)ride_entities(rig, *snapshot, out, t0, 0.0, &frame);
    EXPECT_FALSE(controls.target.has_value());
    snapshot->entities[0].active = true;
    (void)ride_entities(rig, *snapshot, out, t0, 0.0, &frame);
    ASSERT_TRUE(controls.target.has_value());
    // A reset (Home) goes back to its own.
    controls.request_target(1);
    (void)ride_entities(rig, *snapshot, out, t0, 0.0, &frame);
    EXPECT_TRUE(controls.target.has_value());
    controls.request_reset();
    (void)ride_entities(rig, *snapshot, out, t0, 0.0, &frame);
    EXPECT_FALSE(controls.target.has_value());
    // No allocation, stepping and watching.
    const test::AllocationCounter counter;
    for (int i = 0; i < 100; ++i) {
        controls.request_target(i % 3 == 0 ? -1 : 1);
        (void)ride_entities(rig, *snapshot, out, t0, 1.0 / 60.0, &frame);
    }
    EXPECT_EQ(counter.count(), 0U);
}

// D-059: the poses of the modelled entities that are active, as the views
// take them (pose_at), as many as fit.
TEST(RideEntities, EntityPosesAreTheModelledActiveOnes) {
    const auto s = test_scene();
    auto snapshot = std::make_unique<SceneSnapshot>();
    EntityState a = entity_at(s, 10.0, 0.0, 30.0, {45.0, 0.0, 0.0});
    a.id = 2;
    Articulation rotor;  // the host's (D-063), carried with the pose
    rotor.part = 1;
    rotor.enabled = false;
    rotor.offset_m = DVec3(0.5, 0.0, 0.0);
    rotor.angles = Euler{123.0, 0.0, 0.0};
    ASSERT_TRUE(a.parts.push_back(rotor));
    EntityState b = entity_at(s, -20.0, 5.0, 10.0, {});
    b.id = 5;
    EntityState c = entity_at(s, 0.0, 0.0, 0.0, {});
    c.id = 9;
    c.active = false;
    ASSERT_TRUE(snapshot->entities.push_back(a));
    ASSERT_TRUE(snapshot->entities.push_back(b));
    ASSERT_TRUE(snapshot->entities.push_back(c));
    const std::vector<EntityModelConfig> models{{5, "b.glb", DVec3(0.0), {}},
                                                {9, "c.glb", DVec3(0.0), {}},  // inactive
                                                {4, "d.glb", DVec3(0.0), {}},  // none
                                                {2, "a.glb", DVec3(0.0), {}}};
    std::array<EntityPose, 4> out;
    ASSERT_EQ(entity_poses(*snapshot, LocalTime{}, models, out), 2U);
    EXPECT_EQ(out[0].entity, 5U);
    EXPECT_EQ(out[0].ecef, b.cur.ecef);
    EXPECT_EQ(out[1].entity, 2U);
    EXPECT_EQ(out[1].ecef, a.cur.ecef);
    EXPECT_EQ(out[1].to_ecef, a.cur.orientation);
    ASSERT_EQ(out[1].parts.size(), 1U);
    EXPECT_EQ(out[1].parts[0].part, 1);
    EXPECT_FALSE(out[1].parts[0].enabled);
    EXPECT_EQ(out[1].parts[0].offset_m, rotor.offset_m);
    EXPECT_EQ(out[1].parts[0].angles.yaw_deg, 123.0);
    // With a rate, carried on to the pose's time (D-064).
    snapshot->entities[0].parts[0].rate_dps = Euler{10.0, 0.0, 0.0};
    snapshot->entities[0].parts[0].set_at = LocalTime{};
    ASSERT_EQ(entity_poses(*snapshot, LocalTime{} + std::chrono::seconds(2), models, out), 2U);
    EXPECT_NEAR(out[1].parts[0].angles.yaw_deg, 143.0, 1e-9);
    EXPECT_TRUE(out[0].parts.empty());
    EXPECT_EQ(entity_poses(*snapshot, LocalTime{}, models, std::span(out.data(), 1)), 1U);
    const test::AllocationCounter counter;
    for (int i = 0; i < 100; ++i) {
        // A part carried on (its rate set above): the carrying-on path too.
        (void)entity_poses(*snapshot, LocalTime{} + std::chrono::milliseconds(i), models, out);
    }
    EXPECT_EQ(counter.count(), 0U);
}

TEST(RideEntities, AllocatesNothing) {
    const auto s = test_scene();
    std::vector<ViewDesc> views(3, test_view({10.0, 0.0, 0.0}));
    auto snapshot = std::make_unique<SceneSnapshot>();
    ASSERT_TRUE(snapshot->entities.push_back(entity_at(s, 10.0, 20.0, 30.0, {})));
    const ViewRig rig{views, s, 0.0};
    std::vector<SceneView> out(3);
    const test::AllocationCounter counter;
    for (int i = 0; i < 100; ++i) {
        ride_entities(rig, *snapshot, out, LocalTime{});
    }
    EXPECT_EQ(counter.count(), 0U);
}

// An articulated part's motion (D-063), against the ICD's order worked by
// hand: yaw about the part's z (down), then pitch about its y, then roll
// about its x; CIGI's x forward is glTF's +Z, y right its -X, z down its -Y.
TEST(PartMotion, TurnsAboutThePartsOwnAxesInTheIcdsOrder) {
    const auto near = [](const DVec3& a, const DVec3& b) { return glm::length(a - b) < 1e-12; };
    const DVec3 front(0.0, 0.0, 1.0);  // glTF: the part's x, forward
    const DVec3 left(1.0, 0.0, 0.0);
    const DVec3 up(0.0, 1.0, 0.0);
    Articulation a;
    // Yaw 90: forward turns to the right (glTF -X), as a heading would.
    a.angles = Euler{90.0, 0.0, 0.0};
    PartMotion m = part_motion(DMat3(1.0), a);
    EXPECT_TRUE(near(m.turn * front, -left));
    EXPECT_TRUE(near(m.turn * up, up));  // about the vertical
    // Yaw 90 then pitch 30: forward is right and 30 degrees up.
    a.angles = Euler{90.0, 30.0, 0.0};
    m = part_motion(DMat3(1.0), a);
    const double c = std::cos(glm::radians(30.0));
    const double s = std::sin(glm::radians(30.0));
    EXPECT_TRUE(near(m.turn * front, DVec3(-c, s, 0.0)));
    // Roll 90: right (glTF -X) turns down (glTF -Y); forward stays.
    a.angles = Euler{0.0, 0.0, 90.0};
    m = part_motion(DMat3(1.0), a);
    EXPECT_TRUE(near(m.turn * -left, -up));
    EXPECT_TRUE(near(m.turn * front, front));
    // Offsets along x, y, z: forward, right, down.
    a.angles = Euler{};
    a.offset_m = DVec3(1.0, 2.0, 3.0);
    m = part_motion(DMat3(1.0), a);
    EXPECT_TRUE(near(m.shift, DVec3(-2.0, -3.0, 1.0)));

    // A tail rotor: its node rolled 90 degrees about the model's front, so
    // its vertical (glTF +Y) points the model's left (+X), its down the
    // model's right. Its yaw turns it about that, its own axis, not the
    // model's vertical.
    const DMat3 rolled(DVec3(0.0, -1.0, 0.0), DVec3(1.0, 0.0, 0.0), DVec3(0.0, 0.0, 1.0));
    a.offset_m = DVec3(0.0);
    a.angles = Euler{90.0, 0.0, 0.0};
    m = part_motion(rolled, a);
    EXPECT_TRUE(near(m.turn * left, left));  // the axis stays
    // Its right (CIGI y, the node's -X) is the model's up; yaw 90 turns
    // forward to it.
    EXPECT_TRUE(near(m.turn * front, up));
    EXPECT_NEAR(glm::determinant(m.turn), 1.0, 1e-12);
    a.angles = Euler{};
    a.offset_m = DVec3(0.0, 0.0, 1.0);  // down along its own z: the model's right
    EXPECT_TRUE(near(part_motion(rolled, a).shift, -left));
}

// A spinning part's blur copies (D-065): one per 0.25 m its farthest point
// travels in a frame, at its fastest axis's rate, at most 32; none below a
// step.
TEST(PartBlur, CopiesFollowTheTipsTravelInAFrame) {
    Articulation a;
    EXPECT_EQ(blur_copies(a, 1.0 / 60.0, 8.18), 1U);  // still
    // A tip 1 m out turning 0.25 m a frame (14.32 deg): one step, no blur.
    a.rate_dps = Euler{glm::degrees(0.25) * 60.0, 0.0, 0.0};
    EXPECT_EQ(blur_copies(a, 1.0 / 60.0, 1.0 - 1e-9), 1U);
    // A main rotor at 258 rpm, 8.18 m: 25.8 deg, its tip 3.68 m.
    a.rate_dps = Euler{1548.0, 0.0, 0.0};
    EXPECT_EQ(blur_copies(a, 1.0 / 60.0, 8.18), 15U);
    // A tail rotor, 1.34 m, about its pitch, backwards: 119 deg, 2.78 m.
    a.rate_dps = Euler{0.0, -7140.0, 0.0};
    EXPECT_EQ(blur_copies(a, 1.0 / 60.0, 1.34), 12U);
    a.rate_dps = Euler{0.0, 0.0, 36000.0};  // far past: the most
    EXPECT_EQ(blur_copies(a, 1.0 / 60.0, 8.18), kMaxBlurCopies);
    a.rate_dps = Euler{1548.0, 0.0, 0.0};
    EXPECT_EQ(blur_copies(a, 1.0 / 30.0, 8.18), 30U);  // a longer frame, a longer turn
    a.rate_dps = Euler{std::numeric_limits<double>::quiet_NaN(), 0.0, 0.0};
    EXPECT_EQ(blur_copies(a, 1.0 / 60.0, 8.18), 1U);
}

}  // namespace
}  // namespace fovea
