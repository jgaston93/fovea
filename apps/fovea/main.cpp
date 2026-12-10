// The runtime IG. Loads the display config, checks it against the connected
// monitors and opens one window per channel, until Esc or a window close.
// Each window shows its channel's view of the reference scene (a ground
// grid, the horizon and the sky).
//
//   fovea [--seconds N] [--stats FILE] [--overlay] [--clear | --identify] <config.toml>
//       run; N > 0: exit after N seconds; --stats: write every frame's timing
//       to FILE as CSV; --overlay: show frame timing on the first channel;
//       --clear: clear each window to its
//       channel's colour (red, green, blue, ... in config order) on the GPU
//       instead; --identify: fill them with those colours in software (no
//       GPU needed)
//   fovea --list-monitors     print the monitors and exit
//   fovea --check <config.toml>
//       read and check the config, nothing opened (D-056): exit 0 if good,
//       1 with its errors
//
//   fovea --headless [--frames N] [--dump DIR] [--clear] <config.toml>
//       render every channel offscreen (no display needed), N frames, and
//       write each channel's last frame to DIR/<name>.png; an offscreen
//       config does this without --headless
//   fovea --headless [--seconds S] [--dump DIR] [--stats CSV] <config with [host]>
//       driven by the host, offscreen (D-044): the windows' loop with no
//       windows, for S seconds or until SIGINT or SIGTERM, then each
//       channel's last frame to DIR/<name>.png

#include <algorithm>
#include <array>
#include <atomic>
#include <charconv>
#include <chrono>
#include <csignal>
#include <cstdio>
#include <exception>
#include <filesystem>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

#include "fovea/core/config.hpp"
#include "fovea/core/image_file.hpp"
#include "fovea/core/log.hpp"
#include "fovea/core/observer.hpp"
#include "fovea/core/scene.hpp"
#include "fovea/net/cigi_adapter.hpp"
#include "fovea/net/dis_adapter.hpp"
#include "fovea/net/host_thread.hpp"
#include "fovea/net/poll_thread.hpp"
#include "fovea/net/puff_adapter.hpp"
#include "fovea/platform/monitors.hpp"
#include "fovea/platform/platform.hpp"
#include "fovea/render/frame_loop.hpp"
#include "fovea/render/renderer.hpp"
#include "fovea/render/view.hpp"
#include "fovea/terrain/database.hpp"
#include "fovea/terrain/height_query_thread.hpp"

