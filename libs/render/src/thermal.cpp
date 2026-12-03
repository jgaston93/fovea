#include "fovea/render/thermal.hpp"

#include <algorithm>
#include <cmath>
#include <numbers>

#include "fovea/core/celestial.hpp"
#include "fovea/core/geodesy.hpp"

// Every constant here is from a source D-062 cites (its short name in
// brackets), or named an assumption there. Nothing is set by eye.

namespace fovea {
namespace {

constexpr double kSigma = 5.670e-8;  // Stefan-Boltzmann, W/(m2 K4) [Li13, fig. 9]
constexpr double kKelvin = 273.15;
constexpr double kDayS = 86400.0;

// A conducting class: its solar albedo, thermal emissivity, conductivity
// (W/(m K)) and volumetric heat capacity (J/(m3 K)).
struct Conductor {
    double albedo;
    double emissivity;
    double conductivity;
    double heat_capacity;
};
// Asphalt: albedo 0.09 [Li13, p. 7: B1]; emissivity 0.957, the mean of
// ECOSTRESS's paving asphalts 0095, 0096, 0674 and asphaltic concrete 0425
// over 8-14 um [ECO]; 0.67 Btu/(ft h F) = 1.16 W/(m K), 149.9 lb/ft3 = 2401
// kg/m3 and 0.23 Btu/(lb F) = 963 J/(kg K) [FHWA15, table 7].
constexpr Conductor kAsphalt{0.09, 0.957, 1.16, 2401.0 * 963.0};
// Concrete: albedo 0.24, the mean of [Li13]'s 0.18, 0.26, 0.29; emissivity
// 0.944, the mean of ECOSTRESS's paving and construction concretes 0092,
// 0397, 0424, 0598 [ECO]; 1.25 Btu/(ft h F) = 2.16 W/(m K) [FHWA15, table
// 7; EICM97 p. 46 gives 0.81-1.16, D-062]; 150 lb/ft3 = 2403 kg/m3
// [EICM97 p. 47]; 0.225 Btu/(lb F) = 942 J/(kg K), the middle of 0.21-0.24
// [EICM97 table 15].
constexpr Conductor kConcrete{0.24, 0.944, 2.16, 2403.0 * 942.0};
// Bare soil, moist: albedo 0.21, the middle of absorptivity 0.70-0.88
// for sandy soil [EICM97 table 8]; emissivity 0.957, the mean of the 42
// ECOSTRESS soil spectra described as loam (0.918-0.979) [ECO]; heat capacity 2.1 MJ/(m3 K)
// [FAO56 eq. 43]; conductivity 1.15 W/(m K), read off [EICM97 fig. 14]
// saturated at 45-50% porosity (1.0-1.3: uncertain, D-062).
constexpr Conductor kSoil{0.21, 0.957, 1.15, 2.1e6};
// Grass: albedo 0.23 [FAO56 ch. 3]; emissivity 0.976, the mean of
// ECOSTRESS's five green grass spectra (rye sod, Avena, Bromus) [ECO];
// FAO-56's reference surface for its evaporation.
constexpr double kGrassAlbedo = 0.23;
constexpr double kGrassEmissivity = 0.976;
// Roofs: traditional roofing 5-15% reflective, so 0.10 [EPA08 p. 2];
// emittance 0.92 [EPA08 fig. 5]. Held as a thin insulated sheet, storing
// and conducting nothing (an assumption, D-062).
constexpr double kRoofAlbedo = 0.10;
constexpr double kRoofEmissivity = 0.92;
constexpr double kAlbedoStep = 0.05;  // for per_albedo_k

constexpr std::array<Conductor, 3> kStoredClasses = {kAsphalt, kConcrete, kSoil};
constexpr std::array<ThermalClass, 3> kStoredIds = {ThermalClass::asphalt, ThermalClass::concrete,
                                                    ThermalClass::soil};

// The day's air at 2 m [EP96, WeatherManager.cc line 6388]: the fraction of
// the range below the day's high, hour by hour (hour 1 ends at 01:00);
// low near 05:00, high near 15:00. Taken here by local solar time.
constexpr std::array<double, 24> kAirProfile = {0.88, 0.92, 0.95, 0.98, 1.00, 0.98, 0.91, 0.74,
                                                0.55, 0.38, 0.23, 0.13, 0.05, 0.00, 0.00, 0.06,
                                                0.14, 0.24, 0.39, 0.50, 0.59, 0.68, 0.75, 0.82};

double profile_mean() {
    double s = 0.0;
    for (const double v : kAirProfile) {
        s += v;
    }
    return s / static_cast<double>(kAirProfile.size());
}

double air_c(double solar_h, const ThermalWeather& w) {
    // Hour i's value at the end of hour i + 1, linearly between.
    const double at = std::fmod(solar_h - 1.0 + 48.0, 24.0);
    const auto i = static_cast<std::size_t>(std::floor(at));
    const double f = at - std::floor(at);
    const double m = kAirProfile[i % 24] * (1.0 - f) + kAirProfile[(i + 1) % 24] * f;
    const double high = w.air_mean_c + w.air_range_k * profile_mean();
    return high - w.air_range_k * m;
}

// Saturation vapour pressure, kPa [FAO56 eq. 11].
double saturation_kpa(double t_c) {
    return 0.6108 * std::exp(17.27 * t_c / (t_c + 237.3));
}

// The local level frame's up at a place.
DVec3 up_at(double lat_deg, double lon_deg) {
    return ned_to_ecef(lat_deg, lon_deg) * DVec3(0.0, 0.0, -1.0);
}

// The surface's steady temperature with no storage (a roof): absorbed sun
// and sky, less its emission and convection, balanced by Newton's method.
double steady_surface_k(double absorbed_sun, double emissivity, const ThermalForcing& f, double h) {
    double t = f.air_k;
    for (int k = 0; k < 20; ++k) {
        const double q = absorbed_sun + emissivity * f.sky_wm2 -
                         emissivity * kSigma * t * t * t * t - h * (t - f.air_k);
        const double dq = -4.0 * emissivity * kSigma * t * t * t - h;
        t -= q / dq;
    }
    return t;
}

// Grass [FAO56 ch. 2-4]: Penman-Monteith's hourly evaporation (eq. 53)
// from its net radiation (its albedo, the sky's long-wave, its own
// emission) less the soil's share (eq. 45-46: 0.1 of it by day, 0.5 by
// night), the rest heating the air through r_a = 208 / u2 (Box 4): its
// surface's temperature, iterated with its emission.
double grass_k(double sun_wm2, const ThermalForcing& f, const ThermalWeather& w) {
    // FAO-56's floor on the wind at 2 m: 0.5 m/s [FAO56 ch. 3].
    const double u2 = std::max(w.wind_mps, 0.5);
    const double t_c = f.air_k - kKelvin;
    const double es = saturation_kpa(t_c);
    const double delta = 4098.0 * es / ((t_c + 237.3) * (t_c + 237.3));  // eq. 13
    const double gamma = 0.665e-3 * f.pressure_kpa;                      // eq. 8
    // kg/m3: Annex 3 eq. 3-5 with eq. 3-7's virtual temperature, 1.01 T.
    const double rho = f.pressure_kpa / (1.01 * f.air_k * 0.287);
    const double cp = 1013.0;  // J/(kg K), eq. 8's
    const double ra = 208.0 / u2;
    // The surface's balance: what its emission leaves of the net radiation,
    // less the soil's and the evaporation's, heats the air as rho cp (Ts -
    // Ta) / ra. It falls as Ts rises, so its root is found by bisection
    // (substitution diverges in calm, cold air).
    const auto excess = [&](double ts) {
        const double rn = (1.0 - kGrassAlbedo) * sun_wm2 +
                          kGrassEmissivity * (f.sky_wm2 - kSigma * ts * ts * ts * ts);
        const double g = rn * (sun_wm2 > 0.0 ? 0.1 : 0.5);
        const double rn_mj = (rn - g) * 3600e-6;  // MJ/(m2 h)
        const double et_mm =
            (0.408 * delta * rn_mj + gamma * 37.0 / (t_c + 273.0) * u2 * (es - f.vapour_kpa)) /
            (delta + gamma * (1.0 + 0.34 * u2));
        // Dew (a negative evaporation) left out: an assumption (D-062).
        const double latent = std::max(et_mm, 0.0) * 2.45e6 / 3600.0;  // W/m2, lambda 2.45 MJ/kg
        return (rn - g - latent) - rho * cp * (ts - f.air_k) / ra;
    };
    double lo = f.air_k - 80.0;
    double hi = f.air_k + 120.0;
    for (int k = 0; k < 60; ++k) {
        const double mid = 0.5 * (lo + hi);
        (excess(mid) > 0.0 ? lo : hi) = mid;
    }
    return 0.5 * (lo + hi);
}

// The surface over a stored profile, its layer below at `below_k`, settled
// under `sun` (W/m2): the quick response of a pavement's skin to a shadow
// falling on it, its heat below as the sun left it (D-062).
double settled_surface_k(const Conductor& m, double sun, const ThermalForcing& f, double h,
                         double below_k) {
    constexpr double dx = 1.0 / ThermalModel::kLayers;
    double t = below_k;
    for (int k = 0; k < 30; ++k) {
        const double q = (1.0 - m.albedo) * sun + m.emissivity * f.sky_wm2 -
                         m.emissivity * kSigma * t * t * t * t - h * (t - f.air_k) -
                         m.conductivity * (t - below_k) / dx;
        const double dq = -4.0 * m.emissivity * kSigma * t * t * t - h - m.conductivity / dx;
        t -= q / dq;
    }
    return t;
}

// One step of a stored class's profile under `sun` (W/m2 on the surface):
// the surface half-layer's balance, conduction below, the bottom held at
// the day's mean air (an assumption, D-062).
void step_profile(std::array<double, ThermalModel::kLayers>& t, const Conductor& m, double sun,
                  const ThermalForcing& f, double h, double bottom_k, double dt) {
    constexpr double dx = 1.0 / ThermalModel::kLayers;
    std::array<double, ThermalModel::kLayers> next = t;
    const double s4 = t[0] * t[0] * t[0] * t[0];
    const double q = (1.0 - m.albedo) * sun + m.emissivity * f.sky_wm2 -
                     m.emissivity * kSigma * s4 - h * (t[0] - f.air_k);
    next[0] = t[0] + dt / (m.heat_capacity * dx * 0.5) * (q - m.conductivity * (t[0] - t[1]) / dx);
    const double a = m.conductivity / m.heat_capacity * dt / (dx * dx);
    for (int i = 1; i < ThermalModel::kLayers - 1; ++i) {
        const auto u = static_cast<std::size_t>(i);
        next[u] = t[u] + a * (t[u - 1] - 2.0 * t[u] + t[u + 1]);
    }
    next[ThermalModel::kLayers - 1] = bottom_k;
    t = next;
}

double convection(const ThermalWeather& w) {
    return 6.1 + 3.7 * w.wind_mps;  // W/(m2 K) [Li13, fig. 9]
}

}  // namespace

ThermalForcing thermal_forcing(double julian_date_utc, double lat_deg, double lon_deg, double alt_m,
                               const ThermalWeather& weather) noexcept {
    const double jd = julian_date_utc;
    const ThermalWeather& w = weather;
    ThermalForcing f;
    const double utc_h = std::fmod(jd + 0.5, 1.0) * 24.0;
    const double solar_h = std::fmod(utc_h + lon_deg / 15.0 + 48.0, 24.0);
    f.air_k = air_c(solar_h, w) + kKelvin;
    // Pressure from the height [FAO56 eq. 7]; the air's vapour from its mean
    // humidity over the day's high and low [FAO56 eq. 19].
    f.pressure_kpa = 101.3 * std::pow((293.0 - 0.0065 * std::max(alt_m, 0.0)) / 293.0, 5.26);
    // (The model takes the ground at sea level, alt_m 0: it has no terrain
    // height, and the eye's isn't the ground's. D-062.)
    const double high = w.air_mean_c + w.air_range_k * profile_mean();
    const double low = high - w.air_range_k;
    f.vapour_kpa =
        w.relative_humidity_pct / 100.0 * 0.5 * (saturation_kpa(high) + saturation_kpa(low));
    // The sun on level ground under a clear sky [FAO56 Annex 3 eq. 3-17 to
    // 3-20, Kt = 1 for clean air]: the extraterrestrial's (Gsc 0.0820
    // MJ/(m2 min) = 1366.7 W/m2, its distance factor eq. 23) at the sun's
    // height, its beam KB and diffuse KD.
    const double sin_el = glm::dot(sun_towards(jd), up_at(lat_deg, lon_deg));
    f.sun_height = std::max(sin_el, 0.0);
    if (sin_el > 0.01) {
        const double doy = std::fmod(jd - 2451544.5, 365.25) + 1.0;
        const double dr = 1.0 + 0.033 * std::cos(2.0 * std::numbers::pi * doy / 365.0);
        const double ra = 1366.7 * dr * sin_el;
        const double water = 0.14 * f.vapour_kpa * f.pressure_kpa + 2.1;
        const double kb = 0.98 * std::exp(-0.00146 * f.pressure_kpa / sin_el -
                                          0.091 * std::pow(water / sin_el, 0.25));
        const double kd = kb >= 0.15 ? 0.35 - 0.33 * kb : 0.18 + 0.82 * kb;
        f.direct_wm2 = kb * ra;
        f.diffuse_wm2 = kd * ra;
    }
    // The clear sky's long-wave [Brutsaert, as MS23 quote it]:
    // emissivity 1.24 (ea / Ta)^(1/7), ea in hPa.
    const double sky_e = 1.24 * std::pow(f.vapour_kpa * 10.0 / f.air_k, 1.0 / 7.0);
    f.sky_wm2 = sky_e * kSigma * std::pow(f.air_k, 4.0);
    return f;
}

double infrared_extinction_per_m(const ThermalWeather& w, double air_k, double vapour_kpa,
                                 double pressure_kpa) noexcept {
    // Haze: Shettle and Fenn's rural aerosol at 70% humidity, its
    // extinction at 10.591 um over 0.55 um's, 1.299e-2 / 1.632e-1 [SF79
    // table 14], of the visible extinction (ln 20 / V, D-048). Fog:
    // [WIL93]'s 8-12 um band extinctions, 2.7 per km at 450 m and 33 at
    // 130 m, log-linearly with the visibility, and between 450 m and 2 km
    // log-linearly from fog's to haze's.
    const double v = std::max(w.visibility_m, 10.0);
    const auto haze = [](double vis) { return 1.299e-2 / 1.632e-1 * std::log(20.0) / vis; };
    double aerosol = 0.0;
    if (v >= 2000.0) {
        aerosol = haze(v);
    } else if (v >= 450.0) {
        const double f = std::log(v / 450.0) / std::log(2000.0 / 450.0);
        aerosol = std::exp(std::log(2.7e-3) * (1.0 - f) + std::log(haze(2000.0)) * f);
    } else {
        const double slope = std::log(33.0 / 2.7) / std::log(130.0 / 450.0);
        aerosol = 2.7e-3 * std::pow(v / 450.0, slope);
    }
    // Water vapour's continuum at 10 um [RSB76 eq. 3-5]: C(nu, T) w P_H2O,
    // C0 = a + b e^(-beta nu) at nu = 1000 per cm, T0 1800 K; gamma (the
    // foreign broadening) 0, at most 0.002 by its p. 9.
    const double c0 = 1.25e-22 + 1.67e-19 * std::exp(-7.87e-3 * 1000.0);
    const double c = c0 * std::exp(1800.0 * (1.0 / air_k - 1.0 / 296.0));
    const double p_h2o_atm = vapour_kpa / 101.325;
    const double molecules_cm3 = p_h2o_atm * 101325.0 / (1.380649e-23 * air_k) * 1e-6;
    const double continuum = c * molecules_cm3 * p_h2o_atm * 100.0;  // per cm to per m
    (void)pressure_kpa;
    return aerosol + continuum;
}

void ThermalModel::advance(double jd) noexcept {
    const double bottom = weather_.air_mean_c + kKelvin;
    const double h = convection(weather_);
    const double dt_days = kStepS / kDayS;
    while (at_jd_ + dt_days <= jd) {
        const ThermalForcing f =
            thermal_forcing(at_jd_ + 0.5 * dt_days, lat_deg_, lon_deg_, alt_m_, weather_);
        for (std::size_t c = 0; c < kStored; ++c) {
            const Conductor& m = kStoredClasses[c];
            Conductor raised = m;
            raised.albedo += kAlbedoStep;
            auto& sunlit = profiles_[c * kVariants];
            auto& paler = profiles_[c * kVariants + 1];
            step_profile(sunlit, m, f.direct_wm2 + f.diffuse_wm2, f, h, bottom, kStepS);
            step_profile(paler, raised, f.direct_wm2 + f.diffuse_wm2, f, h, bottom, kStepS);
        }
        at_jd_ += dt_days;
    }
}

void ThermalModel::read_out(double jd) noexcept {
    const ThermalForcing f = thermal_forcing(jd, lat_deg_, lon_deg_, alt_m_, weather_);
    ThermalScene& s = scene_;
    s = ThermalScene{};
    s.air_k = f.air_k;
    s.sun_height = f.sun_height;
    s.sky_k = std::pow(f.sky_wm2 / kSigma, 0.25);
    s.extinction_per_m = infrared_extinction_per_m(weather_, f.air_k, f.vapour_kpa, f.pressure_kpa);
    const auto put = [&](ThermalClass c, double shade_k, double sun_k, double paler_k,
                         double albedo) {
        const auto i = static_cast<std::size_t>(c);
        s.shade_k[i] = static_cast<float>(shade_k - f.air_k);
        s.sun_k[i] = static_cast<float>(sun_k - shade_k);
        s.per_albedo_k[i] = static_cast<float>((paler_k - sun_k) / kAlbedoStep);
        s.albedo[i] = static_cast<float>(albedo);
    };
    // A stored class: the sun's history in its profile; out of the sun now,
    // its skin settled over that history (D-062): at night, the same.
    const double hc = convection(weather_);
    for (std::size_t c = 0; c < kStored; ++c) {
        const std::size_t base = c * kVariants;
        const auto& sunlit = profiles_[base];
        const double shaded =
            f.direct_wm2 > 0.0
                ? settled_surface_k(kStoredClasses[c], f.diffuse_wm2, f, hc, sunlit[1])
                : sunlit[0];
        put(kStoredIds[c], shaded, sunlit[0], profiles_[base + 1][0], kStoredClasses[c].albedo);
    }
    const double sun = f.direct_wm2 + f.diffuse_wm2;
    // Grass; its albedo is FAO-56's, held (no per-albedo response).
    {
        const double sunlit = grass_k(sun, f, weather_);
        put(ThermalClass::vegetation, grass_k(f.diffuse_wm2, f, weather_), sunlit, sunlit,
            kGrassAlbedo);
    }
    const double h = hc;
    put(ThermalClass::building,
        steady_surface_k((1.0 - kRoofAlbedo) * f.diffuse_wm2, kRoofEmissivity, f, h),
        steady_surface_k((1.0 - kRoofAlbedo) * sun, kRoofEmissivity, f, h),
        steady_surface_k((1.0 - kRoofAlbedo - kAlbedoStep) * sun, kRoofEmissivity, f, h),
        kRoofAlbedo);
    // The sensor's automatic setting: the land's classes, from the coolest
    // in shade to the warmest in the sun, widened a fifth.
    double coolest = 1e9;
    double hottest = -1e9;
    for (const ThermalClass c :
         {ThermalClass::vegetation, ThermalClass::soil, ThermalClass::asphalt,
          ThermalClass::concrete, ThermalClass::building}) {
        const auto i = static_cast<std::size_t>(c);
        coolest = std::min(coolest, static_cast<double>(s.shade_k[i]));
        hottest = std::max(hottest, static_cast<double>(s.shade_k[i] + s.sun_k[i]));
    }
    s.level_k = 0.5 * (hottest + coolest);
    s.span_k = std::max(1.2 * (hottest - coolest), 3.0);
}

const ThermalScene& ThermalModel::update(double julian_date_utc, const DVec3& eye_ecef,
                                         const ThermalWeather& weather) noexcept {
    const double jd = julian_date_utc;
    const Geodetic g = ecef_to_geodetic(eye_ecef);
    // Made afresh: none yet, time gone back or jumped over six hours, the
    // place moved a tenth of a degree, or the ground's weather changed (the
    // visibility only changes the path, read out each time).
    ThermalWeather ground = weather;
    ground.visibility_m = weather_.visibility_m;
    const bool fresh = at_jd_ == 0.0 || jd < at_jd_ || jd - at_jd_ > 0.25 ||
                       std::abs(g.lat_deg - lat_deg_) > 0.1 ||
                       std::abs(g.lon_deg - lon_deg_) > 0.1 || !(ground == weather_);
    weather_.visibility_m = weather.visibility_m;
    if (fresh) {
        lat_deg_ = g.lat_deg;
        lon_deg_ = g.lon_deg;
        alt_m_ = 0.0;  // the ground at sea level (D-062)
        weather_ = weather;
        for (auto& p : profiles_) {
            p.fill(weather.air_mean_c + kKelvin);
        }
        // Three days of the same weather: the start's profile mostly
        // forgotten (D-062: within half a kelvin of a month's).
        at_jd_ = jd - 3.0;
    }
    advance(jd);
    read_out(jd);
    return scene_;
}

}  // namespace fovea
