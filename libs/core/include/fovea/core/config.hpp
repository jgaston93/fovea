#pragma once

// Display configuration: the channels and how they are presented
// (architecture.md, "Channel config schema"). Parsed once at startup into
// plain structs; nothing reads TOML afterwards.

#include <array>
#include <cstdint>
#include <filesystem>
#include <limits>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "fovea/core/attitude.hpp"
#include "fovea/core/containers.hpp"
#include "fovea/core/geodesy.hpp"
#include "fovea/core/math.hpp"
#include "fovea/core/remote_entities.hpp"
#include "fovea/core/scene.hpp"

namespace fovea {

enum class PresenterKind : std::uint8_t { multi_swapchain, spanned, offscreen };
enum class PresentMode : std::uint8_t { fifo, mailbox, immediate };

// Half-angles of an asymmetric (off-axis) frustum from the view axis, in
// degrees. Left and bottom are usually negative; each lies in (-90, 90)
// with left < right and bottom < top.
struct Frustum {
    double left_deg = 0.0;
    double right_deg = 0.0;
    double top_deg = 0.0;
    double bottom_deg = 0.0;
};

// An observer's camera (D-057): not at an eye on the entity but watching it
// from outside, steered by its operator (observer.hpp's ObserverControls).
//   orbit:    round the entity at a compass bearing, an elevation and a
//             distance, not turning with it;
//   tether:   the same but the bearing from the entity's heading (180: behind
//             it), as a chase camera;
//   top_down: straight down from `distance_m` above it, north up.
enum class ObserverMode : std::uint8_t { orbit, tether, top_down };

struct ObserverConfig {
    ObserverMode mode = ObserverMode::orbit;  // the start's; the operator may switch
    double distance_m = 60.0;     // from the entity, kMinObserverDistanceM to kMaxObserverDistanceM
    double azimuth_deg = 180.0;   // orbit: bearing from the entity, true; tether: from its heading
    double elevation_deg = 20.0;  // above its horizontal, kMinObserverElevationDeg to 89
};
inline constexpr double kMinObserverDistanceM = 5.0;
inline constexpr double kMaxObserverDistanceM = 5000.0;
inline constexpr double kMinObserverElevationDeg = -10.0;
inline constexpr double kMaxObserverElevationDeg = 89.0;

// A channel's sensor (D-061): an infrared camera's thermal image, its look.
// Its level and span are in kelvin of apparent temperature; NaN: set from the
// scene (the land's and sky's temperatures now).
enum class Polarity : std::uint8_t { white_hot, black_hot };
struct SensorConfig {
    Polarity polarity = Polarity::white_hot;
    double level_k = std::numeric_limits<double>::quiet_NaN();  // the middle grey's temperature
    double span_k = std::numeric_limits<double>::quiet_NaN();   // black to white
    double noise_k = 0.08;  // the noise's standard deviation, each pixel each frame
    double blur_px = 0.6;   // the optics' blur, a Gaussian's sigma in render pixels, up to 1.5
};

// What a channel shows (D-061): visible light, or an infrared camera's image.
enum class ChannelMode : std::uint8_t { visual, infrared };

struct ChannelConfig {
    std::string name;
    ChannelMode mode = ChannelMode::visual;
    SensorConfig sensor;  // infrared: its look
    int monitor = 0;      // platform monitor index, >= 0; existence is checked at window creation
    PresentMode present_mode = PresentMode::fifo;
    std::uint32_t render_width = 0;
    std::uint32_t render_height = 0;
    std::uint32_t entity = 0;  // the scene entity the viewpoint rides on (D-011)
    DVec3 eye_offset_m{0.0};   // from the entity's origin, its body axes
    Euler view_rotation;       // view axis relative to the entity's body (attitude.hpp ranges)
    Frustum frustum;
    // An observer channel (D-057): watching `entity` from the observer's
    // camera (eye_offset unused; view_rotation relative to the camera's
    // view, so several monitors can share one camera).
    std::optional<ObserverConfig> observer;
};

// The milestone 1 reference scene: a flat ground grid below the eye and a
// sky, for checking each channel's view (the [reference_scene] table).
struct ReferenceScene {
    double eye_height_m = 2.0;     // the eye above the ground plane, with no host
    double grid_spacing_m = 10.0;  // between grid lines
    double exposure_ev = 0.0;      // tone-mapping exposure, in stops
    // The ground grid is the level plane through this point (milestone 2):
    // latitude and longitude in degrees, altitude in metres above sea level
    // (like a host's; [host] geoid_height_m applies to both).
    Geodetic origin;
};

// [terrain]: a terrain database to draw (milestone 3): its roots loaded up
// front, the rest paged in as views need them, down to max_level. Without
// it, the reference scene's grid only.
struct TerrainConfig {
    // The database directory; a relative path is relative to the config
    // file (load_display_config resolves it; parse_display_config leaves it).
    std::filesystem::path database;
    int max_level = 30;              // tiles finer than this aren't loaded
    double pixel_error = 1.0;        // a tile splits where its error would show as more (D-016)
    std::uint32_t max_tiles = 4096;  // on the GPU at once (paging, step 6)
    std::uint32_t budget_mb = 2048;  // GPU memory the tiles may take
};

// [host]: where a host program's messages arrive. Without it, nothing
// listens and the views stay where the config puts them.
enum class HostProtocol : std::uint8_t { cigi };

// The byte order the IG sends in (ICD 2.5): network (big-endian), which
// many hosts expect, or this computer's. Either is read.
enum class HostByteOrder : std::uint8_t { network, native };

struct HostConfig {
    HostProtocol protocol = HostProtocol::cigi;
    // UDP port host messages arrive on. The ICD names none; 8004 and 8005
    // are the usual pair.
    std::uint16_t port = 8004;
    // The local address to listen on: all interfaces when unset. 127.0.0.1
    // takes messages from this computer only (a host running beside Fovea),
    // which also keeps Windows Firewall from asking.
    std::optional<std::uint32_t> listen_address;
    // Where Start of Frame and answers go: `host_port` at `host_address`,
    // or, without it, at the address the host's messages come from. A host
    // that waits for Start of Frame before sending needs the address set.
    // Without one, `host_port` 0 answers the port the host sends from.
    std::optional<std::uint32_t> host_address;  // IPv4, host byte order
    std::uint16_t host_port = 8005;
    HostByteOrder byte_order = HostByteOrder::network;
    // The geoid (mean sea level) above the WGS-84 ellipsoid, added to the
    // host's sea-level altitudes: the host's own constant (D-035).
    double geoid_height_m = 0.0;
};

// A model for remote entities of a type (D-068): the type, an opaque 64-bit
// key (DIS's seven Entity Type fields), matches where (type & mask) ==
// value. The model's origin goes `offset_m` from the entity's (its body
// axes); without one, the model's bounds' centre goes at the entity's
// origin (DIS's: the centre of its bounding volume, IEEE 1278.1-2012
// 1.6.3.2, p. 4).
struct RemoteModelConfig {
    std::uint64_t value = 0;
    std::uint64_t mask = 0;
    std::filesystem::path file;
    std::optional<DVec3> offset_m;
};
inline constexpr std::size_t kMaxRemoteModels = 32;

// [dis]: other simulations' entities over DIS (D-066), received on a UDP
// port of their own beside the host's CIGI.
struct DisConfig {
    std::uint16_t port = 0;     // required
    std::uint8_t exercise = 0;  // required, 1-255: the DIS exercise read
    // As ParticlesConfig's: the local address (all interfaces when unset);
    // a multicast group to join, listen_address then its interface.
    std::optional<std::uint32_t> listen_address;
    std::optional<std::uint32_t> group;
    // An entity not heard of for this long is removed: IEEE 1278.1-2012's
    // defaults (Table 25, pp. 224-228): a 5 s heartbeat × 2.4 for a moving
    // entity, 1 min × 2.4 for a stationary one. An exercise agrees its own.
    double timeout_s = 12.0;
    double stationary_timeout_s = 144.0;
    // The most entities kept, at most 4096 (found by a linear search, cheap
    // at that size).
    std::uint32_t capacity = 1024;
    // [[dis.model]] (D-068): which model each entity type is drawn with,
    // the first that matches; an entity no entry matches isn't drawn.
    std::vector<RemoteModelConfig> models;
};

// [particles] (D-039): a host's particle volumes, the puff stream, on a UDP
// port of their own (docs/integration-guide.md, "Particle volumes").
struct ParticlesConfig {
    std::uint16_t port = 0;  // required
    // The local address to listen on: all interfaces when unset.
    std::optional<std::uint32_t> listen_address;
    // A multicast group to join (D-055), so several image generators read
    // one sender's stream: then listen_address is the interface the group is
    // joined on (unset: the system's choice), and the port is bound on every
    // interface (the group's datagrams arrive addressed to the group, not to
    // an interface's address); unicast to the port is still taken. Unset:
    // unicast only.
    std::optional<std::uint32_t> group;
    // The most particles kept; each costs about 300 bytes of memory (three
    // published frames, the adapter's table and its index) and 64 of the
    // GPU's (a frame slot's buffer each, two slots).
    std::uint32_t capacity = 200000;
    // How long a particle fades in when it first arrives, and out when its
    // sender stops refreshing it.
    double fade_s = 0.25;
    // How they look (D-040; the defaults' sources in ParticleLook,
    // particle_pack.hpp): optical depth per kg/m^2 of particles along a ray
    // (mineral dust's, by Mie theory from measured sizes); the light they
    // scatter as a fraction of what falls on them, in linear sRGB (mineral
    // dust's single-scattering albedo, measured: D-054); the ground's they're
    // lit from below by (the volume's; unset: the atmosphere's); and the
    // Cornette-Shanks phase's g (0 even, toward 1 forward; the same dust's
    // asymmetry).
    double extinction_m2_per_kg = 320.0;
    std::array<double, 3> albedo{0.96, 0.942, 0.91};
    std::optional<std::array<double, 3>> ground_albedo;
    double forward_scattering = 0.68;
    // Detail in the particles (D-043; chosen, to tune by eye): how much one
    // field of cellular noise, shared by them all, varies their density (0:
    // uniform spheres, and no cost); its feature size in metres; and how far
    // curl noise swirls it, in features.
    double detail = 0.6;
    double detail_size = 2.0;
    double swirl = 0.5;
    // How far the noise eats into each particle's edge (D-051; 0: not at all,
    // its outline a sphere's), 0 to 1.
    double erosion = 0.0;
    // Cost against quality (D-042), fixed at start: self-shadowing by
    // half-angle slicing (D-041) and its slices and light buffer (texels a
    // side); the particles drawn at full or half the views' resolution
    // (half: about a quarter of the fill, edges against nearer scenery
    // softer).
    bool self_shadowing = true;
    std::uint32_t slices = 32;
    std::uint32_t light_buffer = 512;
    bool half_resolution = false;
    // Drawn as a volume (D-052: "volume") rather than puffs ("puffs").
    bool volume = false;
};

// [environment] (milestone 6, D-029): the date and time, UTC, and the
// visibility, until a host sets them.
struct EnvironmentConfig {
    std::int64_t year = 2026;
    unsigned month = 3;
    unsigned day = 20;
    double utc_seconds = 15.5 * 3600.0;  // since midnight
    bool time_runs = true;
    double visibility_m = 50000.0;
    // The air at the ground, for infrared views (D-061, D-062): the day's
    // mean temperature at 2 m and its range (high less low), the mean
    // relative humidity, and the wind at 2 m (FAO-56's 2 m/s where unknown).
    double air_temperature_c = 15.0;
    double air_temperature_range_k = 12.0;
    double relative_humidity_pct = 60.0;
    double surface_wind_mps = 2.0;
    // [[environment.layer]] (step 6): heights above mean sea level, as a
    // host gives them, converted with [host]'s geoid height.
    FixedArray<WeatherLayer, kMaxWeatherLayers> layers;
};

// [[entity_model]] (D-059): a model drawn at an entity, in observer views
// (D-057), as the database's models are drawn. Needs [terrain].
inline constexpr std::size_t kMaxEntityModels = 8;
// One of a model's articulated parts (D-063): the host's Articulated Part
// ID, and the model's node it turns (with everything under it).
struct EntityModelPart {
    std::uint8_t id = 0;
    std::string node;
};

struct EntityModelConfig {
    std::uint32_t entity = 0;  // the scene entity it's drawn at
    // A glTF binary (.glb, read by libs/models: metres, +Y up, +Z its front); a relative
    // path is relative to the config file (load_display_config resolves it).
    std::filesystem::path file;
    // Where the model's origin goes, from the entity's position, in its
    // body axes (x forward, y right, z down), metres.
    DVec3 offset_m{0.0};
    // Its articulated parts (at most kMaxArticulations), by distinct ID and
    // node; the rest of the model is drawn as one.
    std::vector<EntityModelPart> parts;
};

struct DisplayConfig {
    PresenterKind presenter = PresenterKind::multi_swapchain;
    double target_hz = 60.0;
    double near_m = 0.1;
    // Samples per pixel of each view's scene (milestone 5, D-027): 1, 2, 4
    // or 8; the renderer refuses a count the GPU can't do.
    std::uint32_t msaa = 4;
    std::vector<ChannelConfig> channels;
    ReferenceScene reference_scene;
    EnvironmentConfig environment;
    std::optional<HostConfig> host;
    std::optional<TerrainConfig> terrain;
    std::optional<ParticlesConfig> particles;
    std::optional<DisConfig> dis;
    std::vector<EntityModelConfig> entity_models;
};

// One problem in a config file. Line and column are 1-based; 0 when the
// problem has no single location (an unreadable file).
struct ConfigError {
    std::string source;
    std::uint32_t line = 0;
    std::uint32_t column = 0;
    std::string message;

    std::string to_string() const;  // "source:line:column: message"
};

// Every problem found is reported, not just the first; config is set only
// when there are none.
struct ConfigResult {
    std::optional<DisplayConfig> config;
    std::vector<ConfigError> errors;

    bool ok() const { return config.has_value(); }
};

// source names the text in error messages (usually its file path).
ConfigResult parse_display_config(std::string_view text, std::string_view source);
ConfigResult load_display_config(const std::filesystem::path& file);

}  // namespace fovea
