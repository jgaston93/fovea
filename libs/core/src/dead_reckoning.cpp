#include "fovea/core/dead_reckoning.hpp"

#include <cmath>

namespace fovea {
namespace {

// [w]x: the skew matrix of the body's angular velocity (E.7.2.4, p. 677),
// glm's columns: column 0 is (0, wz, -wy).
DMat3 skew(const DVec3& w) {
    return DMat3(DVec3(0.0, w.z, -w.y), DVec3(-w.z, 0.0, w.x), DVec3(w.y, -w.x, 0.0));
}

DMat3 outer(const DVec3& w) {
    return DMat3(w * w.x, w * w.y, w * w.z);
}

// Annex E's coefficients as functions of the angle turned, x = |w| t, each
// divided by the power of x that keeps it finite. Their closed forms lose
// their digits as x goes to 0 (terms near 1 cancelling, then divided by a
// small power of |w|): below 0.05 their Taylor series (to x^4; under 1e-11
// from the closed forms there, checked at 60 digits), above it the closed
// forms (their numerators then well above rounding).
struct Coefficients {
    double c1;  // (1 - cos x) / x^2
    double s1;  // sin x / x
    double c3;  // (x - sin x) / x^3
    double f;   // (x^2 / 2 - cos x - x sin x + 1) / x^4
    double g;   // (cos x + x sin x - 1) / x^2
    double h;   // (sin x - x cos x) / x^3
};

Coefficients coefficients(double x) {
    if (x < 0.05) {
        const double x2 = x * x;
        const double x4 = x2 * x2;
        return {0.5 - x2 / 24.0 + x4 / 720.0,         1.0 - x2 / 6.0 + x4 / 120.0,
                1.0 / 6.0 - x2 / 120.0 + x4 / 5040.0, 0.125 - x2 / 144.0 + x4 / 5760.0,
                0.5 - x2 / 8.0 + x4 / 144.0,          1.0 / 3.0 - x2 / 30.0 + x4 / 840.0};
    }
    const double sx = std::sin(x);
    const double cx = std::cos(x);
    const double x2 = x * x;
    return {(1.0 - cx) / x2,          sx / x,
            (x - sx) / (x2 * x),      (0.5 * x2 - cx - x * sx + 1.0) / (x2 * x2),
            (cx + x * sx - 1.0) / x2, (sx - x * cx) / (x2 * x)};
}

}  // namespace

DeadReckoned dead_reckon(const RemoteEntity& e, double dt_s) {
    DeadReckoned out{e.ecef, e.to_ecef};
    if (e.frozen || e.motion.axes == Motion::Axes::held || !(dt_s > 0.0) || !std::isfinite(dt_s)) {
        return out;  // frozen (5.3.2.3.5, p. 53), held, or no (finite) time: where it is
    }
    const double t = dt_s;
    const DVec3 v(e.velocity);
    const DVec3 a(e.acceleration);
    const DVec3 w(e.angular_velocity);
    const double x = glm::length(w) * t;  // the angle turned
    const Coefficients k = coefficients(x);
    const DMat3 omega = skew(w);
    const DMat3 ww = outer(w);
    const DMat3 eye(1.0);
    // DR: body coordinates at t0 to body coordinates at t0 + t (E.7.2.3-4,
    // pp. 676-677; R = DR R0 is then world to body at t0 + t):
    // ((1 - cos)/|w|^2) w w^T + cos I - (sin/|w|) [w]x, each coefficient as
    // k's times the power of t it carries.
    const DMat3 dr = (k.c1 * t * t) * ww + std::cos(x) * eye - (k.s1 * t) * omega;
    // Body to world: R0 transposed (a unit quaternion's; normalized, so a
    // caller's rounding can't scale the path).
    const DMat3 b0 = glm::mat3_cast(glm::normalize(e.to_ecef));
    if (e.motion.axes == Motion::Axes::world) {
        // World axes (Table E.1): P0 + V t (+ 1/2 A t^2, accelerating).
        out.ecef = e.ecef + v * t;
        if (e.motion.accelerating) {
            out.ecef += 0.5 * a * t * t;
        }
    } else {
        // Body axes (E.7.3.2, pp. 679-680): P0 + R0^T (R1 Vb (+ R2 Ab for 8,
        // 9)), R1 and R2 the integrals of the body axes' turning:
        // R1 = ((|w|t - sin)/|w|^3) w w^T + (sin/|w|) I + ((1 - cos)/|w|^2) [w]x,
        // R2 = ((|w|^2 t^2 / 2 - cos - |w|t sin + 1)/|w|^4) w w^T
        //    + ((cos + |w|t sin - 1)/|w|^2) I + ((sin - |w|t cos)/|w|^3) [w]x.
        const DMat3 r1 = (k.c3 * t * t * t) * ww + (k.s1 * t) * eye + (k.c1 * t * t) * omega;
        DVec3 body = r1 * v;
        if (e.motion.accelerating) {
            const DMat3 r2 =
                (k.f * t * t * t * t) * ww + (k.g * t * t) * eye + (k.h * t * t * t) * omega;
            body += r2 * a;
        }
        out.ecef = e.ecef + b0 * body;
    }
    if (e.motion.turning) {
        // R = DR R0, world to body: body to world, B0 DR^T.
        out.to_ecef = glm::normalize(glm::quat_cast(b0 * glm::transpose(dr)));
    }
    return out;
}

}  // namespace fovea
