// The sky (milestone 6 step 2, D-030, D-031): the GPU's tables against a CPU
// integral of the same model, the sky's colours, the sun's disc, and the
// exposure the views share.

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <limits>
#include <memory>
#include <optional>
#include <stdexcept>
#include <vector>

#include <gtest/gtest.h>

#include "fovea/core/celestial.hpp"
#include "fovea/core/geodesy.hpp"
#include "fovea/core/scene.hpp"
#include "fovea/render/renderer.hpp"
#include "fovea/render/view.hpp"
#include "support/atmosphere_reference.hpp"

namespace fovea {
namespace {

std::unique_ptr<Renderer> make_offscreen(std::vector<OffscreenOutput> outputs) {
    RendererOptions options;
    if (std::getenv("FOVEA_REQUIRE_VALIDATION") != nullptr) {
        options.validation = Validation::required;
    }
    try {
        return Renderer::offscreen(outputs, options);
    } catch (const std::runtime_error& e) {
        if (std::getenv("FOVEA_REQUIRE_VULKAN") != nullptr) {
            ADD_FAILURE() << "no Vulkan: " << e.what();
        }
        return nullptr;
    }
}

#define FOVEA_NEED_VULKAN(renderer)                             \
    if ((renderer) == nullptr) {                                \
        GTEST_SKIP() << "no Vulkan 1.3 driver on this machine"; \
    }

// KHSV, 2 m up: the reference scene's eye there.
constexpr Geodetic kKhsv{34.6372, -86.7751, 190.0};

SceneView view_towards(double yaw_deg, double pitch_deg, std::uint32_t w, std::uint32_t h,
                       double half_fov_deg = 30.0, double eye_height_m = 2.0) {
    ReferenceScene scene;
    scene.origin = kKhsv;
    scene.eye_height_m = eye_height_m;
    ViewDesc v;
    v.pose.rotation = {yaw_deg, pitch_deg, 0.0};
    const double half_v = half_fov_deg * static_cast<double>(h) / static_cast<double>(w);
    v.projection.frustum = {-half_fov_deg, half_fov_deg, half_v, -half_v};
    return reference_scene_view(v, scene);
}

// The sun's zenith cosine, elevation and azimuth at the view's eye.
struct SunAt {
    double mu = 0.0;
    double elevation_deg = 0.0;
    double azimuth_deg = 0.0;
};
SunAt sun_at(const SceneView& v, const SkyBodies& sky) {
    const Geodetic g = ecef_to_geodetic(v.eye_ecef);
    const DVec3 ned = glm::transpose(ned_to_ecef(g.lat_deg, g.lon_deg)) * sky.sun;
    SunAt s;
    s.mu = -ned.z;
    s.elevation_deg = glm::degrees(std::asin(-ned.z));
    s.azimuth_deg = glm::degrees(std::atan2(ned.y, ned.x));
    return s;
}

SkyBodies at_utc(unsigned month, unsigned day, double hours) {
    return sky_bodies(julian_date(2026, month, day, hours * 3600.0));
}

double luminance(const std::array<float, 3>& c) {
    return 0.2126 * static_cast<double>(c[0]) + 0.7152 * static_cast<double>(c[1]) +
           0.0722 * static_cast<double>(c[2]);
}

std::array<double, 3> texel(const std::vector<float>& t, std::uint32_t w, std::uint32_t x,
                            std::uint32_t y) {
    const std::size_t i = (static_cast<std::size_t>(y) * w + x) * 4;
    return {static_cast<double>(t[i]), static_cast<double>(t[i + 1]),
            static_cast<double>(t[i + 2])};
}

TEST(Sky, TablesMatchACpuIntegralOfTheSameModel) {
    auto r = make_offscreen({{64, 32}});
    FOVEA_NEED_VULKAN(r);
    const test::AtmosphereReference ref{
        with_visibility(Atmosphere{}, EnvironmentState{}.visibility_m)};
    const SceneView v = view_towards(0.0, 10.0, 64, 32);
    const double eye_r =
        Atmosphere{}.bottom_radius_km + ecef_to_geodetic(v.eye_ecef).alt_m / 1000.0;

    // Every eighth transmittance texel: within 1% where light gets through.
    r->draw_scene_frame(std::vector<SceneView>{v});
    const SkyReadback first = r->read_back_sky(0);
    double worst_t = 0.0;
    for (std::uint32_t y = 0; y < kTransmittanceHeight; y += 4) {
        for (std::uint32_t x = 0; x < kTransmittanceWidth; x += 8) {
            const auto rm = ref.transmittance_r_mu((x + 0.5) / kTransmittanceWidth,
                                                   (y + 0.5) / kTransmittanceHeight);
            const test::Rgb want = ref.transmittance(rm[0], rm[1]);
            const auto got = texel(first.transmittance, kTransmittanceWidth, x, y);
            for (std::size_t c = 0; c < 3; ++c) {
                if (want[c] > 0.01) {
                    worst_t = std::max(worst_t, std::abs(got[c] - want[c]) / want[c]);
                }
            }
        }
    }
    std::printf("transmittance: worst %.3f%%\n", worst_t * 100.0);
    EXPECT_LT(worst_t, 0.01);

    // The sky-view table at a high sun and a setting one: within 3% where
    // the sky is more than a hundredth of its brightest.
    for (const double hours : {17.0, 23.7}) {
        const SkyBodies sky = at_utc(6, 21, hours);
        r->set_sky(sky);
        r->draw_scene_frame(std::vector<SceneView>{v});
        const SkyReadback s = r->read_back_sky(0);
        const double mu_s = sun_at(v, sky).mu;
        double brightest = 0.0;
        for (std::size_t i = 0; i < s.sky_view.size(); i += 4) {
            brightest = std::max(brightest, static_cast<double>(s.sky_view[i + 2]));
        }
        double worst = 0.0;
        for (std::uint32_t y = 0; y < kSkyViewHeight; y += 6) {
            for (std::uint32_t x = 0; x < kSkyViewWidth; x += 12) {
                const auto za = ref.sky_view_angles(eye_r, (x + 0.5) / kSkyViewWidth,
                                                    (y + 0.5) / kSkyViewHeight);
                const test::Rgb want = ref.sky_radiance(eye_r, mu_s, za[0], za[1]);
                const auto got = texel(s.sky_view, kSkyViewWidth, x, y);
                for (std::size_t c = 0; c < 3; ++c) {
                    if (want[c] > 0.01 * brightest) {
                        worst = std::max(worst, std::abs(got[c] - want[c]) / want[c]);
                    }
                }
            }
        }
        std::printf("sky view, sun %.1f degrees up: worst %.2f%%\n", sun_at(v, sky).elevation_deg,
                    worst * 100.0);
        EXPECT_LT(worst, 0.03);
    }
    EXPECT_EQ(r->validation_messages(), 0U);
}

TEST(Sky, BlueOverheadPalerAtTheHorizonAndRedderTowardASettingSun) {
    auto r = make_offscreen({{64, 32}});
    FOVEA_NEED_VULKAN(r);
    const SceneView v = view_towards(0.0, 10.0, 64, 32);
    // Rows of the sky-view table: 0 is the zenith, kSkyViewHeight / 2 - 1
    // just above the horizon; column 0 looks toward the sun, the last away.
    const std::uint32_t horizon = kSkyViewHeight / 2 - 1;
    const auto blueness = [](const std::array<double, 3>& c) { return c[2] / c[0]; };

    r->set_sky(at_utc(6, 21, 17.0));  // late morning, the sun 70 degrees up
    r->draw_scene_frame(std::vector<SceneView>{v});
    const SkyReadback noon = r->read_back_sky(0);
    // Away from the sun, 60 degrees up (row 10: the rows squeeze toward
    // the horizon), and just above the horizon: the zenith itself is only
    // 15 degrees from this sun, in the haze's bright aureole.
    const auto high = texel(noon.sky_view, kSkyViewWidth, kSkyViewWidth - 1, 10);
    const auto low = texel(noon.sky_view, kSkyViewWidth, kSkyViewWidth - 1, horizon);
    std::printf("noon: 60 degrees up b/r %.2f, horizon b/r %.2f\n", blueness(high), blueness(low));
    EXPECT_GT(blueness(high), 1.5);
    EXPECT_GT(blueness(high), blueness(low) * 1.2);

    r->set_sky(at_utc(6, 22, 0.75));  // 00:45 UTC: 7:45 pm, the sun setting
    r->draw_scene_frame(std::vector<SceneView>{v});
    const SkyReadback dusk = r->read_back_sky(0);
    const auto toward = texel(dusk.sky_view, kSkyViewWidth, 0, horizon);
    const auto overhead = texel(dusk.sky_view, kSkyViewWidth, kSkyViewWidth / 2, 0);
    std::printf("sunset: toward the sun r/b %.2f, overhead b/r %.2f\n", toward[0] / toward[2],
                blueness(overhead));
    EXPECT_GT(toward[0], toward[2]);     // red toward the sun
    EXPECT_GT(blueness(overhead), 1.0);  // still blue overhead
    EXPECT_EQ(r->validation_messages(), 0U);
}

TEST(Sky, TheSunsDiscIsWhereTheSunIs) {
    constexpr std::uint32_t kSize = 256;
    auto r = make_offscreen({{kSize, kSize}});
    FOVEA_NEED_VULKAN(r);
    const SkyBodies sky = at_utc(3, 20, 15.5);
    // Toward the sun, a few degrees off, so it lands off the centre.
    const SceneView probe = view_towards(0.0, 0.0, kSize, kSize);
    const SunAt sun = sun_at(probe, sky);
    const SceneView v =
        view_towards(sun.azimuth_deg + 4.0, sun.elevation_deg - 3.0, kSize, kSize, 10.0);
    r->set_sky(sky);
    r->draw_scene_frame(std::vector<SceneView>{v});
    const auto px = r->read_back_rgba(0);
    // Where the view's matrix puts the sun, and the centre of the disc's
    // brightest pixels: warm white, as the tone map keeps its hue (step 8).
    const glm::dvec4 clip = glm::dmat4(v.ecef_to_clip) * glm::dvec4(sky.sun * 1e6, 1.0);
    const double want_x = (clip.x / clip.w + 1.0) * 0.5 * kSize;
    const double want_y = (clip.y / clip.w + 1.0) * 0.5 * kSize;
    double sx = 0.0;
    double sy = 0.0;
    int n = 0;
    for (std::uint32_t y = 0; y < kSize; ++y) {
        for (std::uint32_t x = 0; x < kSize; ++x) {
            const std::size_t i = (static_cast<std::size_t>(y) * kSize + x) * 4;
            if (px[i] >= 250 && px[i + 1] >= 235 && px[i + 2] >= 210) {
                sx += x + 0.5;
                sy += y + 0.5;
                ++n;
            }
        }
    }
    ASSERT_GT(n, 0) << "no disc";
    std::printf("sun disc: %d pixels, centre (%.2f, %.2f), expected (%.2f, %.2f)\n", n, sx / n,
                sy / n, want_x, want_y);
    EXPECT_NEAR(sx / n, want_x, 1.0);
    EXPECT_NEAR(sy / n, want_y, 1.0);
    EXPECT_LT(n, 200);  // a disc, not a glow
    EXPECT_EQ(r->validation_messages(), 0U);
}

// Under rain the sky is its overcast's grey base (step 6; clouds aren't
// drawn yet, #73): no sun's disc, though the rain itself is thin enough to
// show it.
TEST(Sky, UnderRainTheSunIsHidden) {
    constexpr std::uint32_t kSize = 64;
    auto r = make_offscreen({{kSize, kSize}});
    FOVEA_NEED_VULKAN(r);
    const SkyBodies sky = at_utc(3, 20, 15.5);
    const SunAt sun = sun_at(view_towards(0.0, 0.0, kSize, kSize), sky);
    const SceneView v = view_towards(sun.azimuth_deg, sun.elevation_deg, kSize, kSize, 10.0);
    const std::array<WeatherLayer, 1> rain = {
        WeatherLayer{WeatherKind::rain, -1000.0, 3000.0, 1.0, 100000.0}};
    r->set_sky(sky);
    r->set_weather(rain);
    r->draw_scene_frame(std::vector<SceneView>{v});
    const auto px = r->read_back_rgba(0);
    int bright = 0;
    int colour = 0;
    for (std::size_t i = 0; i < px.size(); i += 4) {
        bright += px[i] >= 250 && px[i + 1] >= 250 && px[i + 2] >= 240 ? 1 : 0;
        colour = std::max({colour, std::abs(px[i] - px[i + 2]), std::abs(px[i + 1] - px[i + 2])});
    }
    std::printf("under rain: %d sun pixels, colour within %d levels of grey\n", bright, colour);
    EXPECT_EQ(bright, 0) << "the sun's disc through the overcast";
    EXPECT_LE(colour, 25) << "not the overcast's blue-grey";
    EXPECT_EQ(r->validation_messages(), 0U);
}

TEST(Sky, EveryViewTakesTheSameExposure) {
    auto r = make_offscreen({{64, 32}, {64, 32}, {32, 64}});
    FOVEA_NEED_VULKAN(r);
    r->set_sky(at_utc(3, 20, 15.5));
    const std::vector<SceneView> views = {view_towards(-60.0, 0.0, 64, 32),
                                          view_towards(0.0, 20.0, 64, 32),
                                          view_towards(90.0, -30.0, 32, 64)};
    for (int f = 0; f < 3; ++f) {
        r->draw_scene_frame(views);
    }
    const float e0 = r->read_back_sky(0).exposure;
    EXPECT_GT(e0, 0.0F);
    EXPECT_EQ(r->read_back_sky(1).exposure, e0);
    EXPECT_EQ(r->read_back_sky(2).exposure, e0);
    EXPECT_EQ(r->validation_messages(), 0U);
}

// The sun at dusk, a few degrees up (D-046): its disc the brightest thing
// in the sky and near white, the sky beside it still coloured. Before, a
// deep orange disc, its brightest channel pinned at 1 by the tone map,
// showed darker than the glow around it.
TEST(Sky, TheSunAtDuskIsWhiteAndBrighterThanTheSkyBesideIt) {
    auto r = make_offscreen({{96, 96}});
    FOVEA_NEED_VULKAN(r);
    const SkyBodies sky = at_utc(3, 20, 23.0 + 40.0 / 60.0);
    const SunAt sun = sun_at(view_towards(0.0, 0.0, 96, 96), sky);
    ASSERT_GT(sun.elevation_deg, 1.0);
    ASSERT_LT(sun.elevation_deg, 6.0);
    // Two degrees across, centred on the sun, 48 pixels a degree: its disc
    // (0.27 degrees in radius) about 26 pixels across; the sky 0.75 degrees
    // above its centre (about half a degree above its edge), 36 away.
    const SceneView v = view_towards(sun.azimuth_deg, sun.elevation_deg, 96, 96, 1.0, 20.0);
    r->set_sky(sky);
    for (int f = 0; f < 2; ++f) {
        r->draw_scene_frame(std::vector<SceneView>{v});
    }
    const auto px = r->read_back_rgba(0);
    EXPECT_EQ(r->validation_messages(), 0U);
    const auto at = [&](int x, int y) {
        const std::size_t i = (static_cast<std::size_t>(y) * 96 + static_cast<std::size_t>(x)) * 4;
        return std::array<int, 3>{px[i], px[i + 1], px[i + 2]};
    };
    const std::array<int, 3> disc = at(48, 48);
    const std::array<int, 3> beside = at(48, 12);  // 0.75 degrees above its centre
    std::printf("the sun at dusk (%.1f deg up): disc (%d %d %d), the sky beside it (%d %d %d)\n",
                sun.elevation_deg, disc[0], disc[1], disc[2], beside[0], beside[1], beside[2]);
    EXPECT_GT(disc[0] + disc[1] + disc[2], beside[0] + beside[1] + beside[2]);
    EXPECT_GE(std::min({disc[0], disc[1], disc[2]}), 230) << "near white";
    EXPECT_GT(beside[0] - beside[2], 30) << "the sky beside it still coloured";
}

// A jump takes its exposure at once (D-045): after day frames, the clock set
// to night, or the eye moved 10 km up, gives the exposure a renderer drawing
// only that from the start has; the eye moved 900 m (no jump) eases toward
// it, as the world moving on does.
TEST(Sky, AJumpTakesItsExposureAtOnce) {
    const auto first = [&](const SkyBodies& sky, const SceneView& v) -> float {
        auto r = make_offscreen({{64, 32}});
        if (r == nullptr) {
            return -1.0F;
        }
        r->set_sky(sky);
        r->draw_scene_frame(std::vector<SceneView>{v});
        EXPECT_EQ(r->validation_messages(), 0U);
        return r->read_back_sky(0).exposure;
    };
    const auto after_day = [&](const SkyBodies& sky, const SceneView& v) -> float {
        auto r = make_offscreen({{64, 32}});
        if (r == nullptr) {
            return -1.0F;
        }
        r->set_sky(at_utc(6, 21, 17.0));
        const SceneView day = view_towards(0.0, 10.0, 64, 32);
        for (int f = 0; f < 3; ++f) {
            r->draw_scene_frame(std::vector<SceneView>{day});
        }
        r->set_sky(sky);
        r->draw_scene_frame(std::vector<SceneView>{v});
        EXPECT_EQ(r->validation_messages(), 0U);
        return r->read_back_sky(0).exposure;
    };
    const SceneView here = view_towards(0.0, 10.0, 64, 32);
    const float night = first(at_utc(6, 21, 3.0), here);
    if (night < 0.0F) {
        GTEST_SKIP() << "no Vulkan 1.3 driver on this machine";
    }
    // The clock set to night: night's exposure at once, bit for bit (it is
    // about 18 stops from day's: eased, the frame would be 0.3 of a stop
    // toward it).
    EXPECT_EQ(after_day(at_utc(6, 21, 3.0), here), night);
    // And at 01:30, where easing all the way, a + (b - a) 1, missed the
    // target by a few units in the last place (the review's finding).
    EXPECT_EQ(after_day(at_utc(6, 21, 1.5), here), first(at_utc(6, 21, 1.5), here));
    const float day = first(at_utc(6, 21, 17.0), here);
    EXPECT_GT(night / day, 16.0F);
    // The eye 10 km up: that place's exposure at once.
    const SceneView high = view_towards(0.0, 10.0, 64, 32, 30.0, 10000.0);
    EXPECT_EQ(after_day(at_utc(6, 21, 17.0), high), first(at_utc(6, 21, 17.0), high));
    // 900 m up: not a jump, eased from day's at the ground toward its own.
    const SceneView up = view_towards(0.0, 10.0, 64, 32, 30.0, 902.0);
    const float target = first(at_utc(6, 21, 17.0), up);
    const float eased = after_day(at_utc(6, 21, 17.0), up);
    // A frame's easing: 1 - e^(-1/60), under 2 % of the way (the target is
    // 0.5 % from day's here: a jump would be all of it).
    EXPECT_GT(std::abs(eased - day), 0.0F);
    EXPECT_LT(std::abs(eased - day), 0.1F * std::abs(target - day));
}

// A frame whose light isn't a number (an eye with NaN in it: D-047) leaves
// the exposure as it was, and the next good frame goes on from there.
TEST(Sky, LightThatIsntANumberLeavesTheExposure) {
    auto r = make_offscreen({{64, 32}});
    FOVEA_NEED_VULKAN(r);
    r->set_sky(at_utc(6, 21, 17.0));
    const SceneView good = view_towards(0.0, 10.0, 64, 32);
    for (int f = 0; f < 3; ++f) {
        r->draw_scene_frame(std::vector<SceneView>{good});
    }
    const float before = r->read_back_sky(0).exposure;
    SceneView bad = good;
    bad.eye_ecef = DVec3(std::numeric_limits<double>::quiet_NaN());
    for (int f = 0; f < 3; ++f) {
        r->draw_scene_frame(std::vector<SceneView>{bad});
        EXPECT_EQ(r->read_back_sky(0).exposure, before) << "frame " << f;
    }
    r->draw_scene_frame(std::vector<SceneView>{good});
    const float after = r->read_back_sky(0).exposure;
    EXPECT_TRUE(std::isfinite(after));
    EXPECT_NEAR(after / before, 1.0F, 1e-3F);
}

// And as the very first frame: a neutral exposure, and the first good frame
// takes its own at once, as if it were the first (D-047, the review's
// finding: it had eased down from about 40 stops over).
TEST(Sky, LightThatIsntANumberFirstLeavesNoExposure) {
    const SceneView good = view_towards(0.0, 10.0, 64, 32);
    float first = 0.0F;
    {
        auto fresh = make_offscreen({{64, 32}});  // one renderer at a time
        FOVEA_NEED_VULKAN(fresh);
        fresh->set_sky(at_utc(6, 21, 17.0));
        fresh->draw_scene_frame(std::vector<SceneView>{good});
        first = fresh->read_back_sky(0).exposure;
    }
    auto r = make_offscreen({{64, 32}});
    FOVEA_NEED_VULKAN(r);
    r->set_sky(at_utc(6, 21, 17.0));
    SceneView bad = good;
    bad.eye_ecef = DVec3(std::numeric_limits<double>::quiet_NaN());
    r->draw_scene_frame(std::vector<SceneView>{bad});
    EXPECT_EQ(r->read_back_sky(0).exposure, 1.0F);
    r->draw_scene_frame(std::vector<SceneView>{good});
    EXPECT_EQ(r->read_back_sky(0).exposure, first);
}

// The light follows the sun (milestone 6 step 1, now through the air): a
// level surface gets more at noon than at 8 am, and none from the sun at
// night; each first frame takes its exposure at once, so it is exactly the
// key over the light (the sun's facing it, and the sky's), or over night's
// floor.
TEST(Sky, TheLightFollowsTheDateAndTime) {
    const SceneView v = view_towards(0.0, 10.0, 64, 32);
    struct Light {
        double level = 0.0;
        double light = 0.0;  // facing the sun, and the sky's: what exposure follows
        double exposure = 0.0;
    };
    const auto light_at = [&](double hours) -> std::optional<Light> {
        auto r = make_offscreen({{64, 32}});
        if (r == nullptr) {
            return std::nullopt;
        }
        const SkyBodies sky = at_utc(6, 21, hours);
        r->set_sky(sky);
        r->draw_scene_frame(std::vector<SceneView>{v});
        const SkyReadback s = r->read_back_sky(0);
        EXPECT_EQ(r->validation_messages(), 0U);
        Light l;
        l.light = luminance(s.sun_irradiance) + luminance(s.moon_irradiance) +
                  luminance(s.sky_irradiance);
        l.level = luminance(s.sun_irradiance) * std::max(sun_at(v, sky).mu, 0.0) +
                  luminance(s.sky_irradiance);
        l.exposure = static_cast<double>(s.exposure);
        return l;
    };
    const auto noon = light_at(18.0);
    if (!noon) {
        GTEST_SKIP() << "no Vulkan 1.3 driver on this machine";
    }
    const auto morning = light_at(13.0);
    const auto night = light_at(6.0);
    std::printf("level light: noon %.1f, 8 am %.1f, night %.4f\n", noon->level, morning->level,
                night->level);
    EXPECT_GT(noon->level, morning->level * 1.5);
    EXPECT_LT(night->level, noon->level * 1e-4);
    // The exposure's key (pi) over that light. Below the knee, a twentieth
    // of the sun's illuminance, it adapts three quarters of a stop a stop
    // (step 4): key / (knee (light / knee)^0.75).
    const double key = 3.14159265358979;
    EXPECT_NEAR(noon->exposure * noon->light, key, key * 1e-3);
    const double knee = 0.05 * Atmosphere{}.sun_illuminance[0];
    for (const auto& l : {*morning, *night}) {
        const double adapted = l.light >= knee ? l.light : knee * std::pow(l.light / knee, 0.75);
        EXPECT_NEAR(l.exposure, key / adapted, key / adapted * 1e-3) << l.light;
    }
    std::printf("night: light %.3g, %.1f stops darker than full adaptation\n", night->light,
                std::log2(key / night->light / night->exposure));
}

// Visibility sets the haze (milestone 6 step 3, D-030, D-048): along a
// level ray from sea level, the air's transmittance falls to 5% at the set
// visibility (the WMO's meteorological optical range: a black object's
// contrast against the horizon sky is the air's transmittance), and doubling
// the visibility moves that distance with it. Read from the aerial-
// perspective volume (8-bit images can't show a 5% contrast), which holds
// green's transmittance (D-060); within 10%, for the volume's slices and
// texels. Koschmieder's 0.02 (3.912) would put it at 77%.
TEST(Sky, VisibilityIsWhereTheHazeLeavesFivePercent) {
    auto r = make_offscreen({{64, 64}});
    FOVEA_NEED_VULKAN(r);
    ReferenceScene scene;
    scene.origin = {34.6372, -86.7751, 0.0};  // at sea level, where visibility is set
    scene.eye_height_m = 2.0;
    ViewDesc d;
    // A narrow view, so the froxel rows near its middle are level.
    d.projection.frustum = {-2.0, 2.0, 2.0, -2.0};
    const SceneView v = reference_scene_view(d, scene);
    r->set_sky(at_utc(6, 21, 17.0));
    for (const double visibility_km : {20.0, 40.0}) {
        r->set_visibility(visibility_km * 1000.0);
        r->draw_scene_frame(std::vector<SceneView>{v});
        const SkyReadback s = r->read_back_sky(0);
        // The two middle columns' transmittance in the two rows just above
        // level (those below meet the ground at the horizon, 5 km from a
        // 2 m eye) at each slice's far edge, then where it crosses 5%.
        std::vector<double> t(kAerialDepth);
        for (std::uint32_t k = 0; k < kAerialDepth; ++k) {
            double sum = 0.0;
            for (std::uint32_t y = 14; y <= 15; ++y) {
                for (std::uint32_t x = 15; x <= 16; ++x) {
                    const std::size_t i =
                        ((static_cast<std::size_t>(k) * kAerialHeight + y) * kAerialWidth + x) * 4;
                    sum += static_cast<double>(s.aerial[i + 3]);
                }
            }
            t[k] = sum / 4.0;
        }
        const auto far_edge = [](double k) {
            const double w = (k + 1.0) / kAerialDepth;
            return w * w * kAerialDistanceKm;
        };
        double at = -1.0;
        for (std::uint32_t k = 1; k < kAerialDepth; ++k) {
            if (t[k] <= 0.05 && t[k - 1] > 0.05) {
                // Between the two edges, by the log of the transmittance.
                const double f = std::log(t[k - 1] / 0.05) / std::log(t[k - 1] / t[k]);
                at = far_edge(k - 1) + f * (far_edge(k) - far_edge(k - 1));
                break;
            }
        }
        std::printf("visibility %.0f km: transmittance 5%% at %.1f km\n", visibility_km, at);
        EXPECT_GT(at, visibility_km * 0.9);
        EXPECT_LT(at, visibility_km * 1.1);
    }
    EXPECT_EQ(r->validation_messages(), 0U);
}

// The haze at dusk against an independent model (D-060): the sun 4.1
// degrees up, seen from 195 m, at 20 and 50 km visibility, the model's
// (the CPU reference's, which the GPU's tables are held to above) against
// libRadtran 2.0.6's: uvspec, DISORT pseudo-spherical with 64 streams, the
// US standard atmosphere, Kurucz's sun, albedo 0.3, its default aerosol
// (Shettle's rural haze below 2 km, fall-winter) at a Koschmieder
// visibility of 26.12 and 65.29 km (the same air as the WMO's 20 and 50),
// at 550 nm, per unit of the sun's irradiance. Before D-060 Fovea's glow
// beside the sun was 31 times the sky's at 90 degrees from it at 20 km
// (libRadtran's 5.6) and its sun 3.4 times as bright.
TEST(Sky, TheHazeAtDuskMatchesAnIndependentModel) {
    struct Case {
        double visibility_km;
        double sun_transmittance;          // green
        std::array<double, 4> radiance;    // green, 1/sr: 0.5, 10, 30, 90 degrees from the sun
        double red_over_green;             // 0.5 degrees from the sun
        std::array<double, 2> sun_colour;  // its transmittance, red and blue over green
    };
    const std::array<Case, 2> cases{{
        {20.0, 0.0101, {0.0521, 0.0450, 0.0243, 0.0093}, 2.77, {4.734, 0.0847}},
        {50.0, 0.0670, {0.1166, 0.0977, 0.0459, 0.0156}, 2.01, {3.062, 0.1552}},
    }};
    const std::array<double, 4> azimuths{0.5, 10.0, 30.0, 90.0};
    constexpr double kDeg = 3.14159265358979323846 / 180.0;
    const double sun_up = 4.1 * kDeg;
    for (const Case& c : cases) {
        const Atmosphere a = with_visibility(Atmosphere{}, c.visibility_km * 1000.0);
        const test::AtmosphereReference ref{a};
        const double r = a.bottom_radius_km + 0.195;
        const double mu_s = std::sin(sun_up);
        const auto sun = ref.transmittance(r, mu_s);
        const double t = sun[1];
        std::array<double, 4> green{};
        double red_over_green = 0.0;
        for (std::size_t i = 0; i < azimuths.size(); ++i) {
            const auto l = ref.sky_radiance(r, mu_s, 90.0 * kDeg - sun_up, azimuths[i] * kDeg);
            green[i] = l[1] / a.sun_illuminance[1];
            if (i == 0) {
                red_over_green = l[0] / l[1];
            }
        }
        std::printf(
            "%.0f km: sun %.4f (%.4f); %.4f %.4f %.4f %.4f (%.4f %.4f %.4f %.4f); R/G %.2f "
            "(%.2f)\n",
            c.visibility_km, t, c.sun_transmittance, green[0], green[1], green[2], green[3],
            c.radiance[0], c.radiance[1], c.radiance[2], c.radiance[3], red_over_green,
            c.red_over_green);
        SCOPED_TRACE(c.visibility_km);
        // The sun's light through the haze: within a quarter.
        EXPECT_NEAR(t / c.sun_transmittance, 1.0, 0.25);
        // The sky: within half and half again. The model's multiple
        // scattering is an approximation, dimmer than libRadtran's in thick
        // haze (about 0.6 of it at 20 km, 0.8 to 0.9 at 50).
        for (std::size_t i = 0; i < azimuths.size(); ++i) {
            EXPECT_GT(green[i] / c.radiance[i], 0.5) << azimuths[i] << " degrees";
            EXPECT_LT(green[i] / c.radiance[i], 1.5) << azimuths[i] << " degrees";
        }
        // The glow's shape, what made it look like a fireball: beside the
        // sun against the sky across from it, within 30%.
        EXPECT_NEAR((green[0] / green[3]) / (c.radiance[0] / c.radiance[3]), 1.0, 0.3);
        // Its colour: within 30%.
        EXPECT_NEAR(red_over_green / c.red_over_green, 1.0, 0.3);
        // The sun's colour, the haze's extinction by wavelength (Shettle
        // and Fenn's, redder than grey): red over green within 15%, blue
        // over green within a quarter.
        EXPECT_NEAR((sun[0] / sun[1]) / c.sun_colour[0], 1.0, 0.15);
        EXPECT_NEAR((sun[2] / sun[1]) / c.sun_colour[1], 1.0, 0.25);
    }
}

// The haze reaches what is drawn: seen from 300 m up, the reference scene's
// ground a few rows below the horizon (about 5 km away) all but melts into
// the sky above the horizon at 500 m visibility, and stands apart from it
// at 200 km.
TEST(Sky, FarGroundFadesIntoTheSkyAsVisibilityFalls) {
    constexpr std::uint32_t kW = 96;
    constexpr std::uint32_t kH = 96;
    const SceneView v = view_towards(0.0, 0.0, kW, kH, 30.0, 300.0);
    // A level view: the horizon is just below the middle row (dipping
    // 0.6 degrees from 300 m); 6 rows either side of the middle. A renderer
    // for each visibility, so each takes its exposure at once.
    const auto difference = [&](double visibility_m) -> double {
        auto r = make_offscreen({{kW, kH}});
        if (r == nullptr) {
            return -1.0;
        }
        r->set_sky(at_utc(6, 21, 17.0));
        r->set_visibility(visibility_m);
        r->draw_scene_frame(std::vector<SceneView>{v});
        const auto px = r->read_back_rgba(0);
        EXPECT_EQ(r->validation_messages(), 0U);
        const auto at = [&](std::uint32_t y, std::uint32_t c) {
            return static_cast<double>(px[(static_cast<std::size_t>(y) * kW + kW / 2) * 4 + c]);
        };
        double d = 0.0;
        for (std::uint32_t c = 0; c < 3; ++c) {
            d += std::abs(at(kH / 2 + 6, c) - at(kH / 2 - 6, c));
        }
        return d;
    };
    const double thick = difference(500.0);
    if (thick < 0.0) {
        GTEST_SKIP() << "no Vulkan 1.3 driver on this machine";
    }
    const double clear = difference(200000.0);
    std::printf("ground against sky: %.0f at 500 m visibility, %.0f at 200 km\n", thick, clear);
    EXPECT_LT(thick, 30.0);
    EXPECT_GT(clear, 3.0 * thick);
}

// The sun's elevation at the view's eye, degrees.
double sun_elevation(const SceneView& v, const SkyBodies& sky) {
    return sun_at(v, sky).elevation_deg;
}

// Night falls (milestone 6 step 4): from noon through sunset and civil
// twilight to midnight the sky's light on level ground falls, in that
// order; stars show at midnight and not by day or at sunset. KHSV, the
// June solstice, the moon down at midnight.
TEST(Sky, NightFallsFromNoonThroughTwilightAndTheStarsComeOut) {
    constexpr std::uint32_t kSize = 128;
    const SceneView v = view_towards(0.0, 50.0, kSize, kSize);
    // Sunset and the end of civil twilight (6 degrees down), found by the
    // minute after 00:00 UTC on the 22nd.
    const auto first_below = [&](double elevation) {
        for (int minute = 0; minute < 240; ++minute) {
            const double hours = 24.0 + minute / 60.0;
            if (sun_elevation(v, at_utc(6, 21, hours)) < elevation) {
                return hours;
            }
        }
        return 24.0;
    };
    struct Look {
        double sky = 0.0;
        int stars = 0;
    };
    const auto look_at = [&](double hours) -> std::optional<Look> {
        auto r = make_offscreen({{kSize, kSize}});
        if (r == nullptr) {
            return std::nullopt;
        }
        r->set_sky(at_utc(6, 21, hours));
        r->draw_scene_frame(std::vector<SceneView>{v});
        const SkyReadback s = r->read_back_sky(0);
        const auto px = r->read_back_rgba(0);
        EXPECT_EQ(r->validation_messages(), 0U);
        // A star: a pixel well brighter than the mean of its eight neighbours.
        const auto at = [&](std::uint32_t x, std::uint32_t y) {
            const std::size_t i = (static_cast<std::size_t>(y) * kSize + x) * 4;
            return static_cast<double>(px[i]) + px[i + 1] + px[i + 2];
        };
        Look l;
        l.sky = luminance(s.sky_irradiance);
        for (std::uint32_t y = 1; y + 1 < kSize; ++y) {
            for (std::uint32_t x = 1; x + 1 < kSize; ++x) {
                double around = 0.0;
                for (int dy = -1; dy <= 1; ++dy) {
                    for (int dx = -1; dx <= 1; ++dx) {
                        around += (dx == 0 && dy == 0)
                                      ? 0.0
                                      : at(static_cast<std::uint32_t>(static_cast<int>(x) + dx),
                                           static_cast<std::uint32_t>(static_cast<int>(y) + dy));
                    }
                }
                l.stars += at(x, y) > around / 8.0 + 60.0 ? 1 : 0;
            }
        }
        return l;
    };
    const auto noon = look_at(18.0);
    if (!noon) {
        GTEST_SKIP() << "no Vulkan 1.3 driver on this machine";
    }
    const auto sunset = look_at(first_below(0.0));
    const auto civil = look_at(first_below(-6.0));
    const auto midnight = look_at(6.0);
    std::printf("sky light: noon %.4g, sunset %.4g, civil twilight %.4g, midnight %.4g\n",
                noon->sky, sunset->sky, civil->sky, midnight->sky);
    std::printf("stars: noon %d, sunset %d, civil twilight %d, midnight %d\n", noon->stars,
                sunset->stars, civil->stars, midnight->stars);
    EXPECT_GT(noon->sky, sunset->sky);
    EXPECT_GT(sunset->sky, civil->sky);
    EXPECT_GT(civil->sky, midnight->sky);
    EXPECT_EQ(noon->stars, 0);
    EXPECT_EQ(sunset->stars, 0);
    EXPECT_GT(midnight->stars, 20);
}

// The moon's lit side faces the sun (step 4): a waxing half moon in the
// south-west at 03:00 UTC on the 22nd (the sun 18 degrees down, in the
// north-west), seen close up: the brightness of its disc leans toward
// where the sun is, across the sky.
TEST(Sky, TheMoonsLitSideFacesTheSun) {
    constexpr std::uint32_t kSize = 128;
    const SkyBodies sky = at_utc(6, 22, 3.0);
    const SceneView probe = view_towards(0.0, 0.0, kSize, kSize);
    const Geodetic g = ecef_to_geodetic(probe.eye_ecef);
    const DMat3 to_ned = glm::transpose(ned_to_ecef(g.lat_deg, g.lon_deg));
    const DVec3 moon = glm::normalize(sky.moon_m - probe.eye_ecef);
    const DVec3 m = to_ned * moon;
    const double el = glm::degrees(std::asin(-m.z));
    const double az = glm::degrees(std::atan2(m.y, m.x));
    ASSERT_GT(el, 5.0) << "the moon is down";
    // A 1-degree view, the moon (half a degree) in its middle.
    const SceneView v = view_towards(az, el, kSize, kSize, 0.5);
    auto r = make_offscreen({{kSize, kSize}});
    FOVEA_NEED_VULKAN(r);
    r->set_sky(sky);
    r->draw_scene_frame(std::vector<SceneView>{v});
    const auto px = r->read_back_rgba(0);
    const auto project = [&](const DVec3& dir) {
        const glm::dvec4 c = glm::dmat4(v.ecef_to_clip) * glm::dvec4(dir * 1e6, 1.0);
        return glm::dvec2((c.x / c.w + 1.0) * 0.5 * kSize, (c.y / c.w + 1.0) * 0.5 * kSize);
    };
    // Toward the sun across the sky from the moon, on the screen.
    const DVec3 toward = glm::normalize(sky.sun - moon * glm::dot(sky.sun, moon));
    const glm::dvec2 centre = project(moon);
    const glm::dvec2 sunward = glm::normalize(project(moon + toward * 1e-3) - centre);
    // The disc's brightness-weighted centre, against its geometric one.
    double sum = 0.0;
    glm::dvec2 weighted(0.0);
    for (std::uint32_t y = 0; y < kSize; ++y) {
        for (std::uint32_t x = 0; x < kSize; ++x) {
            const std::size_t i = (static_cast<std::size_t>(y) * kSize + x) * 4;
            const double b = static_cast<double>(px[i]) + px[i + 1] + px[i + 2];
            if (b > 300.0) {
                sum += b;
                weighted += b * glm::dvec2(x + 0.5, y + 0.5);
            }
        }
    }
    ASSERT_GT(sum, 0.0) << "no moon";
    const glm::dvec2 lean = weighted / sum - centre;
    std::printf("moon %.1f degrees up, %.0f%% lit; its light leans %.1f px, %.2f toward the sun\n",
                el, sky.moon_lit * 100.0, glm::length(lean),
                glm::dot(glm::normalize(lean), sunward));
    EXPECT_GT(glm::dot(glm::normalize(lean), sunward), 0.8);
    EXPECT_GT(glm::length(lean), 3.0);
    EXPECT_EQ(r->validation_messages(), 0U);
}

}  // namespace
}  // namespace fovea

