#include <chrono>
#include <cmath>
#include <filesystem>
#include <memory>
#include <optional>
#include <string>
#include <thread>

#include <gtest/gtest.h>

#include "flight.hpp"
#include "fovea/core/geodesy.hpp"
#include "fovea/net/cigi_adapter.hpp"
#include "fovea/net/host_thread.hpp"
#include "script.hpp"
#include "session.hpp"

namespace fovea::test_host {
namespace {

FlightState start_at(double heading, double speed) {
    FlightState s;
    s.position = {34.6, -86.8, 500.0};
    s.attitude.yaw_deg = heading;
    s.speed_mps = speed;
    return s;
}

// Ground distance north and east between two points, from their ECEF
// positions in the local level at the first (straight line; fine at a few
// km).
DVec3 ned_between(const Geodetic& a, const Geodetic& b) {
    return glm::transpose(ned_to_ecef(a.lat_deg, a.lon_deg)) *
           (geodetic_to_ecef(b) - geodetic_to_ecef(a));
}

void fly(Flight& f, double seconds, double dt = 1.0 / 60.0) {
    for (double t = 0.0; t < seconds - 1e-9; t += dt) {
        f.step(dt);
    }
}

TEST(TestHostFlight, StraightAndLevelCoversSpeedTimesTime) {
    Segment s;
    s.kind = Segment::Kind::straight;
    s.duration_s = 100.0;
    s.speed_mps = 50.0;
    Flight f(start_at(90.0, 50.0), {s}, false);
    const Geodetic from = f.state().position;
    fly(f, 10.0);
    const DVec3 d = ned_between(from, f.state().position);
    EXPECT_NEAR(d.y, 500.0, 0.05);  // east, 500 m (a hair less along the curve)
    EXPECT_NEAR(d.x, 0.0, 0.05);
    EXPECT_NEAR(f.state().position.alt_m, 500.0, 1e-9);
    EXPECT_DOUBLE_EQ(f.state().attitude.roll_deg, 0.0);
}

TEST(TestHostFlight, ClimbSetsPitchAndAltitude) {
    Segment s;
    s.kind = Segment::Kind::straight;
    s.duration_s = 100.0;
    s.speed_mps = 50.0;
    s.climb_mps = 5.0;
    Flight f(start_at(0.0, 50.0), {s}, false);
    fly(f, 10.0);
    EXPECT_NEAR(f.state().position.alt_m, 550.0, 1e-6);
    // Eased to atan(5/50) = 5.71 degrees, well within 10 s at 30 deg/s.
    EXPECT_NEAR(f.state().attitude.pitch_deg, glm::degrees(std::atan2(5.0, 50.0)), 1e-9);
}

TEST(TestHostFlight, ACoordinatedTurnBanksAndComesRound) {
    Segment s;
    s.kind = Segment::Kind::turn;
    s.duration_s = 30.0;  // 360 degrees at 12 deg/s
    s.speed_mps = 50.0;
    s.turn_rate_dps = 12.0;
    Flight f(start_at(0.0, 50.0), {s}, false);
    const Geodetic from = f.state().position;
    fly(f, 15.0);
    // Half way: heading 180, banked right by atan(v * omega / g).
    EXPECT_NEAR(f.state().attitude.yaw_deg, 180.0, 0.3);
    EXPECT_NEAR(f.state().attitude.roll_deg,
                glm::degrees(std::atan(50.0 * glm::radians(12.0) / kGravity)), 1e-9);
    fly(f, 15.0);
    // A full circle (radius v / omega = 239 m) ends near where it began.
    EXPECT_NEAR(std::fmod(f.state().attitude.yaw_deg + 180.0, 360.0) - 180.0, 0.0, 0.3);
    EXPECT_LT(glm::length(ned_between(from, f.state().position)), 2.0);
}

TEST(TestHostFlight, AFigureEightTurnsBothWaysAndCloses) {
    Segment s;
    s.kind = Segment::Kind::figure_eight;
    s.speed_mps = 40.0;
    s.turn_rate_dps = 15.0;
    s.duration_s = 720.0 / 15.0;
    Flight f(start_at(0.0, 40.0), {s}, false);
    const Geodetic from = f.state().position;
    fly(f, 12.0);
    EXPECT_GT(f.state().attitude.roll_deg, 10.0);  // right first
    fly(f, 24.0);
    EXPECT_LT(f.state().attitude.roll_deg, -10.0);  // then left
    fly(f, 12.05);  // 48 s in all (a little over: the steps' sum rounds)
    EXPECT_TRUE(f.finished());
    // Back near the start (the bank eases in and out, so not exactly).
    EXPECT_LT(glm::length(ned_between(from, f.state().position)), 15.0);
}

TEST(TestHostFlight, RollsGoAllTheWayRoundThenLevel) {
    Segment roll;
    roll.kind = Segment::Kind::roll;
    roll.duration_s = 4.0;
    roll.speed_mps = 50.0;
    roll.roll_rate_dps = 90.0;
    Segment level;
    level.kind = Segment::Kind::straight;
    level.duration_s = 10.0;
    level.speed_mps = 50.0;
    Flight f(start_at(0.0, 50.0), {roll, level}, false);
    fly(f, 1.0);
    EXPECT_NEAR(f.state().attitude.roll_deg, 90.0, 1.6);
    fly(f, 1.0);
    EXPECT_NEAR(std::abs(f.state().attitude.roll_deg), 180.0, 1.6);  // inverted
    fly(f, 2.0);
    EXPECT_NEAR(f.state().attitude.roll_deg, 0.0, 1.6);  // once round
    fly(f, 5.0);
    EXPECT_DOUBLE_EQ(f.state().attitude.roll_deg, 0.0);
}

TEST(TestHostFlight, ClimbNeverOutrunsSpeed) {
    // From a standstill, a climb of 20 m/s at a target of 50 m/s: while the
    // speed eases up, the climb is held to it.
    Segment s;
    s.kind = Segment::Kind::straight;
    s.duration_s = 100.0;
    s.speed_mps = 50.0;
    s.climb_mps = 20.0;
    Flight f(start_at(0.0, 0.0), {s}, false);
    double before = f.state().position.alt_m;
    for (int i = 0; i < 60; ++i) {  // the first second: speed up to 10 m/s
        f.step(1.0 / 60.0);
        const double climbed = f.state().position.alt_m - before;
        EXPECT_LE(climbed, f.state().speed_mps / 60.0 + 1e-12);
        before = f.state().position.alt_m;
    }
}

TEST(TestHostFlight, AStepAcrossSegmentsIsSplit) {
    // One 2 s step over a 1 s straight then a 12 deg/s turn: 1 s of each
    // (the turn's 12 degrees), not 2 s of straight.
    Segment straight;
    straight.kind = Segment::Kind::straight;
    straight.duration_s = 1.0;
    straight.speed_mps = 50.0;
    Segment turn;
    turn.kind = Segment::Kind::turn;
    turn.duration_s = 30.0;
    turn.speed_mps = 50.0;
    turn.turn_rate_dps = 12.0;
    Flight f(start_at(0.0, 50.0), {straight, turn}, false);
    f.step(2.0);
    EXPECT_EQ(f.segment_index(), 1U);
    EXPECT_NEAR(f.state().attitude.yaw_deg, 12.0, 1e-9);
}

TEST(TestHostFlight, LoopsOrHolds) {
    Segment s;
    s.kind = Segment::Kind::hold;
    s.duration_s = 1.0;
    Flight once(start_at(0.0, 0.0), {s, s}, false);
    fly(once, 3.0);
    EXPECT_TRUE(once.finished());
    Flight looping(start_at(0.0, 0.0), {s, s}, true);
    fly(looping, 3.5);
    EXPECT_FALSE(looping.finished());
    EXPECT_EQ(looping.segment_index(), 1U);
}

TEST(TestHostScript, ExampleScriptsLoad) {
    int scripts = 0;
    for (const auto& f :
         std::filesystem::directory_iterator(FOVEA_SOURCE_DIR "/tools/cigi-test-host/scripts")) {
        if (f.path().extension() != ".toml") {
            continue;
        }
        const auto r = load_script(f.path());
        EXPECT_TRUE(r.script.has_value())
            << f.path() << ": " << (r.errors.empty() ? "" : r.errors[0]);
        ++scripts;
    }
    EXPECT_GE(scripts, 9);
}

// A segment's environment (milestone 6 step 7): Celestial Sphere Control
// from the date, time and time_runs, Atmosphere Control from the
// visibility, a Weather Control for each layer.
TEST(TestHostScript, SegmentsSetTheEnvironment) {
    const std::string head = R"([ig]
address = "127.0.0.1"
port = 8004
[start]
lat = 34.6
lon = -86.8
alt = 300.0
)";
    const auto r = parse_script(head + R"([[segment]]
kind = "hold"
duration = 5.0
[[segment]]
kind = "hold"
duration = 5.0
date = 2026-11-03
time = 06:10:00
time_runs = false
visibility = 8000.0
[[segment.layer]]
id = 0
base = 180.0
thickness = 60.0
visibility = 300.0
[[segment.layer]]
id = 4
enable = false
)",
                                "s.toml");
    ASSERT_TRUE(r.script.has_value()) << r.errors.at(0);
    ASSERT_EQ(r.script->environment.size(), 2U);
    EXPECT_TRUE(r.script->environment[0].empty());
    const EnvironmentChange& e = r.script->environment[1];
    ASSERT_TRUE(e.celestial.has_value());
    EXPECT_TRUE(e.celestial->date_time_valid);
    EXPECT_FALSE(e.celestial->ephemeris_enable);
    EXPECT_EQ(e.celestial->date, 11032026U);  // MMDDYYYY
    EXPECT_EQ(e.celestial->hour, 6);
    EXPECT_EQ(e.celestial->minute, 10);
    ASSERT_TRUE(e.atmosphere.has_value());
    EXPECT_EQ(e.atmosphere->visibility_range_m, 8000.0F);
    ASSERT_EQ(e.weather.size(), 2U);
    EXPECT_EQ(e.weather[0].layer_id, 0);
    EXPECT_TRUE(e.weather[0].weather_enable);
    EXPECT_EQ(e.weather[0].base_elevation_m, 180.0F);
    EXPECT_EQ(e.weather[0].thickness_m, 60.0F);
    EXPECT_EQ(e.weather[0].visibility_range_m, 300.0F);
    EXPECT_EQ(e.weather[1].layer_id, 4);
    EXPECT_FALSE(e.weather[1].weather_enable);

