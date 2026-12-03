#include "fovea/render/thermal.hpp"

#include <algorithm>
#include <cmath>
#include <numbers>

#include "fovea/core/celestial.hpp"
#include "fovea/core/geodesy.hpp"

namespace fovea {
namespace {

// Each class's constants (D-061): set by eye for a plausible picture, not
// measured. `gain`: kelvin over the air for a day's full sun held (the lagged
// sun's height at 1); `lag_h`: how many hours its heat lags the sun (its
// thermal inertia); `cooling`: kelvin under the air it radiates to a clear
// sky; `sun`: kelvin full sun on it now adds (a black surface facing it).
struct ClassModel {
    double gain;
    double lag_h;
    double cooling;
    double sun;
};
constexpr std::array<ClassModel, 6> kClasses = {{
    {4.0, 1.5, 2.5, 6.0},    // vegetation: transpiring, cool by day and night
    {12.0, 2.5, 2.0, 12.0},  // soil
    {18.0, 4.0, 0.0, 14.0},  // asphalt: dark and dense, warm into the night
    {12.0, 4.0, 1.0, 10.0},  // concrete
    {0.0, 0.0, 0.0, 0.0},    // water: the day's mean air, a kelvin over (below)
    {8.0, 2.0, 1.0, 10.0},   // buildings: roofs and walls
}};

constexpr double kAirSwingK = 5.0;     // the air's swing either side of its mean
constexpr double kAirWarmestH = 15.0;  // local solar time of its warmest
constexpr double kWaterOverAirK = 1.0;
constexpr double kClearSkyDropK = 30.0;
constexpr int kHistorySteps = 48;  // the sun's last day, every half hour
constexpr double kStepH = 0.5;

double sun_height(double julian_date, const DVec3& up) noexcept {
    return std::max(glm::dot(sun_towards(julian_date), up), 0.0);
}

}  // namespace

ThermalScene thermal_scene(double julian_date_utc, const DVec3& eye_ecef, double air_mean_c,
                           double visibility_m) noexcept {
    const Geodetic eye = ecef_to_geodetic(eye_ecef);
    const DVec3 up = ned_to_ecef(eye.lat_deg, eye.lon_deg) * DVec3(0.0, 0.0, -1.0);
    // The sun's height over the last day, now first: what each class's heat
    // lags behind.
    std::array<double, kHistorySteps> height{};
    for (int k = 0; k < kHistorySteps; ++k) {
        height[static_cast<std::size_t>(k)] = sun_height(julian_date_utc - k * kStepH / 24.0, up);
    }
    // Local mean solar time, for the air's daily swing.
    const double utc_h = std::fmod(julian_date_utc + 0.5, 1.0) * 24.0;
    const double solar_h = std::fmod(utc_h + eye.lon_deg / 15.0 + 48.0, 24.0);
    const double mean_k = air_mean_c + 273.15;
    ThermalScene s;
    const double swing =
        kAirSwingK * std::cos(2.0 * std::numbers::pi * (solar_h - kAirWarmestH) / 24.0);
    s.air_k = mean_k + swing;
    const double sun_now = height[0];
    s.sun_height = sun_now;
    for (std::size_t c = 0; c < kClasses.size(); ++c) {
        const ClassModel& m = kClasses[c];
        if (static_cast<ThermalClass>(c) == ThermalClass::water) {
            s.base_k[c] = static_cast<float>(mean_k + kWaterOverAirK - s.air_k);
            s.sun_k[c] = 0.0F;
            continue;
        }
        // The sun's height averaged over the past, each step weighed down by
        // e^(-t / lag): heat taken in hours ago still held.
        double held = 0.0;
        double weights = 0.0;
        for (int k = 0; k < kHistorySteps; ++k) {
            const double w = std::exp(-k * kStepH / m.lag_h);
            held += w * height[static_cast<std::size_t>(k)];
            weights += w;
        }
        s.base_k[c] = static_cast<float>(m.gain * held / weights - m.cooling);
        s.sun_k[c] = static_cast<float>(m.sun * (sun_now > 0.0 ? 1.0 : 0.0));
    }
    // Haze hides less from the infrared than from the eye: a third of the
    // visible extinction (ln 20 / V, the meteorological optical range). Fog's
    // droplets block it as they block light: the sky's cold fades as the
    // visibility drops below 20 km.
    const double v = std::max(visibility_m, 1.0);
    s.extinction_per_m = std::log(20.0) / v / 3.0;
    s.sky_drop_k = kClearSkyDropK * std::clamp(v / 20000.0, 0.15, 1.0);
    // The sensor's automatic setting (D-061): spanning the land's classes,
    // from the coolest out of the sun to the warmest in it, as a camera's
    // automatic gain on the ground does (the sky, colder, goes black).
    double hottest = -1e9;
    double coolest = 1e9;
    for (const ThermalClass c :
         {ThermalClass::vegetation, ThermalClass::soil, ThermalClass::asphalt,
          ThermalClass::concrete, ThermalClass::building}) {
        const auto k = static_cast<std::size_t>(c);
        const auto base = static_cast<double>(s.base_k[k]);
        coolest = std::min(coolest, base);
        hottest = std::max(hottest, base + 0.6 * static_cast<double>(s.sun_k[k]) * sun_now);
    }
    s.level_k = 0.5 * (hottest + coolest);
    s.span_k = std::max(1.2 * (hottest - coolest), 3.0);
    return s;
}

}  // namespace fovea