namespace fovea {
namespace {

// An infrared view (D-061): grey, the clear sky cold against the sunlit
// ground by day (white hot: darker), turned round black hot.
TEST(Infrared, GreyColdSkyWarmGroundAndBlackHotInverts) {
    constexpr std::uint32_t kW = 64;
    constexpr std::uint32_t kH = 64;
    auto r = make_offscreen({{kW, kH}, {kW, kH}});
    FOVEA_NEED_VULKAN(r);
    r->set_sky(at_utc(6, 21, 19.0));  // early afternoon at KHSV
    r->set_air_temperature(25.0);
    // Level: the top half sky, the bottom half the grid's ground.
    SceneView white = view_towards(0.0, 0.0, kW, kH, 30.0, 20.0);
    white.infrared = true;
    white.sensor.noise_k = 0.0;
    SceneView black = white;
    black.sensor.polarity = Polarity::black_hot;
    r->draw_scene_frame(std::vector<SceneView>{white, black});
    const auto mean = [&](const std::vector<std::uint8_t>& px, std::uint32_t y0, std::uint32_t y1) {
        double sum = 0.0;
        for (std::uint32_t y = y0; y < y1; ++y) {
            for (std::uint32_t x = 0; x < kW; ++x) {
                sum += px[(y * kW + x) * 4];
            }
        }
        return sum / static_cast<double>((y1 - y0) * kW);
    };
    const auto w = r->read_back_rgba(0);
    const auto b = r->read_back_rgba(1);
    int coloured = 0;
    for (std::size_t i = 0; i < w.size(); i += 4) {
        coloured += (w[i] != w[i + 1] || w[i] != w[i + 2]) ? 1 : 0;
    }
    EXPECT_EQ(coloured, 0);  // grey
    const double sky_w = mean(w, 2, kH / 2 - 4);
    const double ground_w = mean(w, kH / 2 + 8, kH - 2);
    const double sky_b = mean(b, 2, kH / 2 - 4);
    const double ground_b = mean(b, kH / 2 + 8, kH - 2);
    std::printf("infrared: white hot sky %.0f ground %.0f; black hot sky %.0f ground %.0f\n", sky_w,
                ground_w, sky_b, ground_b);
    EXPECT_LT(sky_w + 40.0, ground_w);
    EXPECT_GT(sky_b, ground_b + 40.0);
    EXPECT_EQ(r->validation_messages(), 0U);
}

}  // namespace
}  // namespace fovea
