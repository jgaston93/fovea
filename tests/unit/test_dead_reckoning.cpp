// Dead reckoning (D-067): IEEE 1278.1-2012 Annex E's closed forms checked
// against the motion they stand for, integrated step by step here (RK4):
// the body turning at its angular velocity (body axes), so its axes to
// world go as dB/dt = B [w]x; the world algorithms moving at V + A t, the
// body ones at B(t) (Vb + Ab t). A misreading of the standard's formulas
// would land somewhere else.
#include <cmath>
#include <limits>
#include <numbers>
#include <string>
#include <vector>

#include <gtest/gtest.h>

#include "fovea/core/attitude.hpp"
#include "fovea/core/dead_reckoning.hpp"

namespace fovea {
namespace {

// dB/dt for a body turning at w (body axes): each body axis's rate of
// change in world axes is B (w x e_j), built from cross products, not the
// code's skew matrix.
DMat3 turned(const DMat3& b, const DVec3& w) {
    DMat3 out(0.0);
    for (int j = 0; j < 3; ++j) {
        DVec3 axis(0.0);
        axis[j] = 1.0;
        out[j] = b * glm::cross(w, axis);
    }
    return out;
}

struct Motion3 {
    DVec3 p;
    DMat3 b;  // body to world
};

// The motion integrated: `steps` RK4 steps over t.
Motion3 integrate(const RemoteEntity& e, double t, int steps) {
    const bool body = e.motion.axes == Motion::Axes::body;
    const DVec3 v(e.velocity);
    const DVec3 a = e.motion.accelerating ? DVec3(e.acceleration) : DVec3(0.0);
    const DVec3 w(e.angular_velocity);
    // The path's frame turns at w for the body axes whether or not the
    // drawn orientation does (Table E.1's 6 and 9).
    const auto deriv = [&](double tau, const DMat3& b, DVec3& dp, DMat3& db) {
        db = turned(b, w);
        dp = body ? b * (v + a * tau) : v + a * tau;
    };
    // The displacement integrated (an ECEF position's millions of metres
    // would swallow the steps' digits), added at the end.
    Motion3 m{DVec3(0.0), glm::mat3_cast(e.to_ecef)};
    const double h = t / steps;
    for (int i = 0; i < steps; ++i) {
        const double tau = i * h;
        DVec3 p1, p2, p3, p4;
        DMat3 b1, b2, b3, b4;
        deriv(tau, m.b, p1, b1);
        deriv(tau + h / 2, m.b + b1 * (h / 2), p2, b2);
        deriv(tau + h / 2, m.b + b2 * (h / 2), p3, b3);
        deriv(tau + h, m.b + b3 * h, p4, b4);
        m.p += (p1 + 2.0 * p2 + 2.0 * p3 + p4) * (h / 6);
        m.b += (b1 + 2.0 * b2 + 2.0 * b3 + b4) * (h / 6);
    }
    if (!e.motion.turning) {
        m.b = glm::mat3_cast(e.to_ecef);
    }
    m.p += e.ecef;
    return m;
}

// Every motion Annex E names (Table E.1's eight that move).
std::vector<Motion> motions() {
    std::vector<Motion> out;
    for (const auto axes : {Motion::Axes::world, Motion::Axes::body}) {
        for (const bool accelerating : {false, true}) {
            for (const bool turning : {false, true}) {
                out.push_back(Motion{axes, accelerating, turning});
            }
        }
    }
    return out;
}

std::string name(const Motion& m) {
    return std::string(m.axes == Motion::Axes::world ? "world" : "body") +
           (m.accelerating ? " accelerating" : "") + (m.turning ? " turning" : "");
}

RemoteEntity moving(const Motion& m) {
    RemoteEntity e;
    e.ecef = DVec3(422000.0, -5361000.0, 3602000.0);
    e.to_ecef = body_to_ned(Euler{37.0, -12.0, 25.0});
    e.motion = m;
    e.velocity = Vec3(40.0F, -3.0F, 1.5F);
    e.acceleration = Vec3(1.0F, 0.5F, -0.25F);
    e.angular_velocity = Vec3(0.05F, -0.08F, 0.3F);
    return e;
}

TEST(DeadReckoning, EachAlgorithmIsTheMotionItStandsFor) {
    for (const Motion& mo : motions()) {
        const RemoteEntity e = moving(mo);
        const double t = 3.7;
        const DeadReckoned d = dead_reckon(e, t);
        const Motion3 m = integrate(e, t, 4000);
        EXPECT_LT(glm::length(d.ecef - m.p), 1e-6) << name(mo);
        const DMat3 b = glm::mat3_cast(d.to_ecef);
        for (int c = 0; c < 3; ++c) {
            EXPECT_LT(glm::length(b[c] - m.b[c]), 1e-6) << name(mo) << " column " << c;
        }
    }
}

// A body-axes algorithm turning right at a steady rate: a circle (radius
// speed / rate), half of it in half a turn's time, 2r to the right.
TEST(DeadReckoning, ATurnInBodyAxesIsACircle) {
    RemoteEntity e;
    e.motion = Motion{Motion::Axes::body, false, true};  // RPB
    e.velocity = Vec3(10.0F, 0.0F, 0.0F);
    e.angular_velocity = Vec3(0.0F, 0.0F, 0.1F);  // about z, down: to the right
    // The rate as the entity holds it (a float, not quite 0.1).
    const double rate = static_cast<double>(e.angular_velocity.z);
    const double half_turn = std::numbers::pi / rate;
    const DeadReckoned d = dead_reckon(e, half_turn);
    EXPECT_LT(glm::length(d.ecef - DVec3(0.0, 2.0 * 10.0 / rate, 0.0)), 1e-9);  // body = world
    // Turned half round: its nose backwards.
    EXPECT_LT(glm::length(glm::mat3_cast(d.to_ecef) * DVec3(1, 0, 0) - DVec3(-1, 0, 0)), 1e-9);
    // The same velocity in world axes (RPW) goes straight on.
    e.motion = Motion{Motion::Axes::world, false, true};
    EXPECT_LT(glm::length(dead_reckon(e, half_turn).ecef - DVec3(10.0 * half_turn, 0.0, 0.0)),
              1e-9);
}

TEST(DeadReckoning, WithoutTurningTheLimitsAreTaken) {
    for (const Motion& mo : motions()) {
        RemoteEntity e = moving(mo);
        e.angular_velocity = Vec3(0.0F);
        const DeadReckoned d = dead_reckon(e, 2.0);
        const Motion3 m = integrate(e, 2.0, 200);
        EXPECT_LT(glm::length(d.ecef - m.p), 1e-6) << name(mo);
        EXPECT_TRUE(std::isfinite(d.to_ecef.w)) << name(mo);
        // A hair of turning: the integrated motion, as exactly (the closed
        // forms alone cancel to millimetres of noise here).
        e.angular_velocity = Vec3(1e-7F, 2e-7F, -1e-7F);
        const Motion3 slow = integrate(e, 2.0, 200);
        EXPECT_LT(glm::length(dead_reckon(e, 2.0).ecef - slow.p), 1e-8) << name(mo);
        // Either side of the series' edge (0.05 rad turned): continuous.
        e.angular_velocity = Vec3(0.0F, 0.0F, 0.025F);
        const Motion3 edge = integrate(e, 2.0, 2000);
        EXPECT_LT(glm::length(dead_reckon(e, 2.0).ecef - edge.p), 1e-8) << name(mo);
        const Motion3 below = integrate(e, 1.96, 2000);  // 0.049 rad: the series'
        EXPECT_LT(glm::length(dead_reckon(e, 1.96).ecef - below.p), 1e-8) << name(mo);
    }
}

// A nose-up turn (about y, the right wing) at the identity orientation: the
// path curves up, toward -z (z is down), the nose with it.
TEST(DeadReckoning, APitchUpTurnsTheNoseUp) {
    RemoteEntity e;
    e.motion = Motion{Motion::Axes::body, false, true};
    e.velocity = Vec3(10.0F, 0.0F, 0.0F);
    e.angular_velocity = Vec3(0.0F, 0.5F, 0.0F);
    const double rate = static_cast<double>(e.angular_velocity.y);
    const double quarter = std::numbers::pi / 2.0 / rate;
    const DeadReckoned d = dead_reckon(e, quarter);
    const double r = 10.0 / rate;
    EXPECT_LT(glm::length(d.ecef - DVec3(r, 0.0, -r)), 1e-9);  // a quarter circle, up
    EXPECT_LT(glm::length(glm::mat3_cast(d.to_ecef) * DVec3(1, 0, 0) - DVec3(0, 0, -1)), 1e-9);
    // And rolling right (about x): the right wing goes down (+z).
    RemoteEntity roll;
    roll.motion = Motion{Motion::Axes::world, false, true};
    roll.angular_velocity = Vec3(0.5F, 0.0F, 0.0F);
    const DeadReckoned rr =
        dead_reckon(roll, std::numbers::pi / 2.0 / static_cast<double>(roll.angular_velocity.x));
    EXPECT_LT(glm::length(glm::mat3_cast(rr.to_ecef) * DVec3(0, 1, 0) - DVec3(0, 0, 1)), 1e-9);
}

TEST(DeadReckoning, HeldFrozenAndNoTimeHoldIt) {
    // Held (Static, or an algorithm not defined): where it is.
    const RemoteEntity held = moving(Motion{});
    EXPECT_EQ(dead_reckon(held, 5.0).ecef, held.ecef);
    EXPECT_EQ(dead_reckon(held, 5.0).to_ecef, held.to_ecef);
    // Frozen (5.3.2.3.5): neither moved nor turned.
    RemoteEntity frozen = moving(Motion{Motion::Axes::body, true, true});
    frozen.frozen = true;
    EXPECT_EQ(dead_reckon(frozen, 5.0).ecef, frozen.ecef);
    EXPECT_EQ(dead_reckon(frozen, 5.0).to_ecef, frozen.to_ecef);
    // No time, or none that's finite.
    const RemoteEntity e = moving(Motion{Motion::Axes::world, true, true});
    for (const double t : {0.0, -1.0, std::numeric_limits<double>::infinity(),
                           std::numeric_limits<double>::quiet_NaN()}) {
        EXPECT_EQ(dead_reckon(e, t).ecef, e.ecef) << t;
        EXPECT_EQ(dead_reckon(e, t).to_ecef, e.to_ecef) << t;
    }
    // An orientation a little off unit length: the same path as its unit one.
    RemoteEntity scaled = moving(Motion{Motion::Axes::body, false, false});
    const DVec3 unit = dead_reckon(scaled, 3.0).ecef;
    scaled.to_ecef = scaled.to_ecef * 1.01;
    EXPECT_LT(glm::length(dead_reckon(scaled, 3.0).ecef - unit), 1e-9);
}

}  // namespace
}  // namespace fovea