    for (const char* bad : {"date = 2026-11-03\n", "date = 2026-11-03\ntime = 06:10:30\n",
                            "date = 1900-01-01\ntime = 06:10:00\n", "[[segment.layer]]\nid = 0\n",
                            "[[segment.layer]]\nid = 1.5\nenable = false\n"}) {
        EXPECT_FALSE(
            parse_script(head + "[[segment]]\nkind = \"hold\"\nduration = 5.0\n" + bad, "s.toml")
                .script.has_value())
            << bad;
    }
}

// [host]'s port defaults to Fovea's host_port (8005), and what it sends to
// network byte order, as Fovea's do (Integration 1 step 2).
TEST(TestHostScript, HostPortAndByteOrder) {
    const std::string head = R"([ig]
address = "127.0.0.1"
port = 8004
[start]
lat = 34.6
lon = -86.8
alt = 300.0
[[segment]]
kind = "hold"
duration = 5.0
)";
    const auto plain = parse_script(head, "s.toml");
    ASSERT_TRUE(plain.script.has_value()) << plain.errors[0];
    EXPECT_EQ(plain.script->host_port, 8005);
    EXPECT_EQ(plain.script->byte_order, cigi::ByteOrder::network);
    const auto native =
        parse_script(head + "[host]\nport = 0\nbyte_order = \"native\"\n", "s.toml");
    ASSERT_TRUE(native.script.has_value()) << native.errors[0];
    EXPECT_EQ(native.script->host_port, 0);
    EXPECT_EQ(native.script->byte_order, cigi::ByteOrder::native);
    const auto bad = parse_script(head + "[host]\nbyte_order = \"little\"\n", "s.toml");
    ASSERT_EQ(bad.errors.size(), 1U);
    EXPECT_NE(bad.errors[0].find("s.toml:12: 'byte_order' in [host] must be"), std::string::npos)
        << bad.errors[0];
}

