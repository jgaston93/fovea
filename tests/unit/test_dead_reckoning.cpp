// Dead reckoning (D-067): IEEE 1278.1-2012 Annex E's closed forms checked
// against the motion they stand for, integrated step by step here (RK4):
// the body turning at its angular velocity (body axes), so its axes to
// world go as dB/dt = B [w]x; the world algorithms moving at V + A t, the
// body ones at B(t) (Vb + Ab t). A misreading of the standard's formulas
// would land somewhere else.
#include <cmath>
#include <numbers>

#include <gtest/gtest.h>

#include "fovea/core/attitude.hpp"
#include "fovea/core/dead_reckoning.hpp"

namespace fovea {
namespace {

DMat3 skew(const DVec3& w) {
    return DMat3(DVec3(0.0, w.z, -w.y), DVec3(-w.z, 0.0, w.x), DVec3(w.y, -w.x, 0.0));
}

struct Motion {
    DVec3 p;
    DMat3 b;  // body to world
};

// The motion integrated: `steps` RK4 steps over t.
Motion integrate(const RemoteEntity& e, double t, int steps) {
    const bool body = e.dead_reckoning >= 6;
    const bool rotating = e.dead_reckoning == 3 || e.dead_reckoning == 4 || e.dead_reckoning == 7 ||
                          e.dead_reckoning == 8;
    const bool second = e.dead_reckoning == 4 || e.dead_reckoning == 5 || e.dead_reckoning == 8 ||
                        e.dead_reckoning == 9;
    const DVec3 v(e.velocity);
    const DVec3 a = second ? DVec3(e.acceleration) : DVec3(0.0);
    const DMat3 w = skew(DVec3(e.angular_velocity));
    // The path's frame turns at w for the body algorithms whether or not
    // the drawn orientation does (6 and 9 use w for position, Table E.1).
    const auto deriv = [&](double tau, const DMat3& b, DVec3& dp, DMat3& db) {
        db = b * w;
        dp = body ? b * (v + a * tau) : v + a * tau;
    };
    // The displacement integrated (an ECEF position's millions of metres
    // would swallow the steps' digits), added at the end.
    Motion m{DVec3(0.0), glm::mat3_cast(e.to_ecef)};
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
    if (!rotating) {
        m.b = glm::mat3_cast(e.to_ecef);
    }
    m.p += e.ecef;
    return m;
}

RemoteEntity moving(unsigned algorithm) {
    RemoteEntity e;
    e.ecef = DVec3(422000.0, -5361000.0, 3602000.0);
    e.to_ecef = body_to_ned(Euler{37.0, -12.0, 25.0});
    e.dead_reckoning = static_cast<std::uint8_t>(algorithm);
    e.velocity = Vec3(40.0F, -3.0F, 1.5F);
    e.acceleration = Vec3(1.0F, 0.5F, -0.25F);
    e.angular_velocity = Vec3(0.05F, -0.08F, 0.3F);
    return e;
}

TEST(DeadReckoning, EachAlgorithmIsTheMotionItStandsFor) {
    for (unsigned alg = 2; alg <= 9; ++alg) {
        const RemoteEntity e = moving(alg);
        const double t = 3.7;
        const DeadReckoned d = dead_reckon(e, t);
        const Motion m = integrate(e, t, 4000);
        EXPECT_LT(glm::length(d.ecef - m.p), 1e-6) << "algorithm " << alg;
        const DMat3 b = glm::mat3_cast(d.to_ecef);
        for (int c = 0; c < 3; ++c) {
            EXPECT_LT(glm::length(b[c] - m.b[c]), 1e-6) << "algorithm " << alg << " column " << c;
        }
    }
}

// A body-axes algorithm turning right at a steady rate: a circle (radius
// speed / rate), half of it in half a turn's time, 2r to the right.
TEST(DeadReckoning, ATurnInBodyAxesIsACircle) {
    RemoteEntity e;
    e.dead_reckoning = 7;  // RPB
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
    e.dead_reckoning = 3;
    EXPECT_LT(glm::length(dead_reckon(e, half_turn).ecef - DVec3(10.0 * half_turn, 0.0, 0.0)),
              1e-9);
}

TEST(DeadReckoning, WithoutTurningTheLimitsAreTaken) {
    for (unsigned alg = 2; alg <= 9; ++alg) {
        RemoteEntity e = moving(alg);
        e.angular_velocity = Vec3(0.0F);
        const DeadReckoned d = dead_reckon(e, 2.0);
        const Motion m = integrate(e, 2.0, 200);
        EXPECT_LT(glm::length(d.ecef - m.p), 1e-6) << "algorithm " << alg;
        EXPECT_TRUE(std::isfinite(d.to_ecef.w)) << "algorithm " << alg;
        // A hair of turning: the integrated motion, as exactly (the closed
        // forms alone cancel to millimetres of noise here).
        e.angular_velocity = Vec3(1e-7F, 2e-7F, -1e-7F);
        const Motion slow = integrate(e, 2.0, 200);
        EXPECT_LT(glm::length(dead_reckon(e, 2.0).ecef - slow.p), 1e-8) << "algorithm " << alg;
        // Either side of the series' edge (0.05 rad turned): continuous.
        e.angular_velocity = Vec3(0.0F, 0.0F, 0.025F);
        const Motion edge = integrate(e, 2.0, 2000);
        EXPECT_LT(glm::length(dead_reckon(e, 2.0).ecef - edge.p), 1e-8) << "algorithm " << alg;
        const Motion below = integrate(e, 1.96, 2000);  // 0.049 rad: the series'
        EXPECT_LT(glm::length(dead_reckon(e, 1.96).ecef - below.p), 1e-8) << "algorithm " << alg;
    }
}

TEST(DeadReckoning, StaticFrozenUnknownAndNoTimeHoldIt) {
    for (const unsigned alg : {0U, 1U, 10U, 255U}) {
        const RemoteEntity e = moving(alg);
        const DeadReckoned d = dead_reckon(e, 5.0);
        EXPECT_EQ(d.ecef, e.ecef) << alg;
        EXPECT_EQ(d.to_ecef, e.to_ecef) << alg;
    }
    RemoteEntity frozen = moving(4);
    frozen.frozen = true;  // 5.3.2.3.5: not dead reckoned
    EXPECT_EQ(dead_reckon(frozen, 5.0).ecef, frozen.ecef);
    const RemoteEntity e = moving(4);
    EXPECT_EQ(dead_reckon(e, 0.0).ecef, e.ecef);
    EXPECT_EQ(dead_reckon(e, -1.0).ecef, e.ecef);
}

}  // namespace
}  // namespace fovea
