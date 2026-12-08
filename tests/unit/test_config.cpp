#include <cmath>
#include <filesystem>
#include <fstream>
#include <string>

#include <gtest/gtest.h>

#include "fovea/core/config.hpp"
#include "fovea/core/scene.hpp"

namespace fovea {
namespace {

// The smallest valid config; line 1 is the empty line after R"(.
const std::string kMinimal = R"(
[[channel]]
name = "center"
monitor = 1
render_extent = [1920, 1080]
frustum = { left = -30.0, right = 30.0, top = 17.0, bottom = -17.0 }
)";

ConfigResult parse(const std::string& text) {
    return parse_display_config(text, "test.toml");
}

// Text after replacing the first `from` in kMinimal with `to`.
std::string minimal_with(const std::string& from, const std::string& to) {
    std::string text = kMinimal;
    const auto at = text.find(from);
    EXPECT_NE(at, std::string::npos) << from;
    return text.replace(at, from.size(), to);
}

// Expects exactly one error, on the given line, containing `text`.
void expect_one_error(const ConfigResult& r, std::uint32_t line, const std::string& text) {
    EXPECT_FALSE(r.ok());
    ASSERT_EQ(r.errors.size(), 1U) << (r.errors.empty() ? "" : r.errors[0].to_string());
    EXPECT_EQ(r.errors[0].line, line) << r.errors[0].to_string();
    EXPECT_NE(r.errors[0].message.find(text), std::string::npos) << r.errors[0].to_string();
}

TEST(Config, ExampleFileLoads) {
    const auto r = load_display_config(FOVEA_SOURCE_DIR "/config/channels.example.toml");
    ASSERT_TRUE(r.ok()) << (r.errors.empty() ? "" : r.errors[0].to_string());
    const DisplayConfig& c = *r.config;
    EXPECT_EQ(c.presenter, PresenterKind::multi_swapchain);
    EXPECT_EQ(c.target_hz, 60.0);
    EXPECT_EQ(c.near_m, 0.1);
    ASSERT_EQ(c.channels.size(), 3U);
    const char* names[] = {"left", "center", "right"};  // NOLINT(modernize-avoid-c-arrays)
    const double yaws[] = {-60.0, 0.0, 60.0};           // NOLINT(modernize-avoid-c-arrays)
    for (std::size_t i = 0; i < 3; ++i) {
        const ChannelConfig& ch = c.channels[i];
        EXPECT_EQ(ch.name, names[i]);
        EXPECT_EQ(ch.monitor, static_cast<int>(i));
        EXPECT_EQ(ch.present_mode, PresentMode::fifo);
        EXPECT_EQ(ch.render_width, 1920U);
        EXPECT_EQ(ch.render_height, 1080U);
        EXPECT_EQ(ch.view_rotation.yaw_deg, yaws[i]);
        EXPECT_EQ(ch.frustum.left_deg, -30.0);
        EXPECT_EQ(ch.frustum.right_deg, 30.0);
        EXPECT_EQ(ch.frustum.top_deg, 17.0);
        EXPECT_EQ(ch.frustum.bottom_deg, -17.0);
    }
}

// Every config shipped in config/ must load, not only the example.
TEST(Config, EveryShippedConfigLoads) {
    int loaded = 0;
    for (const auto& entry : std::filesystem::directory_iterator(FOVEA_SOURCE_DIR "/config")) {
        if (entry.path().extension() != ".toml") {
            continue;
        }
        const auto r = load_display_config(entry.path());
        EXPECT_TRUE(r.ok()) << (r.errors.empty() ? entry.path().string() : r.errors[0].to_string());
        ++loaded;
    }
    EXPECT_GE(loaded, 2);  // channels.example.toml and the desk config, at least
}

TEST(Config, OptionalFieldsTakeDefaults) {
    const auto r = parse(kMinimal);
    ASSERT_TRUE(r.ok());
    EXPECT_EQ(r.config->presenter, PresenterKind::multi_swapchain);
    EXPECT_EQ(r.config->target_hz, 60.0);
    EXPECT_EQ(r.config->near_m, 0.1);
    EXPECT_EQ(r.config->msaa, 4U);
    const ChannelConfig& ch = r.config->channels.at(0);
    EXPECT_EQ(ch.present_mode, PresentMode::fifo);
    EXPECT_EQ(ch.entity, 0U);
    EXPECT_EQ(ch.eye_offset_m, DVec3(0.0));
    EXPECT_EQ(ch.view_rotation.yaw_deg, 0.0);
}

TEST(Config, MsaaIsOneTwoFourOrEight) {
    for (const int n : {1, 2, 4, 8}) {
        const auto r = parse("[display]\nmsaa = " + std::to_string(n) + "\n" + kMinimal);
        ASSERT_TRUE(r.ok()) << n << ": " << r.errors.at(0).to_string();
        EXPECT_EQ(r.config->msaa, static_cast<std::uint32_t>(n));
    }
    for (const char* bad : {"0", "3", "16", "4.0", "\"4\""}) {
        const auto r = parse(std::string("[display]\nmsaa = ") + bad + "\n" + kMinimal);
        EXPECT_FALSE(r.ok()) << bad;
    }
}

TEST(Config, EnvironmentSetsTheDateTimeAndVisibility) {
    const auto d = parse(kMinimal);
    ASSERT_TRUE(d.ok());
    EXPECT_EQ(d.config->environment.year, 2026);  // the default date, as EnvironmentState's
    EXPECT_EQ(d.config->environment.month, 3U);
    EXPECT_EQ(d.config->environment.day, 20U);
    EXPECT_EQ(d.config->environment.utc_seconds, 15.5 * 3600.0);
    EXPECT_TRUE(d.config->environment.time_runs);
    EXPECT_EQ(fovea::julian_date(2026, 3, 20, 15.5 * 3600.0), EnvironmentState{}.julian_date);

    const auto r = parse(
        "[environment]\ndate = 2027-12-31\ntime = 23:59:30.5\ntime_runs = false\n"
        "visibility_m = 8000\n" +
        kMinimal);
    ASSERT_TRUE(r.ok()) << r.errors.at(0).to_string();
    EXPECT_EQ(r.config->environment.year, 2027);
    EXPECT_EQ(r.config->environment.month, 12U);
    EXPECT_EQ(r.config->environment.day, 31U);
    EXPECT_EQ(r.config->environment.utc_seconds, 23 * 3600.0 + 59 * 60.0 + 30.5);
    EXPECT_FALSE(r.config->environment.time_runs);
    EXPECT_EQ(r.config->environment.visibility_m, 8000.0);

    for (const char* bad :
         {"date = \"2026-03-20\"", "time = \"12:00\"", "time_runs = 1", "visibility_m = 0",
          "date = 2026-03-20T12:00:00Z", "season = 2", "date = 1949-12-31", "date = 2051-01-01"}) {
        const auto e = parse("[environment]\n" + std::string(bad) + "\n" + kMinimal);
        EXPECT_FALSE(e.ok()) << bad;
    }
}

// The weather layers (milestone 6 step 6): [[environment.layer]] tables,
// each checked; fog, rain and snow take a visibility of their own kind's
// unless given one.
TEST(Config, EnvironmentLayersAreReadAndChecked) {
    const auto r = parse(
        "[[environment.layer]]\nkind = \"cloud\"\nbase_m = 1500\nthickness_m = 400\n"
        "coverage = 0.4\n"
        "[[environment.layer]]\nkind = \"fog\"\nbase_m = 180\nthickness_m = 60\n"
        "[[environment.layer]]\nkind = \"rain\"\nbase_m = 0\nthickness_m = 1400\n"
        "visibility_m = 3000\n" +
        kMinimal);
    ASSERT_TRUE(r.ok()) << r.errors.at(0).to_string();
    const auto& layers = r.config->environment.layers;
    ASSERT_EQ(layers.size(), 3U);
    EXPECT_EQ(layers[0].kind, WeatherKind::cloud);
    EXPECT_EQ(layers[0].base_m, 1500.0);
    EXPECT_EQ(layers[0].thickness_m, 400.0);
    EXPECT_EQ(layers[0].coverage, 0.4);
    EXPECT_EQ(layers[1].kind, WeatherKind::fog);
    EXPECT_EQ(layers[1].visibility_m, 200.0);
    EXPECT_EQ(layers[2].kind, WeatherKind::rain);
    EXPECT_EQ(layers[2].visibility_m, 3000.0);
    // Numbered as hosts number them: fog 0, clouds from 1, rain 4.
    EXPECT_EQ(layers[0].id, 1);
    EXPECT_EQ(layers[1].id, 0);
    EXPECT_EQ(layers[2].id, 4);
    EXPECT_EQ(parse(kMinimal).config->environment.layers.size(), 0U);

    const std::string base = "base_m = 100\nthickness_m = 50\n";
    for (const std::string& bad : std::vector<std::string>{
             "kind = \"hail\"\n" + base, "kind = 3\n" + base, base,
             "kind = \"cloud\"\nthickness_m = 50\n", "kind = \"cloud\"\nbase_m = 100\n",
             "kind = \"fog\"\n" + base + "coverage = 0.5\n",
             "kind = \"cloud\"\n" + base + "visibility_m = 500\n",
             "kind = \"cloud\"\n" + base + "coverage = 1.5\n",
             "kind = \"fog\"\nbase_m = 100\nthickness_m = 0\n",
             "kind = \"fog\"\n" + base + "visibility_m = 0\n",
             "kind = \"fog\"\n" + base + "colour = 1\n"}) {
        const auto e = parse("[[environment.layer]]\n" + bad + kMinimal);
        EXPECT_FALSE(e.ok()) << bad;
    }
    // A bad kind is the one error: visibility_m isn't then taken as a cloud's.
    EXPECT_EQ(
        parse("[[environment.layer]]\nkind = \"hail\"\n" + base + "visibility_m = 500\n" + kMinimal)
            .errors.size(),
        1U);
    std::string seven;
    for (int i = 0; i < 7; ++i) {
        seven += "[[environment.layer]]\nkind = \"cloud\"\n" + base;
    }
    EXPECT_FALSE(parse(seven + kMinimal).ok());
    // One fog, rain and snow layer each, three cloud layers at most.
    const std::string fog = "[[environment.layer]]\nkind = \"fog\"\n" + base;
    EXPECT_FALSE(parse(fog + fog + kMinimal).ok());
    std::string four;
    for (int i = 0; i < 4; ++i) {
        four += "[[environment.layer]]\nkind = \"cloud\"\n" + base;
    }
    EXPECT_FALSE(parse(four + kMinimal).ok());
    EXPECT_TRUE(parse(four.substr(0, four.size() / 4 * 3) + fog + kMinimal).ok());
    EXPECT_FALSE(parse("[environment]\nlayer = 1\n" + kMinimal).ok());
}

TEST(Config, IntegersAreAcceptedForNumbers) {
    const auto r = parse(minimal_with("left = -30.0, right = 30.0", "left = -30, right = 30") +
                         "eye_offset = { x = 1, y = -0.5, z = 0 }\n");
    ASSERT_TRUE(r.ok()) << r.errors.at(0).to_string();
    EXPECT_EQ(r.config->channels[0].frustum.left_deg, -30.0);
    EXPECT_EQ(r.config->channels[0].eye_offset_m, DVec3(1.0, -0.5, 0.0));
}

TEST(Config, AllFieldsAreRead) {
    const auto r =
        parse("[display]\npresenter = \"spanned\"\ntarget_hz = 59.94\nnear_m = 0.25\nmsaa = 8\n" +
              minimal_with("monitor = 1", "monitor = 2\npresent_mode = \"mailbox\"") +
              "view_rotation = { yaw = 45, pitch = -5, roll = 1 }\n");
    ASSERT_TRUE(r.ok()) << r.errors.at(0).to_string();
    EXPECT_EQ(r.config->presenter, PresenterKind::spanned);
    EXPECT_EQ(r.config->target_hz, 59.94);
    EXPECT_EQ(r.config->near_m, 0.25);
    EXPECT_EQ(r.config->msaa, 8U);
    const ChannelConfig& ch = r.config->channels[0];
    EXPECT_EQ(ch.monitor, 2);
    EXPECT_EQ(ch.present_mode, PresentMode::mailbox);
    EXPECT_EQ(ch.view_rotation.yaw_deg, 45.0);
    EXPECT_EQ(ch.view_rotation.pitch_deg, -5.0);
    EXPECT_EQ(ch.view_rotation.roll_deg, 1.0);
}

TEST(Config, ViewpointEntityIsReadAndDefaultsToZero) {
    EXPECT_EQ(parse(kMinimal).config->channels[0].entity, 0U);
    const auto r = parse(minimal_with("monitor = 1", "monitor = 1\nentity = 42"));
    ASSERT_TRUE(r.ok());
    EXPECT_EQ(r.config->channels[0].entity, 42U);
    expect_one_error(parse(minimal_with("monitor = 1", "monitor = 1\nentity = -3")), 5,
                     "'channel[0].entity' must be between 0 and");
}

TEST(Config, ReferenceSceneIsReadWithDefaults) {
    const auto d = parse(kMinimal);
    ASSERT_TRUE(d.ok());
    EXPECT_EQ(d.config->reference_scene.eye_height_m, 2.0);
    EXPECT_EQ(d.config->reference_scene.grid_spacing_m, 10.0);
    EXPECT_EQ(d.config->reference_scene.exposure_ev, 0.0);
    const auto r =
        parse("[reference_scene]\neye_height_m = 150\ngrid_spacing_m = 25\nexposure_ev = -1.5\n" +
              kMinimal);
    ASSERT_TRUE(r.ok()) << r.errors.at(0).to_string();
    EXPECT_EQ(r.config->reference_scene.eye_height_m, 150.0);
    EXPECT_EQ(r.config->reference_scene.grid_spacing_m, 25.0);
    EXPECT_EQ(r.config->reference_scene.exposure_ev, -1.5);
}

TEST(Config, ReferenceSceneValuesAreChecked) {
    expect_one_error(parse("[reference_scene]\neye_height_m = 0\n" + kMinimal), 2,
                     "'reference_scene.eye_height_m' must be greater than 0");
    expect_one_error(parse("[reference_scene]\ngrid_spacing_m = -5\n" + kMinimal), 2,
                     "'reference_scene.grid_spacing_m' must be greater than 0");
    expect_one_error(parse("[reference_scene]\nexposure_ev = 30\n" + kMinimal), 2,
                     "'reference_scene.exposure_ev' must be at least -20 and at most 20");
    expect_one_error(parse("[reference_scene]\neye_hieght_m = 2\n" + kMinimal), 2,
                     "unknown key 'reference_scene.eye_hieght_m'");
}

TEST(Config, SyntaxErrorReportsItsLine) {
    expect_one_error(parse(minimal_with("monitor = 1", "monitor = ")), 4, "");
}

TEST(Config, UnknownKeysAreReportedWhereTheyAre) {
    expect_one_error(parse(minimal_with("monitor = 1", "monitor = 1\nmonitr = 2")), 5,
                     "unknown key 'channel[0].monitr'");
    expect_one_error(parse(minimal_with("top = 17.0", "top = 17.0, botom = 1")), 6,
                     "unknown key 'channel[0].frustum.botom'");
    expect_one_error(parse("chanel = 1\n" + kMinimal), 1, "unknown key 'chanel'");
}

TEST(Config, MissingRequiredFieldIsReportedAtItsTable) {
    expect_one_error(parse(minimal_with("monitor = 1\n", "")), 2, "missing 'channel[0].monitor'");
    expect_one_error(parse(minimal_with("top = 17.0, ", "")), 6,
                     "missing 'channel[0].frustum.top'");
}

TEST(Config, NoChannelsIsAnError) {
    const auto r = parse("[display]\ntarget_hz = 60\n");
    ASSERT_EQ(r.errors.size(), 1U);
    EXPECT_NE(r.errors[0].message.find("no channels"), std::string::npos);
}

TEST(Config, EmptyChannelListIsNoChannels) {
    const auto r = parse("channel = []\n");
    ASSERT_EQ(r.errors.size(), 1U);
    EXPECT_NE(r.errors[0].message.find("no channels"), std::string::npos);
}

TEST(Config, ChannelMustBeAListOfTables) {
    expect_one_error(parse(minimal_with("[[channel]]", "[channel]")), 2, "[[channel]]");
}

TEST(Config, DuplicateChannelNamesAreRejected) {
    expect_one_error(parse(kMinimal + minimal_with("monitor = 1", "monitor = 2")), 9,
                     "duplicate channel name \"center\" (first used on line 3)");
}

TEST(Config, ChannelNamesAreFileNames) {
    // Headless dumps write <name>.png: no separators, '..' or odd characters.
    for (const char* bad : {"../left", "cam/1", "a\\\\b", "a:b", ".hidden", "two words"}) {
        expect_one_error(parse(minimal_with("\"center\"", std::string("\"") + bad + "\"")), 3,
                         "must be up to 64 letters");
    }
    EXPECT_TRUE(parse(minimal_with("\"center\"", "\"Left-2_wide.v1\"")).ok());
}

TEST(Config, HostSectionIsOptional) {
    const auto r = parse(kMinimal);
    ASSERT_TRUE(r.ok());
    EXPECT_FALSE(r.config->host.has_value());
}

TEST(Config, HostSectionReadsItsFields) {
    const auto r = parse(kMinimal + R"(
[host]
protocol = "cigi"
port = 8004
listen_address = "192.168.1.10"
host_address = "192.168.1.20"
host_port = 8005
byte_order = "native"
geoid_height_m = -29.5
)");
    ASSERT_TRUE(r.ok()) << r.errors[0].to_string();
    ASSERT_TRUE(r.config->host.has_value());
    const HostConfig& h = *r.config->host;
    EXPECT_EQ(h.protocol, HostProtocol::cigi);
    EXPECT_EQ(h.port, 8004);
    EXPECT_EQ(h.listen_address, 0xC0A8010AU);
    EXPECT_EQ(h.host_address, 0xC0A80114U);
    EXPECT_EQ(h.host_port, 8005);
    EXPECT_EQ(h.byte_order, HostByteOrder::native);
    EXPECT_DOUBLE_EQ(h.geoid_height_m, -29.5);
}

// The usual CIGI pair, in network byte order (Integration 1 step 2).
TEST(Config, HostSectionDefaults) {
    const auto r = parse(kMinimal + "[host]\nprotocol = \"cigi\"\nhost_address = \"10.0.0.2\"\n");
    ASSERT_TRUE(r.ok()) << r.errors[0].to_string();
    const HostConfig& h = *r.config->host;
    EXPECT_EQ(h.port, 8004);
    EXPECT_FALSE(h.listen_address.has_value());
    EXPECT_EQ(h.host_address, 0x0A000002U);
    EXPECT_EQ(h.host_port, 8005);
    EXPECT_EQ(h.byte_order, HostByteOrder::network);
    EXPECT_DOUBLE_EQ(h.geoid_height_m, 0.0);
}

TEST(Config, HostSectionIsChecked) {
    const std::string head = kMinimal + "[host]\n";  // [host] is line 7
    expect_one_error(parse(head + "port = 8004\n"), 7, "missing 'host.protocol'");
    expect_one_error(parse(head + "protocol = \"dis\"\nport = 8004\n"), 8, "cigi");
    expect_one_error(parse(head + "protocol = \"cigi\"\nport = 0\n"), 9, "host.port");
    expect_one_error(
        parse(head + "protocol = \"cigi\"\nport = 8004\nhost_address = \"1.2.3\"\nhost_port = 1\n"),
        10, "IPv4 address");
    expect_one_error(parse(head + "protocol = \"cigi\"\nhost_port = 70000\n"), 9, "host.host_port");
    expect_one_error(
        parse(head + "protocol = \"cigi\"\nhost_address = \"10.0.0.2\"\nhost_port = 0\n"), 10,
        "needs no 'host.host_address'");
    // 0 alone: the port the host sends from.
    const auto any = parse(head + "protocol = \"cigi\"\nhost_port = 0\n");
    ASSERT_TRUE(any.ok()) << any.errors[0].to_string();
    EXPECT_EQ(any.config->host->host_port, 0);
    expect_one_error(parse(head + "protocol = \"cigi\"\nbyte_order = \"little\"\n"), 9,
                     "network, native");
    expect_one_error(parse(head + "protocol = \"cigi\"\nport = 8004\ngeoid_height_m = 400\n"), 10,
                     "host.geoid_height_m");
    expect_one_error(
        parse(head + "protocol = \"cigi\"\nport = 8004\nlisten_address = "
                     "\"127.0.0.1\"\nhost_address = \"192.168.1.20\"\nhost_port = 1\n"),
        11, "this computer only");
}

TEST(Config, ReferenceSceneOrigin) {
    const auto r =
        parse(kMinimal + "[reference_scene]\norigin = { lat = 34.6, lon = -86.8, alt = 190.0 }\n");
    ASSERT_TRUE(r.ok()) << r.errors[0].to_string();
    EXPECT_DOUBLE_EQ(r.config->reference_scene.origin.lat_deg, 34.6);
    EXPECT_DOUBLE_EQ(r.config->reference_scene.origin.lon_deg, -86.8);
    EXPECT_DOUBLE_EQ(r.config->reference_scene.origin.alt_m, 190.0);
    expect_one_error(
        parse(kMinimal + "[reference_scene]\norigin = { lat = 95.0, lon = 0.0, alt = 0.0 }\n"), 8,
        "reference_scene.origin.lat");
}

TEST(Config, FrustumMustBeValid) {
    expect_one_error(parse(minimal_with("left = -30.0", "left = 31.0")), 6,
                     "left (31) must be less than right (30)");
    expect_one_error(parse(minimal_with("bottom = -17.0", "bottom = 20")), 6,
                     "bottom (20) must be less than top (17)");
    expect_one_error(parse(minimal_with("right = 30.0", "right = 90")), 6,
                     "'channel[0].frustum.right' must be strictly between -90 and 90");
    expect_one_error(parse(minimal_with("left = -30.0", "left = nan")), 6, "finite number");
}

TEST(Config, MessagesShowValuesExactly) {
    expect_one_error(parse(minimal_with("left = -30.0", "left = 30.0000001")), 6,
                     "left (30.0000001) must be less than right (30)");
}

TEST(Config, ViewRotationMustBeInTheCigiRanges) {
    const std::string base = kMinimal + "view_rotation = { yaw = 0, pitch = 0, roll = 0 }\n";
    const auto with = [&](const std::string& from, const std::string& to) {
        std::string text = base;
        return parse(text.replace(text.rfind(from), from.size(), to));
    };
    expect_one_error(
        with("pitch = 0", "pitch = 100"), 7,
        "'channel[0].view_rotation.pitch' must be between -90 and 90 degrees (got 100)");
    expect_one_error(with("roll = 0", "roll = -181"), 7, "roll' must be between -180 and 180");
    expect_one_error(with("yaw = 0", "yaw = 361"), 7, "yaw' must be between -360 and 360");
    EXPECT_TRUE(with("yaw = 0", "yaw = -300").ok());
}

TEST(Config, MonitorOnlyNeedsToBeNonNegative) {
    EXPECT_TRUE(parse(minimal_with("monitor = 1", "monitor = 64")).ok());
    expect_one_error(parse(minimal_with("monitor = 1", "monitor = -1")), 4,
                     "'channel[0].monitor' must be between 0 and");
}

TEST(Config, RenderExtentMustBeTwoSizesInRange) {
    expect_one_error(parse(minimal_with("[1920, 1080]", "[0, 1080]")), 5,
                     "'channel[0].render_extent[0]' must be between 1 and 16384 (got 0)");
    expect_one_error(parse(minimal_with("[1920, 1080]", "[1920, 20000]")), 5,
                     "must be between 1 and 16384 (got 20000)");
    expect_one_error(parse(minimal_with("[1920, 1080]", "[1920]")), 5, "must be [width, height]");
    expect_one_error(parse(minimal_with("[1920, 1080]", "\"1920x1080\"")), 5,
                     "must be [width, height]");
}

TEST(Config, WrongTypesAreReported) {
    expect_one_error(parse(minimal_with("monitor = 1", "monitor = \"one\"")), 4,
                     "'channel[0].monitor' must be an integer");
    expect_one_error(parse(minimal_with("name = \"center\"", "name = 3")), 3,
                     "'channel[0].name' must be a string");
    expect_one_error(parse(minimal_with("monitor = 1", "monitor = 1\neye_offset = 0")), 5,
                     "'channel[0].eye_offset' must be a table");
}

TEST(Config, EnumValuesListTheChoices) {
    expect_one_error(parse(minimal_with("monitor = 1", "monitor = 1\npresent_mode = \"vsync\"")), 5,
                     "is \"vsync\"; expected one of: fifo, mailbox, immediate");
}

TEST(Config, DisplayValuesAreChecked) {
    expect_one_error(parse("[display]\ntarget_hz = 0\n" + kMinimal), 2,
                     "'display.target_hz' must be between 1 and 1000");
    expect_one_error(parse("[display]\nnear_m = -1\n" + kMinimal), 2,
                     "'display.near_m' must be greater than 0");
}

TEST(Config, EveryProblemIsReported) {
    std::string text = minimal_with("monitor = 1", "monitor = -1");
    text = text.replace(text.find("[1920, 1080]"), 12, "[0, 0]");
    const auto r = parse(text + "colour = \"red\"\n");
    EXPECT_FALSE(r.ok());
    EXPECT_EQ(r.errors.size(), 4U);  // monitor, both extents, the unknown key
}

TEST(Config, ErrorsAreInFileOrder) {
    // The unknown key (line 4) is found before the missing field (line 2).
    const auto r = parse(minimal_with("monitor = 1", "monitr = 1"));
    ASSERT_EQ(r.errors.size(), 2U);
    EXPECT_EQ(r.errors[0].line, 2U);
    EXPECT_EQ(r.errors[1].line, 4U);
}

TEST(Config, MissingFileIsReported) {
    const auto r = load_display_config("no/such/file.toml");
    ASSERT_EQ(r.errors.size(), 1U);
    EXPECT_EQ(r.errors[0].line, 0U);
    EXPECT_NE(r.errors[0].message.find("cannot open"), std::string::npos);
}

TEST(Config, DirectoryIsReportedAsNotAFile) {
    const auto r = load_display_config(FOVEA_SOURCE_DIR "/config");
    ASSERT_EQ(r.errors.size(), 1U);
    EXPECT_NE(r.errors[0].message.find("not a regular file"), std::string::npos);
}

TEST(Config, ErrorFormatsAsSourceLineColumn) {
    const ConfigError e{"a.toml", 3, 7, "bad"};
    EXPECT_EQ(e.to_string(), "a.toml:3:7: bad");
}

TEST(Config, TerrainIsOptionalAndChecked) {
    const auto none = parse(kMinimal);
    ASSERT_TRUE(none.ok());
    EXPECT_FALSE(none.config->terrain.has_value());

    const auto r = parse(kMinimal +
                         "[terrain]\ndatabase = \"db/khsv\"\nmax_level = 15\n"
                         "pixel_error = 2.5\n");
    ASSERT_TRUE(r.ok()) << r.errors[0].to_string();
    ASSERT_TRUE(r.config->terrain.has_value());
    EXPECT_EQ(r.config->terrain->database, std::filesystem::path("db/khsv"));  // as written
    EXPECT_EQ(r.config->terrain->max_level, 15);
    EXPECT_DOUBLE_EQ(r.config->terrain->pixel_error, 2.5);
    const auto defaults = parse(kMinimal + "[terrain]\ndatabase = \"db\"\n");
    ASSERT_TRUE(defaults.ok());
    EXPECT_EQ(defaults.config->terrain->max_level, 30);
    EXPECT_DOUBLE_EQ(defaults.config->terrain->pixel_error, 1.0);

    // Line 8 is [terrain]'s first key.
    expect_one_error(parse(kMinimal + "[terrain]\nmax_level = 3\n"), 7, "database");
    expect_one_error(parse(kMinimal + "[terrain]\ndatabase = \"\"\n"), 8, "must name a directory");
    expect_one_error(parse(kMinimal + "[terrain]\ndatabase = \"db\"\nmax_level = 31\n"), 9,
                     "max_level");
    expect_one_error(parse(kMinimal + "[terrain]\ndatabase = \"db\"\npixel_error = 0\n"), 9,
                     "pixel_error");
    expect_one_error(parse(kMinimal + "[terrain]\ndatabase = \"db\"\nlevel = 3\n"), 9, "level");
}

TEST(Config, TerrainDatabaseIsRelativeToTheConfigFile) {
    // config/khsv.toml names "../data/db/khsv": from the repository root.
    const auto r = load_display_config(FOVEA_SOURCE_DIR "/config/khsv.toml");
    ASSERT_TRUE(r.ok()) << r.errors[0].to_string();
    ASSERT_TRUE(r.config->terrain.has_value());
    EXPECT_EQ(r.config->terrain->database.lexically_normal(),
              std::filesystem::path(FOVEA_SOURCE_DIR "/data/db/khsv").lexically_normal());
}

}  // namespace
}  // namespace fovea

