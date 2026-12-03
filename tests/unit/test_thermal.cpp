// Infrared views' temperatures (D-061): the thermal model's day and night.

#include <cmath>

#include <gtest/gtest.h>

#include "fovea/core/celestial.hpp"
#include "fovea/core/geodesy.hpp"
#include "fovea/render/thermal.hpp"

namespace fovea {
namespace {

// A summer day at a mid-latitude airfield (34.6 N, 86.8 W: local solar time
// is UTC less 5.8 hours).
const DVec3 kEye = geodetic_to_ecef({34.6372, -86.7751, 200.0});

ThermalScene at_utc(double hours, double visibility_m = 50000.0) {
    return thermal_scene(julian_date(2026, 6, 21, hours * 3600.0), kEye, 25.0, visibility_m);
}

float of(const ThermalScene& s, ThermalClass c) {
    return s.base_k[static_cast<std::size_t>(c)];
}
float sun_of(const ThermalScene& s, ThermalClass c) {
    return s.sun_k[static_cast<std::size_t>(c)];
}

TEST(Thermal, AfternoonPavementAndSoilAreWarmerThanVegetation) {
    const ThermalScene s = at_utc(20.0);  // about 2 pm local
    EXPECT_GT(of(s, ThermalClass::asphalt), of(s, ThermalClass::vegetation) + 5.0F);
    EXPECT_GT(of(s, ThermalClass::soil), of(s, ThermalClass::vegetation));
    EXPECT_GT(sun_of(s, ThermalClass::asphalt), 0.0F);  // the sun up: it adds
}

TEST(Thermal, BeforeDawnPavementHoldsItsHeatAndVegetationIsCoolest) {
    const ThermalScene s = at_utc(9.0);  // about 3 am local
    EXPECT_GT(of(s, ThermalClass::asphalt), of(s, ThermalClass::soil));
    EXPECT_GT(of(s, ThermalClass::soil), of(s, ThermalClass::vegetation));
    EXPECT_LT(of(s, ThermalClass::vegetation), 0.0F);   // below the air: a clear sky cools it
    EXPECT_GT(of(s, ThermalClass::asphalt), 0.5F);      // above it: the day's heat still held
    EXPECT_EQ(sun_of(s, ThermalClass::asphalt), 0.0F);  // no sun to add
}

TEST(Thermal, WaterStaysNearTheDaysMean) {
    const ThermalScene day = at_utc(20.0);
    const ThermalScene night = at_utc(9.0);
    // Over the air: below it in the afternoon, above it before dawn.
    EXPECT_LT(of(day, ThermalClass::water), 0.0F);
    EXPECT_GT(of(night, ThermalClass::water), 0.0F);
    EXPECT_NEAR(day.air_k + static_cast<double>(of(day, ThermalClass::water)),
                night.air_k + static_cast<double>(of(night, ThermalClass::water)), 1e-3);
}

TEST(Thermal, TheAirIsWarmestInTheAfternoon) {
    EXPECT_GT(at_utc(20.8).air_k, at_utc(10.8).air_k + 8.0);  // 15:00 against 05:00 solar
    EXPECT_NEAR(at_utc(20.8).air_k, 273.15 + 25.0 + 5.0, 0.2);
}

TEST(Thermal, HazeShortensItsReachAndWarmsTheSky) {
    const ThermalScene clear = at_utc(20.0, 50000.0);
    const ThermalScene hazy = at_utc(20.0, 3000.0);
    EXPECT_GT(hazy.extinction_per_m, clear.extinction_per_m * 10.0);
    EXPECT_LT(hazy.sky_drop_k, clear.sky_drop_k);
    // Still farther than the eye sees: a third of the visible extinction.
    EXPECT_NEAR(hazy.extinction_per_m, std::log(20.0) / 3000.0 / 3.0, 1e-9);
}

// Every land class, out of the sun and in it, inside black to white.
TEST(Thermal, TheAutomaticSettingSpansTheLand) {
    for (const double h : {9.0, 14.0, 20.0, 1.0}) {
        const ThermalScene s = at_utc(h);
        EXPECT_GE(s.span_k, 3.0);
        const double lo = s.level_k - 0.5 * s.span_k;
        const double hi = s.level_k + 0.5 * s.span_k;
        for (const ThermalClass c :
             {ThermalClass::vegetation, ThermalClass::soil, ThermalClass::asphalt,
              ThermalClass::concrete, ThermalClass::building}) {
            const auto base = static_cast<double>(of(s, c));
            EXPECT_GE(base, lo) << "class " << static_cast<int>(c) << " at " << h;
            EXPECT_LE(base, hi) << "class " << static_cast<int>(c) << " at " << h;
            // In the sun now, as squarely as level ground takes it.
            EXPECT_LE(base + 0.6 * static_cast<double>(sun_of(s, c)) * s.sun_height, hi + 1e-6);
        }
    }
}

TEST(Thermal, TheSunAloneIsWhereTheSkyPutsIt) {
    for (const double h : {0.0, 6.5, 13.0, 19.25}) {
        const double jd = julian_date(2026, 6, 21, h * 3600.0);
        EXPECT_LT(glm::length(sun_towards(jd) - sky_bodies(jd).sun), 1e-12);
    }
}

}  // namespace
}  // namespace fovea