TEST(TestHostScript, MistakesAreReportedWithTheirLines) {
    const std::string text = R"([ig]
address = "1.2.3"
port = 8004
[start]
lat = 34.6
lon = -86.8
alt = 300.0
[[segment]]
kind = "loop_the_loop"
duration = 5.0
[[segment]]
kind = "figure_eight"
speed = 40.0
[[segment]]
kind = "straight"
duration = 5.0
speed = 10.0
climb = 20.0
)";
    const auto r = parse_script(text, "s.toml");
    ASSERT_FALSE(r.script.has_value());
    ASSERT_EQ(r.errors.size(), 4U);  // in file order
    EXPECT_NE(r.errors[0].find("s.toml:2: 'address' in [ig] must be an IPv4 address"),
              std::string::npos)
        << r.errors[0];
    EXPECT_NE(r.errors[1].find("s.toml:9:"), std::string::npos) << r.errors[1];
    EXPECT_NE(r.errors[2].find("needs a 'turn_rate'"), std::string::npos) << r.errors[2];
    EXPECT_NE(r.errors[3].find("'climb' can't be faster than 'speed'"), std::string::npos)
        << r.errors[3];
}

TEST(TestHostSession, FliesFoveasAdapterOverLoopback) {
    // The test host against Fovea's CIGI adapter, in one process: the host
    // asks for Operate, waits for it, then sends entity 0; Start of Frame
    // comes back for each IG frame.
    auto scene = std::make_unique<SceneState>();
    FrameStartRing frames;
    CigiAdapterOptions ig_options;
    ig_options.address = kLoopback;
    CigiAdapter adapter(ig_options, &frames);
    HostThread network(adapter, *scene);
    network.start();

    Session session({kLoopback, adapter.port()}, 0, kLoopback);
    Segment s;
    s.kind = Segment::Kind::straight;
    s.duration_s = 100.0;
    s.speed_mps = 60.0;
    Flight flight(start_at(0.0, 60.0), {s}, false);
    auto last = std::chrono::steady_clock::now();
    // 60 frames: host frames, and IG frame starts as a render loop would
    // push them; between them the host reads Start of Frames as they come.
    // A count, not a time, so a coarse timer can't starve it.
    for (std::uint64_t ig_frame = 0; ig_frame < 60; ++ig_frame) {
        session.wait_until(now() + std::chrono::milliseconds(10));
        const auto t = std::chrono::steady_clock::now();
        (void)frames.try_push({ig_frame, t});
        if (session.operating()) {
            flight.step(std::chrono::duration<double>(t - last).count());
        }
        last = t;
        session.send_frame(flight.state(), t);
    }
    session.wait_until(now() + std::chrono::milliseconds(50));  // the last replies
    network.stop();

    EXPECT_TRUE(session.operating());
    EXPECT_GT(session.stats().start_of_frames, 40U);
    // Timed on arrival: well under a frame on loopback (the adapter waits
    // at most 1 ms, the host reads as they come).
    EXPECT_LT(session.stats().round_trip_mean_ms, 8.0);
    EXPECT_GT(session.stats().round_trips, 10U);
    const EntityState* e = find_entity(scene->latest(), 0);
    ASSERT_NE(e, nullptr);
    // Where the IG has entity 0 is where the host last sent it (within one
    // frame of flight: 60 m/s for 16 ms).
    const DVec3 sent = geodetic_to_ecef(flight.state().position);
    EXPECT_LT(glm::length(e->cur.ecef - sent), 2.0);
    EXPECT_EQ(adapter.stats().rejected_messages, 0U);
}