namespace fovea {
namespace {

TEST(Config, ParticlesSectionIsOptional) {
    const auto r = parse(kMinimal);
    ASSERT_TRUE(r.ok());
    EXPECT_FALSE(r.config->particles.has_value());
}

TEST(Config, ParticlesSectionReadsItsFields) {
    const auto r = parse(kMinimal + R"(
[particles]
port = 47102
listen_address = "192.168.1.10"
capacity = 50000
fade_s = 0.5
)");
    ASSERT_TRUE(r.ok()) << r.errors[0].to_string();
    ASSERT_TRUE(r.config->particles.has_value());
    const ParticlesConfig& c = *r.config->particles;
    EXPECT_EQ(c.port, 47102);
    EXPECT_EQ(c.listen_address, 0xC0A8010AU);
    EXPECT_EQ(c.capacity, 50000U);
    EXPECT_DOUBLE_EQ(c.fade_s, 0.5);
    const auto d = parse(kMinimal + "[particles]\nport = 9000\n");
    ASSERT_TRUE(d.ok()) << d.errors[0].to_string();
    EXPECT_FALSE(d.config->particles->listen_address.has_value());
    EXPECT_EQ(d.config->particles->capacity, 200000U);
    EXPECT_DOUBLE_EQ(d.config->particles->fade_s, 0.25);
    EXPECT_DOUBLE_EQ(d.config->particles->extinction_m2_per_kg, 320.0);
    EXPECT_DOUBLE_EQ(d.config->particles->forward_scattering, 0.68);
    EXPECT_DOUBLE_EQ(d.config->particles->detail, 0.6);
    EXPECT_DOUBLE_EQ(d.config->particles->detail_size, 2.0);
    EXPECT_DOUBLE_EQ(d.config->particles->swirl, 0.5);
    const auto look = parse(kMinimal + R"(
[particles]
port = 9000
extinction_m2_per_kg = 250.0
albedo = { r = 0.7, g = 0.6, b = 0.5 }
ground_albedo = { r = 0.45, g = 0.33, b = 0.22 }
forward_scattering = 0.4
detail = 0.0
detail_size = 1.5
swirl = 2.0
)");
    ASSERT_TRUE(look.ok()) << look.errors[0].to_string();
    EXPECT_DOUBLE_EQ(look.config->particles->detail, 0.0);
    EXPECT_DOUBLE_EQ(look.config->particles->detail_size, 1.5);
    EXPECT_DOUBLE_EQ(look.config->particles->swirl, 2.0);
    EXPECT_DOUBLE_EQ(look.config->particles->extinction_m2_per_kg, 250.0);
    EXPECT_DOUBLE_EQ(look.config->particles->albedo[2], 0.5);
    ASSERT_TRUE(look.config->particles->ground_albedo.has_value());
    EXPECT_DOUBLE_EQ((*look.config->particles->ground_albedo)[0], 0.45);
    EXPECT_FALSE(d.config->particles->ground_albedo.has_value());  // the atmosphere's
    EXPECT_DOUBLE_EQ(look.config->particles->forward_scattering, 0.4);
    EXPECT_TRUE(d.config->particles->self_shadowing);
    EXPECT_EQ(d.config->particles->slices, 32U);
    EXPECT_EQ(d.config->particles->light_buffer, 512U);
    EXPECT_FALSE(d.config->particles->half_resolution);
    const auto cost = parse(kMinimal + R"(
[particles]
port = 9000
self_shadowing = false
slices = 16
light_buffer = 256
resolution = "half"
)");
    ASSERT_TRUE(cost.ok()) << cost.errors[0].to_string();
    EXPECT_FALSE(cost.config->particles->self_shadowing);
    EXPECT_EQ(cost.config->particles->slices, 16U);
    EXPECT_EQ(cost.config->particles->light_buffer, 256U);
    EXPECT_TRUE(cost.config->particles->half_resolution);
}

TEST(Config, ParticlesSectionIsChecked) {
    const std::string head = kMinimal + "[particles]\n";  // [particles] is line 7
    expect_one_error(parse(head + "capacity = 10\n"), 7, "missing 'particles.port'");
    expect_one_error(parse(head + "port = 0\n"), 8, "particles.port");
    expect_one_error(parse(head + "port = 9000\nlisten_address = \"1.2.3\"\n"), 9, "IPv4 address");
    expect_one_error(parse(head + "port = 9000\ncapacity = 0\n"), 9, "particles.capacity");
    expect_one_error(parse(head + "port = 9000\nfade_s = -1\n"), 9, "particles.fade_s");
    expect_one_error(parse(head + "port = 9000\nrate = 3\n"), 9, "rate");
    expect_one_error(parse(head + "port = 9000\nextinction_m2_per_kg = 0\n"), 9,
                     "particles.extinction_m2_per_kg");
    expect_one_error(parse(head + "port = 9000\nalbedo = { r = 1.2, g = 0.5, b = 0.5 }\n"), 9,
                     "particles.albedo");
    expect_one_error(parse(head + "port = 9000\nground_albedo = { r = 0.4, g = -0.1, b = 0.2 }\n"),
                     9, "particles.ground_albedo");
    expect_one_error(parse(head + "port = 9000\nforward_scattering = 1.0\n"), 9,
                     "particles.forward_scattering");
    expect_one_error(parse(head + "port = 9000\ndetail = 1.5\n"), 9, "particles.detail");
    expect_one_error(parse(head + "port = 9000\ndetail_size = 0\n"), 9, "particles.detail_size");
    expect_one_error(parse(head + "port = 9000\nswirl = -1\n"), 9, "particles.swirl");
    expect_one_error(parse(head + "port = 9000\nerosion = 1.5\n"), 9, "particles.erosion");
    expect_one_error(parse(head + "port = 9000\nself_shadowing = 1\n"), 9,
                     "particles.self_shadowing");
    expect_one_error(parse(head + "port = 9000\nslices = 0\n"), 9, "particles.slices");
    expect_one_error(parse(head + "port = 9000\nlight_buffer = 4096\n"), 9,
                     "particles.light_buffer");
    expect_one_error(parse(head + "port = 9000\nresolution = \"quarter\"\n"), 9, "full, half");
    expect_one_error(parse(head + "port = 9000\nrenderer = \"voxels\"\n"), 9, "puffs, volume");
    // D-055: a group is multicast, and not the local control block.
    expect_one_error(parse(head + "port = 9000\ngroup = \"192.168.1.20\"\n"), 9, "multicast");
    expect_one_error(parse(head + "port = 9000\ngroup = \"224.0.0.251\"\n"), 9, "multicast");
    expect_one_error(parse(head + "port = 9000\ngroup = \"239.1\"\n"), 9, "multicast");
}

// D-059: entities' models, their keys and checks; a relative file is the
// config file's.
TEST(Config, EntityModels) {
    const std::string terrain = "[terrain]\ndatabase = \"db\"\n";  // lines 7-8
    const auto r = parse(kMinimal + terrain +
                         "[[entity_model]]\nentity = 3\nfile = \"m/heli.glb\"\n"
                         "offset_m = { x = 1.0, y = 0.0, z = 3.3 }\n");
    ASSERT_TRUE(r.ok()) << r.errors[0].to_string();
    ASSERT_EQ(r.config->entity_models.size(), 1U);
    const EntityModelConfig& m = r.config->entity_models[0];
    EXPECT_EQ(m.entity, 3U);
    EXPECT_EQ(m.file, std::filesystem::path("m/heli.glb"));
    EXPECT_EQ(m.offset_m, DVec3(1.0, 0.0, 3.3));
    const auto d = parse(kMinimal + terrain + "[[entity_model]]\nfile = \"a.glb\"\n");
    EXPECT_TRUE(parse(kMinimal + terrain + "[[entity_model]]\nfile = \"A.GLB\"\n").ok());
    ASSERT_TRUE(d.ok()) << d.errors[0].to_string();
    EXPECT_EQ(d.config->entity_models[0].entity, 0U);
    EXPECT_EQ(d.config->entity_models[0].offset_m, DVec3(0.0));
    // [[entity_model]] on line 9, its keys from 10.
    expect_one_error(parse(kMinimal + terrain + "[[entity_model]]\nfile = \"a.gltf\"\n"), 10,
                     ".glb");
    expect_one_error(parse(kMinimal + terrain + "[[entity_model]]\nentity = 0\n"), 9, "file");
    expect_one_error(parse(kMinimal + terrain + "[[entity_model]]\nfile = \"a.glb\"\nscale = 2\n"),
                     11, "scale");
    expect_one_error(parse(kMinimal + "[[entity_model]]\nfile = \"a.glb\"\n"), 7,
                     "needs [terrain]");
    std::string nine = kMinimal + terrain;
    for (int i = 0; i < 9; ++i) {
        nine += "[[entity_model]]\nfile = \"a.glb\"\n";
    }
    EXPECT_FALSE(parse(nine).ok());

    // Its articulated parts (D-063): IDs and nodes, each distinct.
    const std::string with = kMinimal + terrain + "[[entity_model]]\nfile = \"a.glb\"\n";
    const auto parts = parse(with + R"(parts = [{ id = 1, node = "main_rotor" },
         { id = 2, node = "tail_rotor" }]
)");
    ASSERT_TRUE(parts.ok()) << parts.errors[0].to_string();
    ASSERT_EQ(parts.config->entity_models[0].parts.size(), 2U);
    EXPECT_EQ(parts.config->entity_models[0].parts[0].id, 1);
    EXPECT_EQ(parts.config->entity_models[0].parts[0].node, "main_rotor");
    EXPECT_EQ(parts.config->entity_models[0].parts[1].id, 2);
    EXPECT_EQ(parts.config->entity_models[0].parts[1].node, "tail_rotor");
    EXPECT_TRUE(parse(with + "parts = []\n").ok());
    EXPECT_TRUE(d.config->entity_models[0].parts.empty());
    expect_one_error(parse(with + R"(parts = [{ id = 1, node = "a" }, { id = 1, node = "b" }])"),
                     11, "another part's too");
    expect_one_error(parse(with + R"(parts = [{ id = 1, node = "a" }, { id = 2, node = "a" }])"),
                     11, "another part's too");
    expect_one_error(parse(with + R"(parts = [{ id = 256, node = "a" }])"), 11, "id");
    // A bad ID is one error, not also another part's 0.
    expect_one_error(parse(with + R"(parts = [{ id = 0, node = "a" }, { id = 300, node = "b" }])"),
                     11, "id");
    expect_one_error(parse(with + R"(parts = [{ node = "a" }])"), 11, "id");
    expect_one_error(parse(with + R"(parts = [{ id = 1, node = "" }])"), 11, "node");
    expect_one_error(parse(with + R"(parts = [{ id = 1, node = "a", axis = "z" }])"), 11, "axis");
    expect_one_error(parse(with + "parts = \"main_rotor\"\n"), 11, "list of tables");
    std::string many = "parts = [";
    for (int i = 0; i < 9; ++i) {
        many += "{ id = " + std::to_string(i) + ", node = \"n" + std::to_string(i) + "\" },";
    }
    expect_one_error(parse(with + many + "]\n"), 11, "at most 8");

