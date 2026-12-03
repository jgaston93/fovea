#pragma once

// Infrared views' temperatures (D-061): what each class of surface, the sky
// and the air show a long-wave infrared camera, from the date, the time, the
// place and the weather. CPU only, a few dozen ephemeris evaluations a call.
//
// The model is generic and deliberately simple, its constants set by eye, not
// measured (D-061 says which and why): each class sits at the air's
// temperature, plus the heat it keeps from the last hours of sun (a lagged
// average of the sun's height, its own time constant), less what it loses to
// a clear sky, plus what the sun on it adds now (in the shaders: by how much
// it absorbs and how squarely the sun strikes it, outside shadows).

#include <array>
#include <cstddef>
#include <cstdint>

#include "fovea/core/math.hpp"

namespace fovea {

// The surface classes (D-061), in the shaders' order (frame.slang).
enum class ThermalClass : std::uint8_t { vegetation, soil, asphalt, concrete, water, building };
inline constexpr std::size_t kThermalClasses = 8;  // room for two more, a float4 pair

struct ThermalScene {
    double air_k = 288.15;  // the air at the ground now (the day's mean, swinging with the sun)
    // Each class's temperature over the air's, in kelvin: out of the sun now
    // (`base`), and what full sun on a black surface facing it adds (`sun`).
    std::array<float, kThermalClasses> base_k{};
    std::array<float, kThermalClasses> sun_k{};
    double sun_height = 0.0;        // the sine of the sun's elevation now (0 below the horizon)
    double sky_drop_k = 30.0;       // the sky overhead below the air (clear sky is cold)
    double extinction_per_m = 0.0;  // through the air: the infrared's, from the visibility
    // The sensor's automatic setting, over the air's temperature: the
    // middle grey and black to white (D-061, from the scene's own range).
    double level_k = 0.0;
    double span_k = 10.0;
};

// The scene at `julian_date_utc` for an eye at `eye_ecef`, the day's mean air
// temperature `air_mean_c` and the visibility (metres).
ThermalScene thermal_scene(double julian_date_utc, const DVec3& eye_ecef, double air_mean_c,
                           double visibility_m) noexcept;

}  // namespace fovea