// [[articulation]] (D-063): entity 0's parts turning steadily.
TEST(TestHostScript, ArticulationsTurnParts) {
    const std::string head = R"([ig]
address = "127.0.0.1"
port = 8004
[start]
lat = 34.6
lon = -86.8
alt = 300.0
[[segment]]
kind = "hold"
duration = 5.0
)";
    const auto r = parse_script(head + R"([[articulation]]
part = 1
dof = "yaw"
rate_dps = 1548.0
[[articulation]]
part = 2
dof = "roll"
rate_dps = -7200.0
)",
                                "s.toml");
    ASSERT_TRUE(r.script.has_value()) << (r.errors.empty() ? "" : r.errors[0]);
    ASSERT_EQ(r.script->articulations.size(), 2U);
    EXPECT_EQ(r.script->articulations[0].part, 1);
    EXPECT_EQ(r.script->articulations[0].dof, cigi::DofSelect::yaw);
    EXPECT_EQ(r.script->articulations[0].rate_dps, 1548.0);
    EXPECT_EQ(r.script->articulations[1].dof, cigi::DofSelect::roll);
    EXPECT_EQ(r.script->articulations[1].rate_dps, -7200.0);
    for (const char* bad :
         {"part = 256\ndof = \"yaw\"\nrate_dps = 1.0\n",
          "part = 1\ndof = \"x_offset\"\nrate_dps = 1.0\n",
          "part = 1\ndof = \"pitch\"\nrate_dps = 1.0\n",
          "part = 1.5\ndof = \"yaw\"\nrate_dps = 1.0\n", "part = 1\ndof = \"yaw\"\n",
          "part = 1\ndof = \"yaw\"\nrate_dps = 1.0\nspeed = 2\n"}) {
        EXPECT_FALSE(parse_script(head + "[[articulation]]\n" + bad, "s.toml").script.has_value())
            << bad;
    }
}