namespace {

// Each channel's colour, in config order: red, green, blue, then yellow,
// magenta, cyan. tools/check-identify.ps1 reads them from the output.
constexpr std::array<fovea::Rgb8, 6> kColours{
    {{200, 30, 30}, {30, 170, 60}, {40, 80, 220}, {220, 200, 40}, {190, 60, 190}, {40, 190, 200}}};

fovea::Rgb8 colour_of(std::size_t channel) {
    return kColours[channel % kColours.size()];
}

struct Options {
    std::string config;
    double seconds = 0.0;      // 0: until Esc
    std::string stats;         // CSV file for per-frame timing, or empty
    bool headless = false;     // render offscreen, whatever the config's presenter
    std::uint32_t frames = 1;  // headless: frames to draw
    bool frames_given = false;
    std::string dump;  // headless: directory for each channel's PNG
    bool overlay = false;
    bool clear = false;
    bool identify = false;
    bool list_monitors = false;
    bool check = false;  // read and check the config, then exit (D-056)
};

// Longest --seconds accepted: a week, well inside every duration and timeout
// conversion below (an int of milliseconds overflows after 24.8 days).
constexpr double kMaxSeconds = 7.0 * 24.0 * 3600.0;

void print_monitors(const fovea::Platform& platform) {
    std::printf("%zu monitors (%s):\n", platform.monitors().size(),
                platform.video_driver().c_str());
    for (std::size_t i = 0; i < platform.monitors().size(); ++i) {
        const fovea::MonitorInfo& m = platform.monitors()[i];
        std::printf("  %zu: %ux%u at (%d, %d), %.2f Hz, scale %.2f%s  %s\n", i, m.width, m.height,
                    m.x, m.y, m.refresh_hz, m.pixel_density, m.primary ? ", primary" : "",
                    m.name.c_str());
    }
}

void print_views(const fovea::DisplayConfig& config) {
    std::printf("%zu views at %g Hz:\n", config.channels.size(), config.target_hz);
    for (std::size_t i = 0; i < config.channels.size(); ++i) {
        const auto view = fovea::view_from_channel(config.channels[i], config, i);
        const auto& f = view.projection.frustum;
        std::printf("  %-8s monitor %d, render %ux%u, yaw %g, frustum [%g, %g] x [%g, %g]\n",
                    view.name.c_str(), config.channels[i].monitor, view.render_width,
                    view.render_height, view.pose.rotation.yaw_deg, f.left_deg, f.right_deg,
                    f.bottom_deg, f.top_deg);
    }
}

void print_gpu(const fovea::Renderer& r) {
    const fovea::GpuInfo& g = r.gpu();
    std::printf("GPU: %s (%s, %s, Vulkan %u.%u, validation %s)\n", g.name.c_str(), g.driver.c_str(),
                g.discrete ? "discrete" : "not discrete", g.api_major, g.api_minor,
                g.validation ? "on" : "off");
}

// A positive number of seconds up to kMaxSeconds; the whole text must be the
// number.
std::optional<double> parse_seconds(std::string_view text) {
    double v = 0.0;
    const auto [end, ec] = std::from_chars(text.data(), text.data() + text.size(), v);
    // Written as !(in range) so NaN (from "nan") fails: every comparison with
    // it is false. The De Morgan form would accept it.
    // NOLINTNEXTLINE(readability-simplify-boolean-expr)
    if (ec != std::errc{} || end != text.data() + text.size() || !(v > 0.0 && v <= kMaxSeconds)) {
        return std::nullopt;
    }
    return v;
}

std::optional<Options> parse_args(int argc, char** argv) {
    const std::vector<std::string_view> args(argv + 1, argv + argc);
    Options o;
    if (args.size() == 1 && args[0] == "--list-monitors") {
        o.list_monitors = true;
        return o;
    }
    if (args.size() == 2 && args[0] == "--check" && !args[1].starts_with("--")) {
        o.check = true;
        o.config = std::string(args[1]);
        return o;
    }
    for (std::size_t i = 0; i < args.size(); ++i) {
        if (args[i] == "--seconds" && i + 1 < args.size()) {
            const auto s = parse_seconds(args[++i]);
            if (!s) {
                (void)std::fprintf(stderr,
                                   "fovea: --seconds needs a positive number up to %g (a week), "
                                   "got \"%s\"\n",
                                   kMaxSeconds, std::string(args[i]).c_str());
                return std::nullopt;
            }
            o.seconds = *s;
        } else if (args[i] == "--overlay") {
            o.overlay = true;
        } else if (args[i] == "--headless") {
            o.headless = true;
        } else if (args[i] == "--dump" && i + 1 < args.size()) {
            o.dump = std::string(args[++i]);
        } else if (args[i] == "--frames" && i + 1 < args.size()) {
            const std::string_view text = args[++i];
            std::uint32_t n = 0;
            const auto [end, ec] = std::from_chars(text.data(), text.data() + text.size(), n);
            if (ec != std::errc{} || end != text.data() + text.size() || n == 0 || n > 100000) {
                (void)std::fprintf(stderr, "fovea: --frames needs a count from 1 to 100000\n");
                return std::nullopt;
            }
            o.frames = n;
            o.frames_given = true;
        } else if (args[i] == "--stats" && i + 1 < args.size()) {
            o.stats = std::string(args[++i]);
        } else if (args[i] == "--identify" && !o.clear) {
            o.identify = true;
        } else if (args[i] == "--clear" && !o.identify) {
            o.clear = true;
        } else if (!args[i].starts_with("--") && o.config.empty()) {
            o.config = std::string(args[i]);
        } else {
            return std::nullopt;
        }
    }
    if (o.config.empty()) {
        return std::nullopt;
    }
    if ((!o.stats.empty() || o.overlay) && (o.clear || o.identify)) {
        (void)std::fprintf(stderr,
                           "fovea: --stats and --overlay time the scene; they can't be used "
                           "with --clear or --identify\n");
        return std::nullopt;
    }
    return o;
}

int usage() {
    (void)std::fprintf(
        stderr,
        "usage: fovea [--seconds N] [--stats FILE] [--overlay] [--clear | "
        "--identify] <config.toml>\n"
        "       fovea --headless [--frames N] [--dump DIR] [--clear] <config.toml>\n"
        "       fovea --headless [--seconds N] [--dump DIR] [--stats FILE] [--overlay] "
        "<config with [host]>\n"
        "       fovea --list-monitors\n"
        "       fovea --check <config.toml>   (read and check it, then exit)\n");
    return 2;
}

void print_summary(const fovea::FrameSummary& s) {
    std::printf(
        "%llu frames, %llu missed; interval mean %.3f ms, max %.3f ms; CPU work mean "
        "%.3f ms, max %.3f ms\n",
        static_cast<unsigned long long>(s.frames), static_cast<unsigned long long>(s.missed),
        s.interval_mean_ms, s.interval_max_ms, s.work_mean_ms, s.work_max_ms);
    for (std::uint32_t i = 0; i < s.gpu_outputs; ++i) {
        std::printf(
            "  GPU, output %u: mean %.3f ms, max %.3f ms (particles: mean %.3f, max %.3f)\n", i,
            s.gpu_mean_ms[i], s.gpu_max_ms[i], s.particles_mean_ms[i], s.particles_max_ms[i]);
    }
    if (s.tiles_resident_max > 0) {
        std::printf(
            "  terrain: up to %u tiles resident, %llu uploaded; %llu frames drew %llu tiles "
            "coarser than wanted (paging behind)\n",
            s.tiles_resident_max, static_cast<unsigned long long>(s.tile_uploads),
            static_cast<unsigned long long>(s.frames_with_misses),
            static_cast<unsigned long long>(s.tile_misses));
    }
    if (s.entity_frames > 0) {
        std::printf(
            "  host samples at frame start: %.2f ms old on the host's clock, %.2f ms "
            "since they arrived (means)\n",
            s.sample_age_mean_ms, s.recv_age_mean_ms);
    }
    if (s.views_below_ground > 0) {
        std::printf(
            "  %llu view frames had the eye at or below the grid (drawn from just "
            "above it; is [reference_scene] origin's altitude right?)\n",
            static_cast<unsigned long long>(s.views_below_ground));
    }
}

int finish(const fovea::Renderer& r) {
    // Paged terrain tiles that couldn't be used (drawn coarser instead).
    const auto problems = r.terrain_problems();
    if (!problems.empty()) {
        std::printf("Terrain: %zu tiles or models couldn't be paged in:\n", problems.size());
        for (std::size_t i = 0; i < std::min<std::size_t>(problems.size(), 10); ++i) {
            std::printf("  %s\n", problems[i].c_str());
        }
        if (problems.size() > 10) {
            std::printf("  ... and %zu more\n", problems.size() - 10);
        }
    }
    std::printf("%llu validation messages\n",
                static_cast<unsigned long long>(r.validation_messages()));
    return r.validation_messages() == 0 ? 0 : 1;
}

// What the CIGI link did, at exit.
void print_particle_stats(const fovea::PuffAdapterStats& s) {
    const auto n = [](const std::atomic<std::uint64_t>& v) {
        return static_cast<unsigned long long>(v.load(std::memory_order_relaxed));
    };
    std::printf(
        "particles: %llu datagrams (%llu rejected, %llu skipped, %llu lost), %llu records "
        "(%llu late, %llu rejected), %llu origins, %llu sessions; %llu alive at the end\n",
        n(s.datagrams), n(s.rejected), n(s.skipped), n(s.lost), n(s.records), n(s.late),
        n(s.rejected_records), n(s.origins), n(s.sessions), n(s.alive));
    if (n(s.unknown_origin) > 0 || n(s.table_full) > 0 || n(s.origins_full) > 0) {
        std::printf(
            "particles: %llu datagrams before their origin, %llu particles over the capacity, "
            "%llu origins over the table (dropped)\n",
            n(s.unknown_origin), n(s.table_full), n(s.origins_full));
    }
}

// Which [[dis.model]] draws an entity type (D-068: the first that matches),
// or null: none does, so it isn't drawn.
const fovea::RemoteModelConfig* model_for(const std::vector<fovea::RemoteModelConfig>& models,
                                          std::uint64_t type) {
    for (const fovea::RemoteModelConfig& m : models) {
        if ((type & m.mask) == m.value) {
            return &m;
        }
    }
    return nullptr;
}

std::string drawn_with(const std::vector<fovea::RemoteModelConfig>& models, std::uint64_t type) {
    const fovea::RemoteModelConfig* m = model_for(models, type);
    if (m == nullptr) {
        return "no [[dis.model]] matches: not drawn";
    }
    // UTF-8, never the code page's (path::string() can throw on Windows).
    const std::u8string name = m->file.filename().u8string();
    return "drawn with " + std::string(reinterpret_cast<const char*>(name.data()), name.size());
}

// What the DIS link did, at exit (D-066), and every entity type it saw
// (D-069).
void print_dis_stats(const fovea::DisAdapter& adapter,
                     const std::vector<fovea::RemoteModelConfig>& models) {
    const fovea::DisAdapterStats& s = adapter.stats();
    const auto n = [](const std::atomic<std::uint64_t>& v) {
        return static_cast<unsigned long long>(v.load(std::memory_order_relaxed));
    };
    std::printf(
        "DIS: %llu datagrams, %llu PDUs (%llu rejected, %llu of other exercises, %llu of other "
        "versions, %llu of other types), %llu Entity State and %llu Entity State Update applied "
        "(%llu stale, %llu updates before a state), %llu deactivated, %llu timed out; %llu "
        "alive at the end\n",
        n(s.datagrams), n(s.pdus), n(s.rejected), n(s.other_exercise), n(s.other_version),
        n(s.other_types), n(s.entity_states), n(s.updates), n(s.stale), n(s.unknown_updates),
        n(s.deactivated), n(s.timed_out), n(s.alive));
    if (n(s.table_full) > 0) {
        std::printf("DIS: %llu entities over the capacity (dropped)\n", n(s.table_full));
    }
    const auto types = adapter.types_seen();
    if (!types.empty()) {
        std::printf("DIS: %zu entity type(s) seen:\n", types.size());
    }
    for (const fovea::DisTypeSeen& t : types) {
        std::printf("  %s: %llu entit%s (first %s), %s\n", fovea::dis::type_text(t.type).c_str(),
                    static_cast<unsigned long long>(t.entities), t.entities == 1 ? "y" : "ies",
                    fovea::dis::entity_text(t.first_entity).c_str(),
                    drawn_with(models, t.type).c_str());
    }
    if (n(s.reports_failed) > 0) {
        std::printf("DIS: %llu new-type report(s) failed\n", n(s.reports_failed));
    }
    if (n(s.types_unlisted) > 0) {
        std::printf("DIS: %llu entities of types past the %zu listed\n", n(s.types_unlisted),
                    fovea::DisAdapter::kMaxTypesSeen);
    }
}

void print_host_stats(const fovea::CigiAdapter& adapter) {
    const fovea::CigiAdapterStats& s = adapter.stats();
    std::printf(
        "CIGI: %llu messages (%llu rejected, %llu in Reset/Standby), %llu entity "
        "updates, %llu Start of Frame sent (%llu not)\n",
        static_cast<unsigned long long>(s.messages),
        static_cast<unsigned long long>(s.rejected_messages) +
            static_cast<unsigned long long>(s.truncated_messages),
        static_cast<unsigned long long>(s.ignored_in_standby),
        static_cast<unsigned long long>(s.entity_updates),
        static_cast<unsigned long long>(s.frames_reported),
        static_cast<unsigned long long>(s.frames_unreported));
    if (s.stale_messages > 0 || s.frames_coalesced > 0) {
        std::printf(
            "CIGI: %llu messages out of order (dropped), %llu Start of Frame skipped "
            "after stalls\n",
            static_cast<unsigned long long>(s.stale_messages),
            static_cast<unsigned long long>(s.frames_coalesced));
    }
    if (s.hat_hot_requests > 0) {
        std::printf(
            "CIGI: %llu HAT/HOT requests, %llu answers (%llu invalid), %llu lost, %llu periodic "
            "over the table's %zu\n",
            static_cast<unsigned long long>(s.hat_hot_requests),
            static_cast<unsigned long long>(s.hat_hot_answers),
            static_cast<unsigned long long>(s.hat_hot_invalid),
            static_cast<unsigned long long>(s.hat_hot_dropped),
            static_cast<unsigned long long>(s.hat_hot_periodic_full),
            fovea::CigiAdapter::kMaxPeriodicHatHot);
    }
    if (s.attached_entities > 0 || s.entity_table_full > 0) {
        std::printf(
            "CIGI: %llu attached-entity updates not applied yet, %llu entities over the "
            "table's %zu\n",
            static_cast<unsigned long long>(s.attached_entities),
            static_cast<unsigned long long>(s.entity_table_full), fovea::kMaxEntities);
    }
}

// The config's terrain database, if any (milestone 3 steps 5 and 6): its
// roots loaded now, the rest paged in as views want them. False, after
// saying why, if it can't be used.
bool load_terrain(fovea::Renderer& renderer, const fovea::DisplayConfig& config) {
    if (!config.terrain) {
        return true;
    }
    const fovea::TerrainConfig& t = *config.terrain;
    std::unique_ptr<fovea::TerrainDatabase> db;
    const auto opened = fovea::TerrainDatabase::open(t.database, db);
    if (!db) {
        (void)std::fprintf(stderr, "fovea: cannot open the terrain database %s\n",
                           t.database.string().c_str());
        for (const auto& e : opened.errors) {
            (void)std::fprintf(stderr, "  %s\n", e.c_str());
        }
        return false;
    }
    if (!db->manifest().frame) {
        (void)std::fprintf(stderr,
                           "fovea: %s was compiled before D-037: its NAD83(2011) is taken as "
                           "WGS-84, about a metre off; recompile it\n",
                           t.database.string().c_str());
    }
    fovea::TerrainOptions options;
    options.max_level = t.max_level;
    options.pixel_error = t.pixel_error;
    options.max_tiles = t.max_tiles;
    options.budget_bytes = static_cast<std::size_t>(t.budget_mb) << 20;
    options.entity_models = config.entity_models;
    if (config.dis) {
        options.remote_models = config.dis->models;
    }
    const fovea::TerrainLoad load = renderer.load_terrain(std::move(db), options);
    std::printf("Terrain: %s, %zu root tiles (%.2f GB) in %.1f s; the rest paged\n",
                t.database.string().c_str(), load.tiles, static_cast<double>(load.bytes) / 1e9,
                load.seconds);
    const std::size_t entity_models = config.entity_models.size();
    // Remote models load once a file (D-070): the distinct files.
    std::size_t remote_models = 0;
    if (config.dis) {
        const auto& m = config.dis->models;
        for (std::size_t i = 0; i < m.size(); ++i) {
            bool first = true;
            for (std::size_t j = 0; j < i; ++j) {
                first = first && m[j].file != m[i].file;
            }
            remote_models += first ? 1U : 0U;
        }
    }
    const std::size_t remote_patterns = config.dis ? config.dis->models.size() : 0;
    if (load.placements > 0) {
        std::printf("  %zu placements of %zu models, loaded as they're paged in\n", load.placements,
                    load.models - std::min(load.models, entity_models + remote_models));
    }
    if (entity_models > 0 && load.models >= entity_models) {
        std::printf("  %zu entity model(s), for observer views (D-059)\n", entity_models);
    }
    if (remote_models > 0 && load.models >= entity_models + remote_models) {
        std::printf("  %zu DIS model(s) for %zu entity type pattern(s), for every view (D-068)\n",
                    remote_models, remote_patterns);
    }
    if (load.lights > 0) {
        std::printf("  %zu airport lights\n", load.lights);
    }
    const std::size_t shown = std::min<std::size_t>(load.problems.size(), 10);
    for (std::size_t i = 0; i < shown; ++i) {
        std::printf("  %s\n", load.problems[i].c_str());
    }
    if (load.problems.size() > shown) {
        std::printf("  ... and %zu more\n", load.problems.size() - shown);
    }
    return true;
}

fovea::RendererOptions renderer_options(const fovea::DisplayConfig& config) {
    fovea::RendererOptions r;
    r.msaa = config.msaa;
    r.frame_rate_hz = config.target_hz;
    if (config.particles) {
        const fovea::ParticlesConfig& p = *config.particles;
        r.particle_capacity = p.capacity;
        r.particle_look.extinction_m2_per_kg = static_cast<float>(p.extinction_m2_per_kg);
        r.particle_look.albedo = {static_cast<float>(p.albedo[0]), static_cast<float>(p.albedo[1]),
                                  static_cast<float>(p.albedo[2])};
        if (p.ground_albedo) {
            r.particle_look.ground_albedo = {static_cast<float>((*p.ground_albedo)[0]),
                                             static_cast<float>((*p.ground_albedo)[1]),
                                             static_cast<float>((*p.ground_albedo)[2])};
        }
        r.particle_look.forward_scattering = static_cast<float>(p.forward_scattering);
        r.particle_look.detail = static_cast<float>(p.detail);
        r.particle_look.detail_size = static_cast<float>(p.detail_size);
        r.particle_look.swirl = static_cast<float>(p.swirl);
        r.particle_look.erosion = static_cast<float>(p.erosion);
        r.particle_look.fade = std::chrono::duration<float>(static_cast<float>(p.fade_s));
        r.particle_quality.self_shadowing = p.self_shadowing;
        r.particle_quality.slices = p.slices;
        r.particle_quality.light_buffer = p.light_buffer;
        r.particle_quality.half_resolution = p.half_resolution;
        r.particle_quality.volume = p.volume;
    }
    return r;
}

// The date, time, visibility and weather as config sets them (milestone 6,
// D-029), the clock started at `at` when time runs; the layers' sea-level
// heights made ellipsoidal with the geoid's height ([host]'s, as the host's
// altitudes are).
fovea::EnvironmentState environment_state(const fovea::EnvironmentConfig& e, fovea::LocalTime at,
                                          double geoid_height_m) {
    fovea::EnvironmentState s;
    s.julian_date = fovea::julian_date(e.year, e.month, e.day, e.utc_seconds);
    s.set_at = at;
    s.time_runs = e.time_runs;
    s.visibility_m = e.visibility_m;
    s.air_temperature_c = e.air_temperature_c;
    s.air_temperature_range_k = e.air_temperature_range_k;
    s.relative_humidity_pct = e.relative_humidity_pct;
    s.surface_wind_mps = e.surface_wind_mps;
    for (fovea::WeatherLayer layer : e.layers) {
        layer.base_m += geoid_height_m;
        (void)s.layers.push_back(layer);
    }
    return s;
}

// Headless: every channel rendered offscreen, with no windows or display
// (the offscreen presenter, or --headless with any config). Draws the given
// number of frames, prints the colour read back from the middle of each
// channel, and with --dump writes each channel's last frame as <name>.png.
int run_headless(const Options& options, const fovea::DisplayConfig& config) {
    // Before rendering anything: a bad directory fails at once.
    if (!options.dump.empty()) {
        std::error_code ec;
        std::filesystem::create_directories(options.dump, ec);
        if (ec || !std::filesystem::is_directory(options.dump)) {
            (void)std::fprintf(stderr, "fovea: cannot make the directory %s: %s\n",
                               options.dump.c_str(),
                               ec ? ec.message().c_str() : "a file is in the way");
            return 1;
        }
    }
    print_views(config);
    std::vector<fovea::OffscreenOutput> outputs;
    std::vector<fovea::Rgb8> clears;
    for (std::size_t i = 0; i < config.channels.size(); ++i) {
        outputs.push_back({config.channels[i].render_width, config.channels[i].render_height});
        clears.push_back(colour_of(i));
    }
    const auto renderer = fovea::Renderer::offscreen(outputs, renderer_options(config));
    print_gpu(*renderer);
    if (!options.clear && !load_terrain(*renderer, config)) {
        return 1;
    }
    const auto views = fovea::reference_scene_views(config);
    const fovea::EnvironmentState environment = environment_state(
        config.environment, fovea::now(), config.host ? config.host->geoid_height_m : 0.0);
    renderer->set_visibility(environment.visibility_m);
    renderer->set_surface_weather(environment);
    renderer->set_weather(environment.layers.span());
    for (std::uint32_t f = 0; f < options.frames; ++f) {
        renderer->set_sky(fovea::sky_bodies(fovea::julian_date_at(environment, fovea::now())));
        if (options.clear) {
            renderer->draw_clear_frame(clears);
        } else {
            renderer->draw_scene_frame(views);
        }
    }
    for (std::uint32_t i = 0; i < renderer->output_count(); ++i) {
        const auto& o = outputs[i];
        fovea::RgbaImage image{o.width, o.height, renderer->read_back_rgba(i)};
        const std::size_t mid =
            (static_cast<std::size_t>(o.height / 2) * o.width + o.width / 2) * 4;
        std::printf("  offscreen \"%s\": %ux%u, middle rgb(%u,%u,%u)\n",
                    config.channels[i].name.c_str(), o.width, o.height, image.pixels[mid],
                    image.pixels[mid + 1], image.pixels[mid + 2]);
        if (!options.dump.empty()) {
            const auto file =
                std::filesystem::path(options.dump) / (config.channels[i].name + ".png");
            if (!fovea::write_png(file, image)) {
                (void)std::fprintf(stderr, "fovea: cannot write %s\n", file.string().c_str());
                return 1;
            }
            std::printf("  wrote %s\n", file.string().c_str());
        }
    }
    return finish(*renderer);
}

// Waits up to `timeout_ms` (-1: until something happens) for what ends a
// run: a window closed, or headless a signal. True: stop.
using WaitFn = std::function<bool(int timeout_ms)>;

// D-057: the observer's camera, if any channel is one (the first's start;
// one camera a process, every observer channel looking through it).
std::unique_ptr<fovea::ObserverControls> observer_controls(const fovea::DisplayConfig& config) {
    for (const fovea::ChannelConfig& c : config.channels) {
        if (c.observer) {
            return std::make_unique<fovea::ObserverControls>(*c.observer);
        }
    }
    return nullptr;
}

// The keyboard and mouse steering it: the arrows round and up, page up and
// down or + and - in and out, a drag round and up, the wheel in and out;
// 1, 2, 3 the modes (orbit, tether, top down); Home or R back to the start
// (and to its own entity); Tab and Shift+Tab the next and previous of the
// other simulations' entities to watch, nearest first (D-071).
void steer(fovea::ObserverControls& o, const fovea::ViewInput& in) {
    constexpr double kTurnDps = 60.0;    // the arrows
    constexpr double kZoomPerS = 1.0;    // e^1 a second
    constexpr double kDragDeg = 0.3;     // a pixel's drag
    constexpr double kWheelLog = -0.15;  // a notch away: nearer
    const auto axis = [](bool plus, bool minus) {
        return (plus ? 1.0 : 0.0) - (minus ? 1.0 : 0.0);
    };
    o.set_rates({kTurnDps * axis(in.right, in.left), kTurnDps * axis(in.up, in.down),
                 kZoomPerS * axis(in.page_down || in.minus, in.page_up || in.plus)});
    if (in.drag_x != 0.0 || in.drag_y != 0.0 || in.wheel != 0.0) {
        o.nudge(kDragDeg * in.drag_x, kDragDeg * in.drag_y, kWheelLog * in.wheel);
    }
    if (in.digit >= 1 && in.digit <= 3) {
        o.request_mode(static_cast<fovea::ObserverMode>(in.digit - 1));
    }
    if (in.home) {
        o.request_reset();
    }
    if (in.target != 0) {
        o.request_target(in.target);
    }
}

// The scene drawn on the render thread at a fixed rate from the latest scene
// state, with the host's links (CIGI, HAT/HOT, particles) and the stats, on
// windows or offscreen alike, until the time limit, `wait` says stop, or a
// thread fails. The exit code.
int run_loop(const Options& options, const fovea::DisplayConfig& config, fovea::Renderer& renderer,
             std::span<const fovea::SceneView> views, const fovea::ViewRig& rig,
             const WaitFn& wait) {
    fovea::Renderer* const r = &renderer;
    using Clock = std::chrono::steady_clock;
    const auto deadline = Clock::now() + std::chrono::duration_cast<Clock::duration>(
                                             std::chrono::duration<double>(options.seconds));
    const bool timed = options.seconds > 0.0;
    // The scene on the render thread (step 7): a fixed-rate loop drawing the
    // latest scene state, while this (main) thread handles window events.
    auto scene_state = std::make_unique<fovea::SceneState>();
    // Config's environment until a host sets it: the host adapter edits the
    // same working copy.
    scene_state->edit().environment = environment_state(
        config.environment, fovea::now(), config.host ? config.host->geoid_height_m : 0.0);
    scene_state->publish();
    // Declared before the logger, so the logger stops (flushing) before the
    // file closes, whichever way this function exits.
    std::unique_ptr<std::FILE, int (*)(std::FILE*)> stats_file(nullptr, &std::fclose);
    std::unique_ptr<fovea::Logger> stats;
    // The host link (milestone 2): the network thread receives the host's
    // messages into the scene state and sends a Start of Frame for each of
    // the loop's frames. Declared before the loop, so the loop stops first.
    std::unique_ptr<fovea::FrameStartRing> frame_starts;
    // HAT/HOT (Integration 1 step 3, D-036): the query thread, with its own
    // reader of the database. Declared before the host link, so it stops
    // after the network thread that asks it.
    std::unique_ptr<fovea::TerrainDatabase> query_db;
    std::unique_ptr<fovea::DatabaseTerrain> query_terrain;
    std::unique_ptr<fovea::HeightQueries> height_queries;
    std::unique_ptr<fovea::HeightQueryThread> query_thread;
    std::unique_ptr<fovea::CigiAdapter> host_adapter;
    std::unique_ptr<fovea::HostThread> host_thread;
    std::unique_ptr<fovea::ParticleState> particle_state;
    std::unique_ptr<fovea::PuffAdapter> puff_adapter;
    std::unique_ptr<fovea::PollThread> puff_thread;
    std::unique_ptr<fovea::RemoteEntityState> remote_state;
    std::unique_ptr<fovea::DisAdapter> dis_adapter;
    std::unique_ptr<fovea::PollThread> dis_thread;
    std::unique_ptr<fovea::FrameLoop> loop;
    if (!options.stats.empty()) {
        stats_file.reset(std::fopen(options.stats.c_str(), "w"));
        if (stats_file == nullptr) {
            (void)std::fprintf(stderr, "fovea: cannot write %s\n", options.stats.c_str());
            return 1;
        }
        stats = std::make_unique<fovea::Logger>(std::size_t{16384});
        stats->start(fovea::make_text_sink(stats_file.get()));
    }
    fovea::FrameLoopOptions loop_options{config.target_hz};
    if (options.overlay) {
        r->enable_overlay(0);  // the first channel: the debug channel
        loop_options.overlay = true;
    }
    if (config.host) {
        const fovea::HostConfig& h = *config.host;
        fovea::CigiAdapterOptions host_options;
        host_options.port = h.port;
        host_options.address = h.listen_address.value_or(0);
        if (h.host_address) {
            host_options.host = fovea::UdpEndpoint{*h.host_address, h.host_port};
        }
        if (h.host_port != 0) {
            host_options.host_port = h.host_port;
        }
        host_options.byte_order = h.byte_order == fovea::HostByteOrder::network
                                      ? fovea::cigi::ByteOrder::network
                                      : fovea::cigi::ByteOrder::native;
        host_options.geoid_height_m = h.geoid_height_m;
        host_options.environment = scene_state->edit().environment;
        // Without a database (or with one that won't open: load_terrain
        // said why), every HAT/HOT request is answered invalid.
        if (config.terrain && !options.clear) {
            (void)fovea::TerrainDatabase::open(config.terrain->database, query_db);
        }
        if (query_db) {
            query_terrain = std::make_unique<fovea::DatabaseTerrain>(*query_db);
            height_queries = std::make_unique<fovea::HeightQueries>();
            query_thread =
                std::make_unique<fovea::HeightQueryThread>(*query_terrain, *height_queries);
            query_thread->start();
            host_options.heights = height_queries.get();
        }
        frame_starts = std::make_unique<fovea::FrameStartRing>();
        try {
            host_adapter = std::make_unique<fovea::CigiAdapter>(host_options, frame_starts.get());
        } catch (const std::runtime_error& e) {
            (void)std::fprintf(stderr, "fovea: CIGI on UDP port %u: %s\n", unsigned{h.port},
                               e.what());
            return 1;
        }
        std::string reply_to = "the host's address and port, once it sends";
        if (host_options.host) {
            reply_to = fovea::format_endpoint(*host_options.host);
        } else if (h.host_port != 0) {
            reply_to =
                "port " + std::to_string(h.host_port) + " at the host's address, once it sends";
        }
        std::printf(
            "CIGI 3.3: listening on %s (receive buffer %zu KB); Start of Frame to %s, in %s "
            "byte order\n",
            fovea::format_endpoint({host_options.address, host_adapter->port()}).c_str(),
            host_adapter->receive_buffer_bytes() / 1024, reply_to.c_str(),
            h.byte_order == fovea::HostByteOrder::network ? "network" : "native");
        loop_options.frame_starts = frame_starts.get();
        loop_options.rig = &rig;
        host_thread = std::make_unique<fovea::HostThread>(*host_adapter, *scene_state);
        host_thread->start();
    }
    if (config.particles) {
        // D-039: received, kept and counted here; drawn by the renderer (D-040).
        const fovea::ParticlesConfig& pc = *config.particles;
        particle_state = std::make_unique<fovea::ParticleState>(pc.capacity);
        fovea::PuffAdapterOptions puff_options;
        puff_options.port = pc.port;
        puff_options.address = pc.listen_address.value_or(0);
        puff_options.group = pc.group.value_or(0);
        puff_options.geoid_height_m = config.host ? config.host->geoid_height_m : 0.0;
        puff_options.fade = std::chrono::duration<float>(static_cast<float>(pc.fade_s));
        try {
            puff_adapter = std::make_unique<fovea::PuffAdapter>(puff_options, *particle_state);
        } catch (const std::runtime_error& e) {
            (void)std::fprintf(stderr, "fovea: particles on UDP port %u: %s\n", unsigned{pc.port},
                               e.what());
            return 1;
        }
        std::printf(
            "particles: listening on %s%s%s (receive buffer %zu KB), up to %u kept\n",
            fovea::format_endpoint({pc.group ? 0U : puff_options.address, puff_adapter->port()})
                .c_str(),
            pc.group ? ", group " : "",
            pc.group ? fovea::format_endpoint({*pc.group, puff_adapter->port()}).c_str() : "",
            puff_adapter->receive_buffer_bytes() / 1024, unsigned{pc.capacity});
        puff_thread =
            std::make_unique<fovea::PollThread>([a = puff_adapter.get()] { return a->poll(); });
        puff_thread->start();
        loop_options.particles = particle_state.get();
    }
    // The [[dis.model]] tables, for the DIS reports (D-069).
    const std::vector<fovea::RemoteModelConfig> remote_model_list =
        config.dis ? config.dis->models : std::vector<fovea::RemoteModelConfig>{};
    if (config.dis) {
        // D-066: other simulations' entities, received and kept here.
        const fovea::DisConfig& dc = *config.dis;
        remote_state = std::make_unique<fovea::RemoteEntityState>(dc.capacity);
        fovea::DisAdapterOptions dis_options;
        dis_options.port = dc.port;
        dis_options.address = dc.listen_address.value_or(0);
        dis_options.group = dc.group.value_or(0);
        dis_options.exercise = dc.exercise;
        dis_options.timeout = std::chrono::milliseconds(std::llround(dc.timeout_s * 1000.0));
        dis_options.stationary_timeout =
            std::chrono::milliseconds(std::llround(dc.stationary_timeout_s * 1000.0));
        // D-069: each entity type as it's first seen, and what draws it.
        dis_options.on_new_type = [models = dc.models](const fovea::DisTypeSeen& t) {
            std::printf("DIS: a new entity type, %s (entity %s): %s\n",
                        fovea::dis::type_text(t.type).c_str(),
                        fovea::dis::entity_text(t.first_entity).c_str(),
                        drawn_with(models, t.type).c_str());
            (void)std::fflush(stdout);
        };
        try {
            dis_adapter = std::make_unique<fovea::DisAdapter>(dis_options, *remote_state);
        } catch (const std::runtime_error& e) {
            (void)std::fprintf(stderr, "fovea: DIS on UDP port %u: %s\n", unsigned{dc.port},
                               e.what());
            return 1;
        }
        std::printf(
            "DIS: exercise %u, listening on %s%s%s (receive buffer %zu KB), up to %u entities\n",
            unsigned{dc.exercise},
            fovea::format_endpoint({dc.group ? 0U : dis_options.address, dis_adapter->port()})
                .c_str(),
            dc.group ? ", group " : "",
            dc.group ? fovea::format_endpoint({*dc.group, dis_adapter->port()}).c_str() : "",
            dis_adapter->receive_buffer_bytes() / 1024, unsigned{dc.capacity});
        dis_thread =
            std::make_unique<fovea::PollThread>([a = dis_adapter.get()] { return a->poll(); });
        dis_thread->start();
        loop_options.remote_entities = remote_state.get();
        // D-071: the observer's label (what it watches), on its channel's
        // overlay: the debug overlay's own output if it's there, else one
        // of its own (an overlay is one output).
        // Headless, nobody steers it: no label in the dumped images.
        if (rig.observer != nullptr && !options.headless) {
            std::uint32_t at = 0;
            while (at < config.channels.size() && !config.channels[at].observer) {
                ++at;
            }
            if (options.overlay && at != 0) {
                std::printf(
                    "DIS: the observer's label not shown: --overlay is on channel 0, "
                    "the observer on channel %u\n",
                    at);
            } else {
                if (!options.overlay) {
                    r->enable_overlay(at);
                }
                loop_options.observer_label = true;
            }
        }
    }
    loop = std::make_unique<fovea::FrameLoop>(*r, *scene_state, views, loop_options, stats.get());
    loop->start();

    for (;;) {
        if (timed && Clock::now() >= deadline) {
            break;
        }
        // Rendering runs on its own thread; wake for events, or at least
        // every 100 ms to check the time limit and the threads' health.
        if (loop->failed() || (host_thread && host_thread->failed()) ||
            (query_thread && query_thread->failed()) || (puff_thread && puff_thread->failed()) ||
            (dis_thread && dis_thread->failed())) {
            break;  // stop() below rethrows what went wrong
        }
        int timeout_ms = 100;
        if (timed) {
            const auto left =
                std::chrono::duration_cast<std::chrono::milliseconds>(deadline - Clock::now());
            timeout_ms = static_cast<int>(std::clamp<std::int64_t>(left.count(), 0, 100));
        }
        if (wait(timeout_ms)) {
            break;
        }
    }
    // Both threads stop, and both report, before either failure is
    // rethrown (the render thread's first).
    std::exception_ptr render_error;
    try {
        loop->stop();
    } catch (...) {
        render_error = std::current_exception();
    }
    // Stopped first, so its counts print whatever else failed; its error
    // is rethrown after the render and network threads' (exit 1).
    std::exception_ptr particle_error;
    if (puff_thread) {
        try {
            puff_thread->stop();
        } catch (...) {
            particle_error = std::current_exception();
        }
        print_particle_stats(puff_adapter->stats());
    }
    std::exception_ptr dis_error;
    if (dis_thread) {
        try {
            dis_thread->stop();
        } catch (...) {
            dis_error = std::current_exception();
        }
        print_dis_stats(*dis_adapter, remote_model_list);
    }
    if (host_thread) {
        std::exception_ptr host_error;
        try {
            host_thread->stop();
        } catch (...) {
            host_error = std::current_exception();
        }
        if (query_thread) {
            try {
                query_thread->stop();
            } catch (const std::exception& e) {
                (void)std::fprintf(stderr, "fovea: the HAT/HOT query thread failed: %s\n",
                                   e.what());
            } catch (...) {
                (void)std::fprintf(stderr, "fovea: the HAT/HOT query thread failed\n");
            }
        }
        print_host_stats(*host_adapter);
        if (host_error && !render_error) {
            std::rethrow_exception(host_error);
        }
        if (host_error) {
            try {
                std::rethrow_exception(host_error);
            } catch (const std::exception& e) {
                (void)std::fprintf(stderr, "fovea: the network thread failed too: %s\n", e.what());
            }
        }
    }
    if (render_error) {
        std::rethrow_exception(render_error);
    }
    if (dis_error) {
        std::rethrow_exception(dis_error);  // a failed DIS thread stopped the IG
    }
    if (particle_error) {
        std::rethrow_exception(particle_error);  // a failed particle thread stopped the IG
    }
    if (stats) {
        stats->stop();
        if (stats->dropped() > 0) {
            std::printf("stats: %llu records dropped\n",
                        static_cast<unsigned long long>(stats->dropped()));
        }
    }
    print_summary(loop->summary());
    if (r->overlay_skipped_frames() > 0) {
        std::printf("overlay: left out of %llu frames (a texture upload was pending)\n",
                    static_cast<unsigned long long>(r->overlay_skipped_frames()));
    }
    return finish(*r);
}

// Headless with a host (D-044): the host's loop offscreen, as on windows,
// for --seconds or until SIGINT or SIGTERM; then, with --dump, each
// channel's last frame as <name>.png. For a host's tests: what the IG drew
// for the host's last pose, with no display.
std::atomic<bool> g_stop_requested{false};
extern "C" void request_stop(int /*signal*/) {
    g_stop_requested.store(true);
}

int run_headless_host(const Options& options, const fovea::DisplayConfig& config) {
    if (!options.dump.empty()) {
        std::error_code ec;
        std::filesystem::create_directories(options.dump, ec);
        if (ec || !std::filesystem::is_directory(options.dump)) {
            (void)std::fprintf(stderr, "fovea: cannot make the directory %s: %s\n",
                               options.dump.c_str(),
                               ec ? ec.message().c_str() : "a file is in the way");
            return 1;
        }
    }
    print_views(config);
    std::vector<fovea::OffscreenOutput> outputs;
    outputs.reserve(config.channels.size());
    for (const fovea::ChannelConfig& ch : config.channels) {
        outputs.push_back({ch.render_width, ch.render_height});
    }
    const auto renderer = fovea::Renderer::offscreen(outputs, renderer_options(config));
    print_gpu(*renderer);
    if (!load_terrain(*renderer, config)) {
        return 1;
    }
    const std::vector<fovea::SceneView> views = fovea::reference_scene_views(config);
    const std::vector<fovea::ViewDesc> view_descs = fovea::views_from_config(config);
    const auto observer = observer_controls(config);
    const fovea::ViewRig rig{view_descs, config.reference_scene,
                             config.host ? config.host->geoid_height_m : 0.0, observer.get()};
    (void)std::signal(SIGINT, request_stop);
    (void)std::signal(SIGTERM, request_stop);
    std::printf("Headless, driven by the host: %s.\n",
                options.seconds > 0.0 ? "until --seconds" : "until SIGINT or SIGTERM");
    (void)std::fflush(stdout);
    const int code = run_loop(options, config, *renderer, views, rig, [](int timeout_ms) {
        std::this_thread::sleep_for(std::chrono::milliseconds(std::max(timeout_ms, 1)));
        return g_stop_requested.load();
    });
    if (options.dump.empty() || code != 0) {
        return code;  // a run that failed (said above) has nothing to show
    }
    if (renderer->frames_drawn() == 0) {
        (void)std::fprintf(stderr, "fovea: no frame was drawn, so none is written\n");
        return 1;
    }
    for (std::uint32_t i = 0; i < renderer->output_count(); ++i) {
        const auto& o = outputs[i];
        const fovea::RgbaImage image{o.width, o.height, renderer->read_back_rgba(i)};
        const auto file = std::filesystem::path(options.dump) / (config.channels[i].name + ".png");
        if (!fovea::write_png(file, image)) {
            (void)std::fprintf(stderr, "fovea: cannot write %s\n", file.string().c_str());
            return 1;
        }
        std::printf("  wrote %s\n", file.string().c_str());
    }
    return code;
}

// One window per channel on its own monitor (the multi_swapchain presenter).
int run_windows(const Options& options, const fovea::DisplayConfig& config) {
    fovea::Platform platform;
    print_monitors(platform);
    const auto problems = fovea::check_monitors(config, platform.monitors());
    if (!problems.empty()) {
        for (const auto& p : problems) {
            (void)std::fprintf(stderr, "%s: %s\n", options.config.c_str(), p.c_str());
        }
        return 1;
    }

    print_views(config);
    std::vector<fovea::Window> windows;
    for (const fovea::ChannelConfig& ch : config.channels) {
        windows.push_back(
            platform.create_window({"Fovea - " + ch.name, static_cast<std::uint32_t>(ch.monitor),
                                    true, 0, 0, !options.identify}));
        const fovea::Window& w = windows.back();
        const auto size = w.pixel_size();
        const int on = w.current_monitor();
        const fovea::Rgb8 c = colour_of(windows.size() - 1);
        if (options.identify || options.clear) {
            std::printf("  window \"%s\": on monitor %d, %ux%u px, %s rgb(%u,%u,%u)\n",
                        ch.name.c_str(), on, size.width, size.height,
                        options.identify ? "identify" : "clear", c.r, c.g, c.b);
        } else {
            std::printf("  window \"%s\": on monitor %d, %ux%u px, scene\n", ch.name.c_str(), on,
                        size.width, size.height);
        }
        // The window manager has the last word on placement; a channel shown
        // on the wrong screen must not go unnoticed.
        if (on != ch.monitor) {
            (void)std::fprintf(stderr,
                               "fovea: channel \"%s\" should be on monitor %d, but its window "
                               "is on monitor %d\n",
                               ch.name.c_str(), ch.monitor, on);
            return 1;
        }
    }

    // Vulkan: one swapchain per window, showing the channel's view of the
    // scene (or, with --clear, its colour). With --identify, the windows are
    // filled in software instead.
    std::unique_ptr<fovea::Renderer> renderer;
    std::vector<fovea::Rgb8> clears;
    const std::vector<fovea::SceneView> views = fovea::reference_scene_views(config);
    // With a host, the views ride its entities (each channel's entity, at its
    // eye offset and rotation), recomputed every frame.
    const std::vector<fovea::ViewDesc> view_descs = fovea::views_from_config(config);
    const auto observer = observer_controls(config);
    const fovea::ViewRig rig{view_descs, config.reference_scene,
                             config.host ? config.host->geoid_height_m : 0.0, observer.get()};
    const auto draw = [&] {
        return options.clear ? renderer->draw_clear_frame(clears)
                             : renderer->draw_scene_frame(views);
    };
    if (!options.identify) {
        std::vector<fovea::WindowOutput> outputs;
        for (std::size_t i = 0; i < windows.size(); ++i) {
            const fovea::ChannelConfig& ch = config.channels[i];
            outputs.push_back({&windows[i], ch.present_mode, ch.render_width, ch.render_height});
            clears.push_back(colour_of(i));
        }
        renderer = fovea::Renderer::for_windows(platform, outputs, renderer_options(config));
        print_gpu(*renderer);
        if (!options.clear && !load_terrain(*renderer, config)) {
            return 1;
        }
        std::printf("Pacing: %s\n", renderer->has_present_wait()
                                        ? "present wait (each frame starts after a vsync)"
                                        : "FIFO blocking (no present wait support)");
        (void)draw();
    }
    const auto paint = [&] {
        for (std::size_t i = 0; options.identify && i < windows.size(); ++i) {
            const fovea::Rgb8 c = colour_of(i);
            if (!windows[i].fill(c.r, c.g, c.b)) {
                (void)std::fprintf(stderr, "fovea: cannot fill window %zu\n", i);
            }
        }
    };
    paint();
    if (options.identify) {
        std::printf("Identifying: red, green, blue, yellow, magenta, cyan in config order.\n");
    }
    std::printf("Esc or close a window to quit.\n");
    (void)std::fflush(stdout);

    if (renderer && !options.clear) {
        return run_loop(options, config, *renderer, views, rig, [&](int timeout_ms) {
            const fovea::EventSummary e = platform.wait_events(timeout_ms);
            if (observer) {
                steer(*observer, e.input);
            }
            return e.quit;
        });
    }
    using Clock = std::chrono::steady_clock;
    const auto deadline = Clock::now() + std::chrono::duration_cast<Clock::duration>(
                                             std::chrono::duration<double>(options.seconds));
    const bool timed = options.seconds > 0.0;
    std::uint64_t frames = 0;
    for (;;) {
        if (timed && Clock::now() >= deadline) {
            break;
        }
        if (renderer) {
            // --clear: draw continuously; FIFO presentation paces the loop
            // at the display rate.
            if (platform.poll_events().quit) {
                break;
            }
            if (draw() == 0) {
                // Nothing drawable (every window minimized, or swapchains
                // being rebuilt): nothing paced the frame, so sleep for
                // about one instead of spinning.
                if (platform.wait_events(16).quit) {
                    break;
                }
                continue;
            }
            ++frames;
            continue;
        }
        // Software fill: sleep until an event or the time limit, repainting
        // only when the window system asks.
        int timeout_ms = -1;
        if (timed) {
            const auto left =
                std::chrono::duration_cast<std::chrono::milliseconds>(deadline - Clock::now());
            timeout_ms = static_cast<int>(std::max<std::int64_t>(left.count(), 0));
        }
        const auto events = platform.wait_events(timeout_ms);
        if (events.quit) {
            break;
        }
        if (events.exposed) {
            paint();
        }
    }
    if (renderer) {
        std::printf("%llu frames\n", static_cast<unsigned long long>(frames));
        return finish(*renderer);
    }
    return 0;
}

int run(const Options& options) {
    if (options.list_monitors) {
        const fovea::Platform platform;
        print_monitors(platform);
        return 0;
    }
    const auto result = fovea::load_display_config(options.config);
    if (!result.config) {
        for (const auto& e : result.errors) {
            (void)std::fprintf(stderr, "%s\n", e.to_string().c_str());
        }
        return 1;
    }
    const fovea::DisplayConfig& config = *result.config;
    if (options.check) {
        // D-056: the file read and every key checked, nothing opened (no
        // display, GPU, database or socket: the monitors, the database and
        // the ports are checked when it starts).
        std::printf("%s is good: %zu channel(s)%s%s%s\n", options.config.c_str(),
                    config.channels.size(), config.host ? ", a host" : "",
                    config.particles ? ", particles" : "", config.dis ? ", DIS" : "");
        return 0;
    }
    if (options.headless || config.presenter == fovea::PresenterKind::offscreen) {
        // With a host, the host drives it (D-044): its loop, offscreen, for
        // --seconds or until a signal, the last frames written with --dump.
        if (config.host && !options.clear) {
            if (options.identify || options.frames_given) {
                (void)std::fprintf(stderr,
                                   "%s: headless with a [host], the host drives it: no --identify "
                                   "or --frames (--seconds, or until SIGINT or SIGTERM)\n",
                                   options.config.c_str());
                return 1;
            }
            return run_headless_host(options, config);
        }
        if (options.overlay || !options.stats.empty() || options.seconds > 0.0 ||
            options.identify) {
            (void)std::fprintf(stderr,
                               "%s: --overlay, --stats, --seconds and --identify are for "
                               "on-screen runs, or headless with a [host] (not --clear); "
                               "headless renders --frames frames\n",
                               options.config.c_str());
            return 1;
        }
        if (config.host) {
            std::printf("note: [host] isn't used with --clear\n");
        }
        return run_headless(options, config);
    }
    if (options.frames != 1 || !options.dump.empty()) {
        (void)std::fprintf(stderr, "fovea: --frames and --dump need --headless\n");
        return 2;
    }
    switch (config.presenter) {
        case fovea::PresenterKind::multi_swapchain:
            return run_windows(options, config);
        case fovea::PresenterKind::offscreen:
            break;  // headless, handled above
        case fovea::PresenterKind::spanned:
            (void)std::fprintf(stderr, "%s: the spanned presenter is not implemented yet\n",
                               options.config.c_str());
            return 1;
    }
    return 1;
}

}  // namespace

int main(int argc, char** argv) {
    const auto options = parse_args(argc, argv);
    if (!options) {
        return usage();
    }
    try {
        return run(*options);
    } catch (const std::exception& e) {
        (void)std::fprintf(stderr, "fovea: %s\n", e.what());
        return 1;
    }
}