    // Read from a file: relative to its directory.
    const auto dir = std::filesystem::temp_directory_path() / "fovea-config-entity-model";
    std::filesystem::create_directories(dir);
    {
        std::ofstream out(dir / "c.toml");
        out << kMinimal << terrain << "[[entity_model]]\nfile = \"models/heli.glb\"\n";
    }
    const auto f = load_display_config(dir / "c.toml");
    ASSERT_TRUE(f.ok()) << f.errors[0].to_string();
    EXPECT_EQ(f.config->entity_models[0].file, dir / "models/heli.glb");
}

// Infrared channels (D-061): the mode, the sensor's look, the air's temperature.
TEST(Config, InfraredChannels) {
    const auto d = parse(kMinimal);
    ASSERT_TRUE(d.ok());
    EXPECT_EQ(d.config->channels[0].mode, ChannelMode::visual);
    EXPECT_EQ(d.config->environment.air_temperature_c, 15.0);

    const auto r = parse("[environment]\nair_temperature_c = -5.5\n" +
                         minimal_with("monitor = 1\n",
                                      "monitor = 1\nmode = \"infrared\"\n"
                                      "sensor = { polarity = \"black_hot\", level_k = 290.0, "
                                      "span_k = 20.0, noise_k = 0.0, blur_px = 1.5 }\n"));
    ASSERT_TRUE(r.ok()) << r.errors.at(0).to_string();
    const ChannelConfig& c = r.config->channels[0];
    EXPECT_EQ(c.mode, ChannelMode::infrared);
    EXPECT_EQ(c.sensor.polarity, Polarity::black_hot);
    EXPECT_EQ(c.sensor.level_k, 290.0);
    EXPECT_EQ(c.sensor.span_k, 20.0);
    EXPECT_EQ(c.sensor.noise_k, 0.0);
    EXPECT_EQ(c.sensor.blur_px, 1.5);
    EXPECT_EQ(r.config->environment.air_temperature_c, -5.5);

    // Defaults: the scene's level and span.
    const auto a = parse(minimal_with("monitor = 1\n", "monitor = 1\nmode = \"infrared\"\n"));
    ASSERT_TRUE(a.ok());
    EXPECT_TRUE(std::isnan(a.config->channels[0].sensor.level_k));
    EXPECT_TRUE(std::isnan(a.config->channels[0].sensor.span_k));

    expect_one_error(parse(minimal_with("monitor = 1\n", "monitor = 1\nmode = \"thermal\"\n")), 5,
                     "mode");
    expect_one_error(parse(minimal_with("monitor = 1\n",
                                        "monitor = 1\nsensor = { polarity = \"black_hot\" }\n")),
                     5, "infrared channel's");
    for (const char* bad : {"polarity = \"green_hot\"", "span_k = 0.1", "level_k = 500.0",
                            "noise_k = -1.0", "blur_px = 2.0", "gain = 2.0"}) {
        const auto e =
            parse(minimal_with("monitor = 1\n", "monitor = 1\nmode = \"infrared\"\nsensor = { " +
                                                    std::string(bad) + " }\n"));
        EXPECT_FALSE(e.ok()) << bad;
    }
    EXPECT_FALSE(parse("[environment]\nair_temperature_c = 80\n" + kMinimal).ok());
    // The air at the ground (D-062): range, humidity, wind.
    const auto g = parse(
        "[environment]\nair_temperature_range_k = 18.5\nrelative_humidity_pct = 35\n"
        "surface_wind_mps = 4.5\n" +
        kMinimal);
    ASSERT_TRUE(g.ok()) << g.errors.at(0).to_string();
    EXPECT_EQ(g.config->environment.air_temperature_range_k, 18.5);
    EXPECT_EQ(g.config->environment.relative_humidity_pct, 35.0);
    EXPECT_EQ(g.config->environment.surface_wind_mps, 4.5);
    EXPECT_EQ(d.config->environment.surface_wind_mps, 2.0);  // FAO-56's, unknown
    for (const char* bad : {"air_temperature_range_k = -1", "air_temperature_range_k = 50",
                            "relative_humidity_pct = 0", "relative_humidity_pct = 101",
                            "surface_wind_mps = -0.5", "surface_wind_mps = 25"}) {
        EXPECT_FALSE(parse("[environment]\n" + std::string(bad) + "\n" + kMinimal).ok()) << bad;
    }
}

// D-057: an observer channel, its defaults and checks.
TEST(Config, ObserverChannels) {
    const auto r = parse(kMinimal +
                         "observer = { mode = \"tether\", distance_m = 80, "
                         "azimuth_deg = 200, elevation_deg = 15 }\n");
    ASSERT_TRUE(r.ok()) << r.errors[0].to_string();
    const auto& ob = r.config->channels[0].observer;
    ASSERT_TRUE(ob.has_value());
    EXPECT_EQ(ob->mode, ObserverMode::tether);
    EXPECT_DOUBLE_EQ(ob->distance_m, 80.0);
    EXPECT_DOUBLE_EQ(ob->azimuth_deg, 200.0);
    EXPECT_DOUBLE_EQ(ob->elevation_deg, 15.0);
    const auto d = parse(kMinimal + "observer = {}\n");
    ASSERT_TRUE(d.ok()) << d.errors[0].to_string();
    EXPECT_EQ(d.config->channels[0].observer->mode, ObserverMode::orbit);
    EXPECT_FALSE(parse(kMinimal).config->channels[0].observer.has_value());
    // [[channel]] is line 2; its keys 3-6; the observer line 7.
    expect_one_error(parse(kMinimal + "observer = { mode = \"chase\" }\n"), 7,
                     "orbit, tether, top_down");
    expect_one_error(parse(kMinimal + "observer = { distance_m = 1 }\n"), 7, "distance_m");
    expect_one_error(parse(kMinimal + "observer = { elevation_deg = 95 }\n"), 7, "elevation_deg");
    expect_one_error(parse(kMinimal + "observer = { zoom = 2 }\n"), 7, "zoom");
    expect_one_error(parse(kMinimal + "observer = 3\n"), 7, "must be a table");
    expect_one_error(parse(kMinimal + "eye_offset = { x = 1, y = 0, z = 0 }\nobserver = {}\n"), 7,
                     "an observer channel has none");
}

// D-055: a group joined on an interface.
TEST(Config, ParticlesJoinAGroup) {
    const auto c = parse(kMinimal +
                         "[particles]\nport = 9000\ngroup = \"239.255.77.2\"\n"
                         "listen_address = \"192.168.77.10\"\n");
    ASSERT_TRUE(c.ok()) << c.errors[0].to_string();
    ASSERT_TRUE(c.config->particles.has_value());
    EXPECT_EQ(c.config->particles->group, 0xEFFF4D02U);
    EXPECT_EQ(c.config->particles->listen_address, 0xC0A84D0AU);
    const auto none = parse(kMinimal + "[particles]\nport = 9000\n");
    ASSERT_TRUE(none.ok()) << none.errors[0].to_string();
    EXPECT_FALSE(none.config->particles->group.has_value());
}

// [dis] (D-066): other simulations' entities over DIS.
TEST(Config, Dis) {
    EXPECT_FALSE(parse(kMinimal).config->dis.has_value());
    const auto r = parse(kMinimal + "[dis]\nport = 3000\nexercise = 1\n");
    ASSERT_TRUE(r.ok()) << r.errors[0].to_string();
    const DisConfig& d = *r.config->dis;
    EXPECT_EQ(d.port, 3000);
    EXPECT_EQ(d.exercise, 1);
    EXPECT_FALSE(d.group.has_value());
    EXPECT_EQ(d.timeout_s, 12.0);  // IEEE 1278.1-2012 Table 25's defaults
    EXPECT_EQ(d.stationary_timeout_s, 144.0);
    EXPECT_EQ(d.capacity, 1024U);
    const auto full = parse(kMinimal + R"([dis]
port = 3001
exercise = 7
listen_address = "192.168.77.20"
group = "239.1.2.3"
timeout_s = 30
stationary_timeout_s = 180
capacity = 64
)");
    ASSERT_TRUE(full.ok()) << full.errors[0].to_string();
    EXPECT_EQ(full.config->dis->exercise, 7);
    EXPECT_EQ(*full.config->dis->group, 0xEF010203U);
    EXPECT_EQ(full.config->dis->timeout_s, 30.0);
    EXPECT_EQ(full.config->dis->capacity, 64U);
    // [dis] on line 7, its keys from 8.
    expect_one_error(parse(kMinimal + "[dis]\nexercise = 1\n"), 7, "port");
    expect_one_error(parse(kMinimal + "[dis]\nport = 3000\n"), 7, "exercise");
    expect_one_error(parse(kMinimal + "[dis]\nport = 3000\nexercise = 0\n"), 9, "exercise");
    expect_one_error(parse(kMinimal + "[dis]\nport = 3000\nexercise = 1\ngroup = \"10.0.0.1\"\n"),
                     10, "multicast");
    expect_one_error(parse(kMinimal + "[dis]\nport = 3000\nexercise = 1\ntimeout_s = 0\n"), 10,
                     "timeout_s");
    expect_one_error(parse(kMinimal + "[dis]\nport = 3000\nexercise = 1\nheartbeat = 5\n"), 10,
                     "heartbeat");
    expect_one_error(parse(kMinimal + "[dis]\nport = 3000\nexercise = 1\ncapacity = 5000\n"), 10,
                     "capacity");
}

// [[dis.model]] (D-068): DIS entity type patterns and their models.
TEST(Config, DisModels) {
    const std::string terrain = "[terrain]\ndatabase = \"db\"\n";
    const std::string dis = "[dis]\nport = 3000\nexercise = 1\n";
    const auto r = parse(kMinimal + terrain + dis + R"([[dis.model]]
type = "1.2.225.21.2.1.0"
file = "uh60a.glb"
offset_m = { x = 0.4, y = 0.0, z = 1.0 }
[[dis.model]]
type = "1.2.225.21"
file = "helo.glb"
[[dis.model]]
type = "1.*.225"
file = "us.glb"
)");
    ASSERT_TRUE(r.ok()) << r.errors[0].to_string();
    const auto& m = r.config->dis->models;
    ASSERT_EQ(m.size(), 3U);
    EXPECT_EQ(m[0].value, 0x010200E115020100ULL);  // every field, as dis::type_key packs them
    EXPECT_EQ(m[0].mask, 0xFFFFFFFFFFFFFFFFULL);
    EXPECT_EQ(*m[0].offset_m, DVec3(0.4, 0.0, 1.0));
    EXPECT_EQ(m[1].value, 0x010200E115000000ULL);  // the rest left out: any
    EXPECT_EQ(m[1].mask, 0xFFFFFFFFFF000000ULL);
    EXPECT_FALSE(m[1].offset_m.has_value());
    EXPECT_EQ(m[2].value, 0x010000E100000000ULL);  // * in the middle
    EXPECT_EQ(m[2].mask, 0xFF00FFFF00000000ULL);
    const auto bad = [&](const std::string& type) {
        return parse(kMinimal + terrain + dis + "[[dis.model]]\ntype = \"" + type +
                     "\"\nfile = \"a.glb\"\n");
    };
    // At most kMaxRemoteModels patterns (D-070: 64).
    const auto patterns = [&](std::size_t n) {
        std::string text = kMinimal + terrain + dis;
        for (std::size_t i = 0; i < n; ++i) {
            text +=
                "[[dis.model]]\ntype = \"1." + std::to_string(i % 200) + "\"\nfile = \"a.glb\"\n";
        }
        return parse(text);
    };
    EXPECT_TRUE(patterns(kMaxRemoteModels).ok());
    EXPECT_FALSE(patterns(kMaxRemoteModels + 1).ok());
    EXPECT_EQ(kMaxRemoteModels, 64U);
    for (const char* t : {"1.2.70000", "256", "1.2.3.4.5.6.7.8", "1..2", "1.a", "", "1.-2"}) {
        EXPECT_FALSE(bad(t).ok()) << t;
    }
    EXPECT_TRUE(bad("*").ok());
    // Models need [terrain] (drawn with the database's).
    EXPECT_FALSE(parse(kMinimal + dis + "[[dis.model]]\ntype = \"1\"\nfile = \"a.glb\"\n").ok());
    EXPECT_FALSE(
        parse(kMinimal + terrain + dis + "[[dis.model]]\ntype = \"1\"\nfile = \"a.obj\"\n").ok());
    // Read from a file: relative to its directory.
    const auto dir = std::filesystem::temp_directory_path() / "fovea-config-dis-model";
    std::filesystem::create_directories(dir);
    {
        std::ofstream out(dir / "c.toml");
        out << kMinimal << terrain << dis << "[[dis.model]]\ntype = \"1\"\nfile = \"m/a.glb\"\n";
    }
    const auto f = load_display_config(dir / "c.toml");
    ASSERT_TRUE(f.ok()) << f.errors[0].to_string();
    EXPECT_EQ(f.config->dis->models[0].file, dir / "m/a.glb");
}

}  // namespace
}  // namespace fovea
