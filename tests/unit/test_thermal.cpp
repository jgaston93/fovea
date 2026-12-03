// Infrared views' temperatures (D-062): the sourced model against measured
// surfaces, its forcing and extinction against their sources' numbers.

#include <algorithm>
#include <cmath>
#include <cstdio>

#include <gtest/gtest.h>

#include "fovea/core/celestial.hpp"
#include "fovea/core/geodesy.hpp"
#include "fovea/render/thermal.hpp"

namespace fovea {
namespace {

// The model's sunlit level surface of class c at local clock hour h plus
// `shift_h` (its zone utc_offset), run on through the day from one start.
struct Day {
    double lat;
    double lon;
    double alt;
    int year;
    unsigned month;
    unsigned day;
    double utc_offset_h;
    ThermalWeather weather;
};

std::array<double, 25> sunlit_c(const Day& d, ThermalClass c, double shift_h = 0.0) {
    ThermalModel model;
    const DVec3 eye = geodetic_to_ecef({d.lat, d.lon, d.alt});
    std::array<double, 25> out{};
    for (int h = 0; h <= 24; ++h) {
        const double jd =
            julian_date(d.year, d.month, d.day, 0.0) + (h + shift_h - d.utc_offset_h) / 24.0;
        const ThermalScene& s = model.update(jd, eye, d.weather);
        const auto i = static_cast<std::size_t>(c);
        out[static_cast<std::size_t>(h)] =
            s.air_k - 273.15 + static_cast<double>(s.shade_k[i] + s.sun_k[i]);
    }
    return out;
}

// Grass against NOAA's U.S. Climate Reference Network: Manhattan 6 SSW,
// Kansas (39.10 N, 96.61 W, a prairie site), 25 June 2023, a clear day.
// Its hourly infrared surface temperature (local standard time, each the
// hour's mean, ending at the hour: compared at the half hour before), read
// from NCEI's hourly02 file; the day's hourly air 16.2 to 30.0 C, its
// humidity a mean of 49%. No wind in the file: FAO-56's 2 m/s.
TEST(Thermal, GrassFollowsAMeasuredPrairieDay) {
    Day d{39.10, -96.61, 324.0, 2023, 6, 25, -6.0, {}};
    d.weather.air_range_k = 30.0 - 16.2;
    d.weather.air_mean_c = 30.0 - d.weather.air_range_k * 0.53625;  // the profile's mean (D-062)
    d.weather.relative_humidity_pct = 49.0;
    const auto t = sunlit_c(d, ThermalClass::vegetation, -0.5);
    // Measured, hour: 00 15.6, 02 15.3, 04 16.8, 06 16.1, 08 21.3, 10 28.6,
    // 12 34.5, 14 36.8, 16 34.3, 18 29.6, 20 23.1, 22 16.8.
    constexpr std::array<std::pair<int, double>, 12> kMeasured = {{{0, 15.6},
                                                                   {2, 15.3},
                                                                   {4, 16.8},
                                                                   {6, 16.1},
                                                                   {8, 21.3},
                                                                   {10, 28.6},
                                                                   {12, 34.5},
                                                                   {14, 36.8},
                                                                   {16, 34.3},
                                                                   {18, 29.6},
                                                                   {20, 23.1},
                                                                   {22, 16.8}}};
    double sum = 0.0;
    double worst = 0.0;
    for (const auto& [h, measured] : kMeasured) {
        const double e = t[static_cast<std::size_t>(h)] - measured;
        std::printf("grass %02d: model %.1f measured %.1f (%+.1f)\n", h,
                    t[static_cast<std::size_t>(h)], measured, e);
        sum += std::abs(e);
        worst = std::max(worst, std::abs(e));
    }
    const double mean = sum / static_cast<double>(kMeasured.size());
    std::printf("grass: mean error %.1f K, worst %.1f K\n", mean, worst);
    EXPECT_LT(mean, 3.0);    // D-062 records the run's
    EXPECT_LT(worst, 6.0);   // and its worst
    EXPECT_GT(t[14], 34.0);  // warmer than the air by day
    EXPECT_LT(t[2], 17.0);   // cooler than it by night
}

// Asphalt against Li et al. 2013 (ERL 8 015023, figure 7): impermeable
// asphalt B1 (albedo 0.09) at Davis, California, 9 July 2012: about 21 C at
// 05-06 h and 64-65 C at 14-15 h (read off the figure), the air 13 to 35 C.
// Neither wind nor humidity is given: FAO-56's 2 m/s, and 45%.
TEST(Thermal, AsphaltFollowsAMeasuredSummerDay) {
    Day d{38.54, -121.74, 16.0, 2012, 7, 9, -7.0, {}};
    d.weather.air_range_k = 22.0;
    d.weather.air_mean_c = 35.0 - 22.0 * 0.53625;
    d.weather.relative_humidity_pct = 45.0;
    const auto t = sunlit_c(d, ThermalClass::asphalt);
    // By index (MSVC's array iterators aren't pointers).
    std::size_t hot_h = 0;
    std::size_t cool_h = 0;
    for (std::size_t h = 1; h < t.size(); ++h) {
        hot_h = t[h] > t[hot_h] ? h : hot_h;
        cool_h = t[h] < t[cool_h] ? h : cool_h;
    }
    const double hottest = t[hot_h];
    const double coolest = t[cool_h];
    std::printf(
        "asphalt: hottest %.1f at %02zu (measured 64.5 at 14-15), coolest %.1f (measured 21)\n",
        hottest, hot_h, coolest);
    EXPECT_GE(hot_h, 13U);
    EXPECT_LE(hot_h, 16U);
    // The model runs cool: D-062 records by how much.
    EXPECT_NEAR(hottest, 64.5, 8.0);
    EXPECT_NEAR(coolest, 21.0, 5.0);
    EXPECT_GT(hottest, 35.0 + 15.0);  // far over the air in the sun
}

// Pavement holds the day's heat into the night; grass is the coolest.
// (Before dawn asphalt and concrete hold the day's heat over grass, and
// grass is under the air; the night's surfaces are the sunlit day's,
// nothing to add for a shadow.)
TEST(Thermal, BeforeDawnPavementIsOverGrassAndShadowsChangeNothing) {
    ThermalModel model;
    ThermalWeather w;
    w.air_mean_c = 25.0;
    const DVec3 eye = geodetic_to_ecef({34.6372, -86.7751, 200.0});
    const ThermalScene& s = model.update(julian_date(2026, 6, 21, 9.0 * 3600.0), eye, w);  // ~3 am
    const auto at = [&](ThermalClass c) { return s.shade_k[static_cast<std::size_t>(c)]; };
    EXPECT_GT(at(ThermalClass::asphalt), at(ThermalClass::vegetation) + 1.0F);
    EXPECT_GT(at(ThermalClass::concrete), at(ThermalClass::vegetation));
    EXPECT_LT(at(ThermalClass::vegetation), 0.0F);  // under the air: a clear sky
    EXPECT_EQ(s.sun_height, 0.0);
    for (const ThermalClass c :
         {ThermalClass::asphalt, ThermalClass::concrete, ThermalClass::soil}) {
        EXPECT_EQ(s.sun_k[static_cast<std::size_t>(c)], 0.0F) << static_cast<int>(c);
    }
}

// A shadow falling on sunlit pavement: its skin cools toward what its heat
// below and the sky give, well under the sunlit surface but over the air.
TEST(Thermal, AFreshShadowOnPavementKeepsItsHeatBelow) {
    ThermalModel model;
    const DVec3 eye = geodetic_to_ecef({34.6372, -86.7751, 200.0});
    const ThermalScene& s =
        model.update(julian_date(2026, 6, 21, 19.0 * 3600.0), eye, ThermalWeather{});  // ~2 pm
    const auto i = static_cast<std::size_t>(ThermalClass::asphalt);
    EXPECT_GT(s.sun_k[i], 5.0F);
    EXPECT_GT(s.shade_k[i], 2.0F);
}

// Calm or cold air: grass's balance has one root, found (no runaway, as
// substitution had).
TEST(Thermal, GrassStaysSaneInCalmAndCold) {
    const DVec3 eye = geodetic_to_ecef({34.6372, -86.7751, 200.0});
    for (const double mean : {-5.0, 0.0, 15.0, 30.0}) {
        for (const double wind : {0.0, 0.5, 2.0, 10.0}) {
            for (const double hour : {3.0, 18.0}) {
                ThermalWeather w;
                w.air_mean_c = mean;
                w.wind_mps = wind;
                ThermalModel model;
                const ThermalScene& s =
                    model.update(julian_date(2026, 6, 21, hour * 3600.0), eye, w);
                const auto i = static_cast<std::size_t>(ThermalClass::vegetation);
                const auto sunlit = static_cast<double>(s.shade_k[i] + s.sun_k[i]);
                // Inside the solver's bracket (-80, +120), not at its edge: a
                // root found. (Calm noon sun reaches +61 K: D-062's limit,
                // no free convection in FAO-56's r_a.)
                EXPECT_GT(sunlit, -70.0) << mean << " C, " << wind << " m/s, " << hour;
                EXPECT_LT(sunlit, 100.0) << mean << " C, " << wind << " m/s, " << hour;
                EXPECT_GE(s.sun_k[i], 0.0F);  // the sun only warms it
            }
        }
    }
}

// A paler surface is cooler in the sun.
TEST(Thermal, PalerIsCoolerInTheSun) {
    ThermalModel model;
    const DVec3 eye = geodetic_to_ecef({34.6372, -86.7751, 200.0});
    const ThermalScene& s =
        model.update(julian_date(2026, 6, 21, 19.0 * 3600.0), eye, ThermalWeather{});  // ~2 pm
    for (const ThermalClass c : {ThermalClass::asphalt, ThermalClass::concrete, ThermalClass::soil,
                                 ThermalClass::building}) {
        EXPECT_LT(s.per_albedo_k[static_cast<std::size_t>(c)], -5.0F) << static_cast<int>(c);
    }
}

// Advanced an hour as time runs, or made afresh there: the same (the three
// days' start forgotten, the steps the same).
TEST(Thermal, RunningOnMatchesStartingAfresh) {
    const DVec3 eye = geodetic_to_ecef({34.6372, -86.7751, 200.0});
    const double jd0 = julian_date(2026, 6, 21, 18.0 * 3600.0);
    ThermalModel running;
    for (int m = 0; m <= 60; m += 5) {
        (void)running.update(jd0 + m / 1440.0, eye, ThermalWeather{});
    }
    ThermalModel fresh;
    const ThermalScene& a = running.update(jd0 + 1.0 / 24.0, eye, ThermalWeather{});
    const ThermalScene& b = fresh.update(jd0 + 1.0 / 24.0, eye, ThermalWeather{});
    for (std::size_t c = 0; c < kThermalClasses; ++c) {
        EXPECT_NEAR(a.shade_k[c], b.shade_k[c], 0.3F) << c;
        EXPECT_NEAR(a.sun_k[c], b.sun_k[c], 0.3F) << c;
    }
}

// The clear sky's sun against the measured: USCRN Manhattan 25 June 2023,
// 12-13 h local standard time, 911 W/m2. FAO-56's clear-sky model is an
// upper bound (any haze or cloud lowers it): within 15% over.
TEST(Thermal, TheClearSkySunIsNearTheMeasured) {
    ThermalWeather w;
    w.air_mean_c = 30.0 - 13.0 * 0.53625;
    w.air_range_k = 13.0;
    w.relative_humidity_pct = 50.0;
    const ThermalForcing f =
        thermal_forcing(julian_date(2023, 6, 25, 18.5 * 3600.0), 39.10, -96.61, 324.0, w);
    const double total = f.direct_wm2 + f.diffuse_wm2;
    std::printf("clear-sky sun %.0f W/m2 (measured 911)\n", total);
    EXPECT_GT(total, 911.0);
    EXPECT_LT(total, 911.0 * 1.15);
}

// The extinction at its sources' own points: haze's ratio from Shettle and
// Fenn, fog's from Williams, and the continuum against Roberts, Selby and
// Biberman's stated range (D-062).
TEST(Thermal, ExtinctionFollowsItsSources) {
    ThermalWeather w;
    w.visibility_m = 23000.0;
    const double dry = infrared_extinction_per_m(w, 296.0, 0.0, 101.3);
    EXPECT_NEAR(dry, 1.299e-2 / 1.632e-1 * std::log(20.0) / 23000.0, 1e-12);
    w.visibility_m = 450.0;
    EXPECT_NEAR(infrared_extinction_per_m(w, 296.0, 0.0, 101.3), 2.7e-3, 1e-9);
    w.visibility_m = 130.0;
    EXPECT_NEAR(infrared_extinction_per_m(w, 296.0, 0.0, 101.3), 33e-3, 1e-6);
    // The continuum: [RSB76] gives water vapour's extinction over 7.9-11.3 um
    // as 0.1 to 0.4 per km for 4 to 14 torr (lines included; the model takes
    // the continuum alone, at 10 um): at 14 torr, inside it.
    w.visibility_m = 1e7;
    const double continuum = infrared_extinction_per_m(w, 296.0, 14.0 / 760.0 * 101.325, 101.3) -
                             infrared_extinction_per_m(w, 296.0, 0.0, 101.3);
    std::printf("continuum at 14 torr: %.3f per km\n", continuum * 1000.0);
    EXPECT_GT(continuum * 1000.0, 0.1);
    EXPECT_LT(continuum * 1000.0, 0.4);
}

// Every land class inside the automatic setting, in shade and in the sun.
TEST(Thermal, TheAutomaticSettingSpansTheLand) {
    const DVec3 eye = geodetic_to_ecef({34.6372, -86.7751, 200.0});
    for (const double h : {9.0, 14.0, 20.0, 1.0}) {
        ThermalModel model;
        const ThermalScene& s = model.update(julian_date(2026, 6, 21, h * 3600.0), eye, {});
        const double lo = s.level_k - 0.5 * s.span_k;
        const double hi = s.level_k + 0.5 * s.span_k;
        for (const ThermalClass c :
             {ThermalClass::vegetation, ThermalClass::soil, ThermalClass::asphalt,
              ThermalClass::concrete, ThermalClass::building}) {
            const auto i = static_cast<std::size_t>(c);
            EXPECT_GE(static_cast<double>(s.shade_k[i]), lo) << static_cast<int>(c) << " at " << h;
            EXPECT_LE(static_cast<double>(s.shade_k[i] + s.sun_k[i]), hi + 1e-6);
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