TEST(TestHostSession, SpinningAnglesStayInTheIcdsRanges) {
    const SpinningPart yaw{1, cigi::DofSelect::yaw, 90.0};
    const SpinningPart roll{2, cigi::DofSelect::roll, 90.0};
    const SpinningPart back{3, cigi::DofSelect::roll, -90.0};
    EXPECT_FLOAT_EQ(spinning_angle(yaw, 1.0), 90.0F);
    EXPECT_FLOAT_EQ(spinning_angle(yaw, 3.0), 270.0F);
    EXPECT_FLOAT_EQ(spinning_angle(yaw, 5.0), 90.0F);
    EXPECT_FLOAT_EQ(spinning_angle(roll, 1.0), 90.0F);
    EXPECT_FLOAT_EQ(spinning_angle(roll, 3.0), -90.0F);
    EXPECT_FLOAT_EQ(spinning_angle(roll, 2.0), -180.0F);
    EXPECT_FLOAT_EQ(spinning_angle(back, 1.0), -90.0F);
    // Just short of a whole turn backwards: within a float of 360, sent as 0.
    const SpinningPart slow{4, cigi::DofSelect::yaw, -1e-9};
    EXPECT_EQ(spinning_angle(slow, 1.0), 0.0F);
    for (double t = 0.0; t < 10.0; t += 0.013) {
        const float y = spinning_angle(SpinningPart{1, cigi::DofSelect::yaw, -1548.0}, t);
        EXPECT_GE(y, 0.0F);
        EXPECT_LT(y, 360.0F);
        const float r = spinning_angle(SpinningPart{1, cigi::DofSelect::roll, 1548.0}, t);
        EXPECT_GE(r, -180.0F);
        EXPECT_LT(r, 180.0F);
    }
}

// The host's turning part reaching Fovea's adapter: entity 0's part 1 at
// an angle in [0, 360), moving at the rate between two reads.
TEST(TestHostSession, TurnsAPartOverLoopback) {
    auto scene = std::make_unique<SceneState>();
    FrameStartRing frames;
    CigiAdapterOptions ig_options;
    ig_options.address = kLoopback;
    CigiAdapter adapter(ig_options, &frames);
    HostThread network(adapter, *scene);
    network.start();
    Session session({kLoopback, adapter.port()}, 0, kLoopback);
    session.set_articulations({SpinningPart{1, cigi::DofSelect::yaw, 90.0}});
    Segment hold;
    hold.kind = Segment::Kind::hold;
    hold.duration_s = 100.0;
    Flight flight(start_at(0.0, 0.0), {hold}, false);
    std::optional<double> first;
    double first_t = 0.0;
    double last_angle = 0.0;
    double last_t = 0.0;
    const auto t0 = std::chrono::steady_clock::now();
    for (std::uint64_t ig_frame = 0; ig_frame < 60; ++ig_frame) {
        session.wait_until(now() + std::chrono::milliseconds(10));
        const auto t = std::chrono::steady_clock::now();
        (void)frames.try_push({ig_frame, t});
        session.send_frame(flight.state(), t);
        if (const EntityState* e = find_entity(scene->latest(), 0); e != nullptr) {
            for (const Articulation& a : e->parts) {
                if (a.part == 1) {
                    const double s = std::chrono::duration<double>(t - t0).count();
                    if (!first) {
                        first = a.angles.yaw_deg;
                        first_t = s;
                    }
                    last_angle = a.angles.yaw_deg;
                    last_t = s;
                    EXPECT_GE(a.angles.yaw_deg, 0.0);
                    EXPECT_LT(a.angles.yaw_deg, 360.0);
                    EXPECT_TRUE(a.enabled);
                }
            }
        }
    }
    network.stop();
    ASSERT_TRUE(first.has_value());
    // 90 deg/s: the angle grew by the rate times the time between (within
    // a frame or two each way; no wrap in under 4 s from a start under 90).
    EXPECT_GT(last_t - first_t, 0.2);
    // Within a quarter of a second each way: the network thread runs on its
    // own, so either read can lag the send (a slow CI runner's stalls).
    EXPECT_NEAR(last_angle - *first, 90.0 * (last_t - first_t), 90.0 * 0.25);
    EXPECT_GT(last_angle, *first);
    EXPECT_EQ(adapter.stats().rejected_packets, 0U);
}

}  // namespace
}  // namespace fovea::test_host
