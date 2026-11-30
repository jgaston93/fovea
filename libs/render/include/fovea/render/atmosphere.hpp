#pragma once

// The atmosphere the sky is drawn through (milestone 6, D-030): Hillaire's
// model of the Earth's, with its usual values (his 2020 paper's, after
// Bruneton). The shaders' copy is shaders/include/atmosphere.slang; the
// tests check the GPU's tables against a CPU integral of the same model.

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <vector>

namespace fovea {

struct Atmosphere {
    double bottom_radius_km = 6371.0;  // the WGS-84 mean radius; the eye's height is added
    double top_radius_km = 6471.0;
    std::array<double, 3> rayleigh_scattering{5.802e-3, 13.558e-3, 33.1e-3};  // per km
    double rayleigh_scale_height_km = 8.0;
    double mie_scattering = 3.996e-3;  // per km
    double mie_extinction = 4.440e-3;
    double mie_scale_height_km = 1.2;
    double mie_g = 0.8;
    // Haze (D-060): the aerosols a visibility below the clear day's adds,
    // per km at the ground, by channel; none by default.
    std::array<double, 3> haze_scattering{0.0, 0.0, 0.0};
    std::array<double, 3> haze_extinction{0.0, 0.0, 0.0};
    double haze_scale_height_km = 2.0;
    double haze_g = 0.6;
    std::array<double, 3> ozone_absorption{0.650e-3, 1.881e-3, 0.085e-3};  // per km, at the peak
    double ozone_centre_km = 25.0;
    double ozone_half_width_km = 15.0;
    std::array<double, 3> ground_albedo{0.3, 0.3, 0.3};
    // The sun's illuminance at the top of the atmosphere, in the renderer's
    // light units. Only ratios show (exposure follows the light, D-031);
    // the scale keeps the tables' half floats away from both their ends.
    // Lights of fixed brightness assume it (10 lux a unit): the airglow
    // (frame.slang) and models' emission (models.cpp, kNitsPerUnit).
    std::array<double, 3> sun_illuminance{10000.0, 10000.0, 10000.0};
    double sun_angular_radius_deg = 0.267;
};

// The extinction coefficient times the meteorological optical range, the
// WMO's measure of visibility (D-048): MOR = ln(1/0.05) / extinction (WMO
// Guide to Instruments, Volume I, chapter 9, equation 9.6), where a black
// object's contrast against the horizon falls to 0.05 (equations 9.9 and
// 9.10). Not the 0.02 (3.912) Koschmieder proposed in 1924; the guide takes
// 0.05 for aeronautical needs.
inline constexpr double kExtinctionTimesVisibility = 2.995732273553991;  // ln 20

// Shettle and Fenn's rural aerosol at 70% relative humidity (D-060; their
// table 14), at the channels' wavelengths (680, 550 and 440 nm, Bruneton's),
// interpolated log-log between the table's 0.337, 0.55 and 0.694 µm: the
// extinction relative to 550 nm's, and the single-scattering albedo. Its
// asymmetry parameter at 550 nm, 0.664, is a Cornette-Shanks g of 0.60.
inline constexpr std::array<double, 3> kHazeRelativeExtinction{0.772, 1.0, 1.239};
inline constexpr std::array<double, 3> kHazeAlbedo{0.939, 0.946, 0.949};
inline constexpr double kHazeG = 0.60;
// The haze's scale height, fitted to the rural boundary layer as
// libRadtran 2.0.6 builds it for 20 to 50 km (its profile 0.63 of the
// ground's at 1 km, 0.39 at 2; its column 1.9 to 2.1 km times the ground's).
inline constexpr double kHazeScaleHeightKm = 2.0;

// The atmosphere with the aerosols set for a visibility (D-030, D-048,
// D-060): extinction ln(20) / V for the meteorological optical range V,
// taken in green light at sea level, the Rayleigh part included. Up to the
// clear day's aerosols (Bruneton's, about 166 km), it is theirs, thinned:
// grey, albedo 0.9, scale height 1.2 km, g 0.8. Beyond them, the rest is
// haze: Shettle and Fenn's rural aerosol, deeper, less forward-scattering
// and redder in its light. Clearer air than Rayleigh alone allows (about
// 220 km) leaves no aerosols. `a` is the base atmosphere (its aerosols the
// clear day's), not one already set for a visibility.
inline Atmosphere with_visibility(Atmosphere a, double visibility_m) {
    const double extinction =
        kExtinctionTimesVisibility / (std::max(visibility_m, 1.0) / 1000.0);  // per km
    const double aerosol = std::max(extinction - a.rayleigh_scattering[1], 0.0);
    const double clear = a.mie_extinction;
    const double mie = std::min(aerosol, clear);
    a.mie_extinction = mie;
    a.mie_scattering = mie * (3.996 / 4.440);
    const double haze = aerosol - mie;
    for (std::size_t k = 0; k < 3; ++k) {
        a.haze_extinction[k] = haze * kHazeRelativeExtinction[k];
        a.haze_scattering[k] = a.haze_extinction[k] * kHazeAlbedo[k];
    }
    a.haze_scale_height_km = kHazeScaleHeightKm;
    a.haze_g = kHazeG;
    return a;
}

// The tables' sizes (the shaders' kTransmittanceSize and so on).
inline constexpr std::uint32_t kTransmittanceWidth = 256;
inline constexpr std::uint32_t kTransmittanceHeight = 64;
inline constexpr std::uint32_t kMultiScatteringSize = 32;
inline constexpr std::uint32_t kSkyViewWidth = 192;
inline constexpr std::uint32_t kSkyViewHeight = 108;
inline constexpr std::uint32_t kAerialWidth = 32;  // the aerial-perspective volume, per view
inline constexpr std::uint32_t kAerialHeight = 32;
inline constexpr std::uint32_t kAerialDepth = 64;
inline constexpr double kAerialDistanceKm = 300.0;  // its far slice's far edge

// What the sky's compute passes made, read back for tests: RGBA rows, top
// first; the view's sky-view table; and its light (pre-exposure).
struct SkyReadback {
    std::vector<float> transmittance;     // kTransmittanceWidth x kTransmittanceHeight
    std::vector<float> multi_scattering;  // kMultiScatteringSize squared
    std::vector<float> sky_view;          // kSkyViewWidth x kSkyViewHeight
    std::vector<float> aerial;            // the view's volume: kAerialDepth slices, nearest first
    std::array<float, 3> sun_irradiance{};
    std::array<float, 3> sky_irradiance{};
    std::array<float, 3> moon_irradiance{};
    float exposure = 0.0F;
};

}  // namespace fovea
