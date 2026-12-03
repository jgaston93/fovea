#pragma once

// Infrared views' temperatures (D-061, D-062): what each class of surface,
// the sky and the air show a long-wave infrared camera (8 to 14 um), from
// the date, time, place and weather, by a surface energy balance with
// published properties and formulas (D-062 cites each). CPU only; no heap.
//
// Each class's level surface, sunlit and in shade, is integrated through
// the last three days of the same weather (its subsurface's heat stored and
// returned), then advanced as time runs: absorbed sunlight (FAO-56's clear
// sky), the sky's long-wave (Brutsaert), its own emission, convection to the
// air (Li et al.), conduction below (pavement and soil), and for grass the
// evaporation FAO-56's Penman-Monteith gives.

#include <array>
#include <cstddef>
#include <cstdint>

#include "fovea/core/math.hpp"

namespace fovea {

// The surface classes (D-062), in the shaders' order (frame.slang). Water
// isn't one yet: nothing finds it in the photographs, and no source read
// gave its mixing (D-062).
enum class ThermalClass : std::uint8_t { vegetation, soil, asphalt, concrete, unused, building };
inline constexpr std::size_t kThermalClasses = 8;  // the shaders' two float4s

// The weather the model is driven by: the day's air (its mean and range,
// swinging as EnergyPlus's ASHRAE profile), humidity, wind at 2 m, and the
// visibility (D-062).
struct ThermalWeather {
    double air_mean_c = 15.0;
    double air_range_k = 12.0;
    double relative_humidity_pct = 60.0;
    double wind_mps = 2.0;  // FAO-56's estimate where none is known
    double visibility_m = 50000.0;
    bool operator==(const ThermalWeather&) const = default;
};

struct ThermalScene {
    double air_k = 288.15;    // the air at 2 m now
    double sun_height = 0.0;  // the sine of the sun's elevation now (0 below the horizon)
    double sky_k = 270.0;     // the sky's effective temperature (all directions, D-062)
    // Each class, over the air, kelvin: its level surface in shade (no direct
    // sun), and what direct sun on it adds, level; and how its sunlit
    // temperature moves with its albedo (kelvin per unit), about `albedo`.
    std::array<float, kThermalClasses> shade_k{};
    std::array<float, kThermalClasses> sun_k{};
    std::array<float, kThermalClasses> per_albedo_k{};
    std::array<float, kThermalClasses> albedo{};
    double extinction_per_m = 0.0;  // through the air near the ground, 8 to 14 um
    // The sensor's automatic setting, over the air: its middle grey and
    // black to white (the land's range, as a camera's automatic gain).
    double level_k = 0.0;
    double span_k = 10.0;
};

// The model's forcing at a time: the air at 2 m (K), the clear-sky sun on
// level ground, direct and diffuse (W/m2), and the sky's long-wave (W/m2).
struct ThermalForcing {
    double air_k = 0.0;
    double sun_height = 0.0;
    double direct_wm2 = 0.0;
    double diffuse_wm2 = 0.0;
    double sky_wm2 = 0.0;
    double vapour_kpa = 0.0;  // the air's (FAO-56 equation 19, through the day)
    double pressure_kpa = 101.3;
};
ThermalForcing thermal_forcing(double julian_date_utc, double lat_deg, double lon_deg, double alt_m,
                               const ThermalWeather& weather) noexcept;

// The extinction 8 to 14 um near the ground, per metre (D-062): the haze's
// or fog's from the visibility, and the water vapour continuum's.
double infrared_extinction_per_m(const ThermalWeather& weather, double air_k, double vapour_kpa,
                                 double pressure_kpa) noexcept;

// The model, kept between frames: its subsurface profiles advance as time
// runs, and are made afresh (three days of the same weather) when the time
// jumps, the place moves or the weather changes.
class ThermalModel {
public:
    // The scene at `julian_date_utc` for an eye at `eye_ecef`.
    const ThermalScene& update(double julian_date_utc, const DVec3& eye_ecef,
                               const ThermalWeather& weather) noexcept;

    static constexpr int kLayers = 40;       // 2.5 cm each: a metre below
    static constexpr double kStepS = 150.0;  // stable for the conductors here (D-062)

private:
    // The stored classes (asphalt, concrete, soil), each sunlit, in shade,
    // and sunlit with its albedo raised (for per_albedo_k).
    static constexpr std::size_t kStored = 3;
    static constexpr std::size_t kVariants = 3;
    using Profile = std::array<double, kLayers>;  // kelvin, the surface first
    std::array<Profile, kStored * kVariants> profiles_{};
    double at_jd_ = 0.0;  // where the profiles are; 0: none yet
    double lat_deg_ = 0.0;
    double lon_deg_ = 0.0;
    double alt_m_ = 0.0;
    ThermalWeather weather_{};
    ThermalScene scene_{};

    void advance(double jd) noexcept;
    void read_out(double jd) noexcept;
};

}  // namespace fovea
