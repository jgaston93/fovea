// DIS (D-066): the Entity State and Entity State Update PDUs as IEEE
// 1278.1-2012 lays them out (Tables 98, 134 and 137), built byte by byte
// here, each field a value of its own; and the adapter that keeps the
// entities they describe.
#include <array>
#include <bit>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <limits>
#include <memory>
#include <stdexcept>
#include <vector>

#include <gtest/gtest.h>

#include "fovea/core/remote_entities.hpp"
#include "fovea/net/dis.hpp"
#include "fovea/net/dis_adapter.hpp"

namespace fovea {
namespace {

using Bytes = std::vector<std::uint8_t>;

// Big-endian (6.1, p. 219).
template <typename T>
void put(Bytes& b, T v) {
    using U = std::conditional_t<
        sizeof(T) == 8, std::uint64_t,
        std::conditional_t<sizeof(T) == 4, std::uint32_t,
                           std::conditional_t<sizeof(T) == 2, std::uint16_t, std::uint8_t>>>;
    const auto u = std::bit_cast<U>(v);
    for (int i = static_cast<int>(sizeof(T)) - 1; i >= 0; --i) {
        b.push_back(static_cast<std::uint8_t>(u >> (8 * i)));
    }
}

struct Es {
    std::uint8_t version = 7;
    std::uint8_t exercise = 3;
    std::uint32_t timestamp = 0x00001001;  // absolute, 2048 units past the hour
    std::uint16_t site = 0x0102;
    std::uint16_t application = 0x0304;
    std::uint16_t entity = 0x0506;
    std::uint8_t force = 1;
    std::array<std::uint8_t, 8> type{1, 2, 0, 225, 21, 2, 1, 0};  // a UH-60A (SISO-REF-010)
    std::array<std::uint8_t, 8> alternate{1, 2, 0, 225, 21, 2, 2, 0};
    std::array<float, 3> velocity{10.0F, -2.0F, 0.5F};
    std::array<double, 3> location{422000.5, -5361000.25, 3602000.125};
    std::array<float, 3> orientation{0.5F, -0.25F, 0.125F};
    std::uint32_t appearance = 0;
    std::uint8_t dead_reckoning = 4;  // RVW
    std::array<float, 3> acceleration{0.25F, 0.5F, -1.0F};
    std::array<float, 3> angular_velocity{0.01F, -0.02F, 0.03F};
    std::uint8_t records = 0;
};

// Table 134 (pp. 338-340), field by field.
Bytes entity_state(const Es& s) {
    Bytes b;
    b.push_back(s.version);
    b.push_back(s.exercise);
    b.push_back(1);  // PDU Type: Entity State
    b.push_back(1);  // Protocol Family: Entity Information/Interaction
    put(b, s.timestamp);
    put(b, static_cast<std::uint16_t>(144 + 16 * s.records));
    b.push_back(0);  // PDU Status
    b.push_back(0);  // padding
    put(b, s.site);
    put(b, s.application);
    put(b, s.entity);
    b.push_back(s.force);
    b.push_back(s.records);
    b.insert(b.end(), s.type.begin(), s.type.end());
    b.insert(b.end(), s.alternate.begin(), s.alternate.end());
    for (const float v : s.velocity) {
        put(b, v);
    }
    for (const double v : s.location) {
        put(b, v);
    }
    for (const float v : s.orientation) {
        put(b, v);
    }
    put(b, s.appearance);
    b.push_back(s.dead_reckoning);
    b.insert(b.end(), 15, 0xAB);  // Other Parameters: not read
    for (const float v : s.acceleration) {
        put(b, v);
    }
    for (const float v : s.angular_velocity) {
        put(b, v);
    }
    b.insert(b.end(), 12, 0x41);  // Marking
    put(b, std::uint32_t{0});     // Capabilities
    for (int r = 0; r < s.records; ++r) {
        b.insert(b.end(), 16, 0);
    }
    EXPECT_EQ(b.size(), 144U + 16U * s.records);
    return b;
}

// Table 137 (pp. 345-346), field by field.
Bytes entity_state_update(const Es& s) {
    Bytes b;
    b.push_back(s.version);
    b.push_back(s.exercise);
    b.push_back(67);  // PDU Type: Entity State Update
    b.push_back(1);
    put(b, s.timestamp);
    put(b, static_cast<std::uint16_t>(72 + 16 * s.records));
    b.push_back(0);
    b.push_back(0);
    put(b, s.site);
    put(b, s.application);
    put(b, s.entity);
    b.push_back(0);  // padding
    b.push_back(s.records);
    for (const float v : s.velocity) {
        put(b, v);
    }
    for (const double v : s.location) {
        put(b, v);
    }
    for (const float v : s.orientation) {
        put(b, v);
    }
    put(b, s.appearance);
    for (int r = 0; r < s.records; ++r) {
        b.insert(b.end(), 16, 0);
    }
    EXPECT_EQ(b.size(), 72U + 16U * s.records);
    return b;
}

TEST(Dis, EntityStateMatchesTable134) {
    Es s;
    s.records = 2;
    const Bytes b = entity_state(s);
    const auto h = dis::read_header(b);
    ASSERT_TRUE(h.has_value());
    EXPECT_EQ(h->version, 7);
    EXPECT_EQ(h->exercise, 3);
    EXPECT_EQ(h->type, dis::kEntityStatePdu);
    EXPECT_EQ(h->family, 1);
    EXPECT_EQ(h->timestamp, 0x00001001U);
    EXPECT_EQ(h->length, 176);
    const auto e = dis::read_entity_state(*h, b);
    ASSERT_TRUE(e.has_value());
    EXPECT_FALSE(e->update);
    EXPECT_EQ(e->key, dis::entity_key(0x0102, 0x0304, 0x0506));
    EXPECT_EQ(e->force, 1);
    EXPECT_EQ(e->type, dis::type_key(1, 2, 225, 21, 2, 1, 0));
    EXPECT_EQ(e->alternate_type, dis::type_key(1, 2, 225, 21, 2, 2, 0));
    EXPECT_EQ(e->velocity, s.velocity);
    EXPECT_EQ(e->location, s.location);
    EXPECT_EQ(e->orientation, s.orientation);
    EXPECT_EQ(e->appearance, 0U);
    EXPECT_EQ(e->dead_reckoning, 4);
    EXPECT_EQ(e->acceleration, s.acceleration);
    EXPECT_EQ(e->angular_velocity, s.angular_velocity);
    // Shorter than its records say: refused.
    EXPECT_FALSE(dis::read_entity_state(*h, std::span(b).first(b.size() - 1)).has_value());
    EXPECT_FALSE(dis::read_header(std::span(b).first(11)).has_value());
}

TEST(Dis, EntityStateUpdateMatchesTable137) {
    Es s;
    s.records = 1;
    s.appearance = 1U << 21U;  // frozen
    const Bytes b = entity_state_update(s);
    const auto h = dis::read_header(b);
    ASSERT_TRUE(h.has_value());
    EXPECT_EQ(h->type, dis::kEntityStateUpdatePdu);
    const auto e = dis::read_entity_state(*h, b);
    ASSERT_TRUE(e.has_value());
    EXPECT_TRUE(e->update);
    EXPECT_EQ(e->key, dis::entity_key(0x0102, 0x0304, 0x0506));
    EXPECT_EQ(e->velocity, s.velocity);
    EXPECT_EQ(e->location, s.location);
    EXPECT_EQ(e->orientation, s.orientation);
    EXPECT_TRUE(dis::frozen(e->appearance));
    EXPECT_FALSE(dis::deactivated(e->appearance));
    EXPECT_FALSE(dis::read_entity_state(*h, std::span(b).first(b.size() - 1)).has_value());
}

// The adapter, fed datagrams directly (apply), its frames read back.
struct Fixture {
    RemoteEntityState state{4};
    DisAdapter adapter;
    LocalTime t0 = LocalTime{} + std::chrono::hours(1);

    explicit Fixture(const DisAdapterOptions& o = make_options()) : adapter(o, state) {}
    static DisAdapterOptions make_options() {
        DisAdapterOptions o;
        o.exercise = 3;
        return o;
    }
    const RemoteFrame& frame(LocalTime t) {
        adapter.publish(t);
        return state.latest();
    }
};

TEST(DisAdapter, KeepsAnEntityWhereItsStateSays) {
    Fixture f;
    Es s;
    s.orientation = {static_cast<float>(std::numbers::pi / 2.0), 0.0F, 0.0F};  // psi 90 deg
    f.adapter.apply(entity_state(s), f.t0);
    const RemoteFrame& fr = f.frame(f.t0);
    ASSERT_EQ(fr.count, 1U);
    const RemoteEntity& e = fr.entities[0];
    EXPECT_EQ(e.key, dis::entity_key(0x0102, 0x0304, 0x0506));
    EXPECT_EQ(e.type, dis::type_key(1, 2, 225, 21, 2, 1, 0));
    EXPECT_EQ(e.force, 1);
    EXPECT_EQ(e.ecef, DVec3(s.location[0], s.location[1], s.location[2]));
    EXPECT_EQ(e.motion, dis::motion_of(4));
    EXPECT_EQ(e.velocity, Vec3(10.0F, -2.0F, 0.5F));
    EXPECT_EQ(e.angular_velocity, Vec3(0.01F, -0.02F, 0.03F));
    EXPECT_EQ(e.sample_t, f.t0);
    // Psi 90 degrees about Z (1.6.3.2, p. 5): its x (forward) along ECEF's
    // +Y, its y (right) along -X, its z (down) along +Z unchanged.
    const DMat3 m = glm::mat3_cast(e.to_ecef);
    EXPECT_LT(glm::length(m * DVec3(1, 0, 0) - DVec3(0, 1, 0)), 1e-7);
    EXPECT_LT(glm::length(m * DVec3(0, 1, 0) - DVec3(-1, 0, 0)), 1e-7);
    EXPECT_LT(glm::length(m * DVec3(0, 0, 1) - DVec3(0, 0, 1)), 1e-7);
    EXPECT_EQ(f.adapter.stats().entity_states.load(), 1U);
}

TEST(DisAdapter, EulerAnglesTurnInTheStandardsOrder) {
    // E.7.2.5 (p. 678): world to body is Rx(phi) Ry(theta) Rz(psi) (its
    // matrix's first row cos(theta)cos(psi), cos(theta)sin(psi),
    // -sin(theta)): body x in world axes is that row.
    Fixture f;
    Es s;
    const double psi = 0.7;
    const double theta = -0.3;
    const double phi = 1.1;
    s.orientation = {static_cast<float>(psi), static_cast<float>(theta), static_cast<float>(phi)};
    f.adapter.apply(entity_state(s), f.t0);
    const DMat3 m = glm::mat3_cast(f.frame(f.t0).entities[0].to_ecef);
    const double p = static_cast<double>(static_cast<float>(psi));
    const double th = static_cast<double>(static_cast<float>(theta));
    const double ph = static_cast<double>(static_cast<float>(phi));
    const DVec3 x(std::cos(th) * std::cos(p), std::cos(th) * std::sin(p), -std::sin(th));
    const DVec3 y(std::sin(ph) * std::sin(th) * std::cos(p) - std::cos(ph) * std::sin(p),
                  std::sin(ph) * std::sin(th) * std::sin(p) + std::cos(ph) * std::cos(p),
                  std::sin(ph) * std::cos(th));
    EXPECT_LT(glm::length(m * DVec3(1, 0, 0) - x), 1e-6);
    EXPECT_LT(glm::length(m * DVec3(0, 1, 0) - y), 1e-6);
}

TEST(DisAdapter, UpdatesMoveItAndKeepWhatTheyDontCarry) {
    Fixture f;
    Es s;
    Es moved = s;
    moved.location = {1.0, 2.0, 3.0};
    moved.timestamp = s.timestamp + 2;
    // An update before any state: nothing to update (its type unknown).
    f.adapter.apply(entity_state_update(moved), f.t0);
    EXPECT_EQ(f.frame(f.t0).count, 0U);
    EXPECT_EQ(f.adapter.stats().unknown_updates.load(), 1U);
    f.adapter.apply(entity_state(s), f.t0);
    f.adapter.apply(entity_state_update(moved), f.t0 + std::chrono::seconds(1));
    const RemoteFrame& fr = f.frame(f.t0 + std::chrono::seconds(1));
    ASSERT_EQ(fr.count, 1U);
    EXPECT_EQ(fr.entities[0].ecef, DVec3(1.0, 2.0, 3.0));
    EXPECT_EQ(fr.entities[0].type, dis::type_key(1, 2, 225, 21, 2, 1, 0));  // kept
    EXPECT_EQ(fr.entities[0].motion, dis::motion_of(4));                    // kept
    EXPECT_EQ(fr.entities[0].sample_t, f.t0 + std::chrono::seconds(1));
}

TEST(DisAdapter, OlderStatesAreDiscarded) {
    Fixture f;
    Es s;
    s.timestamp = (1000U << 1U) | 1U;
    f.adapter.apply(entity_state(s), f.t0);
    Es old = s;
    old.timestamp = (999U << 1U) | 1U;  // behind: out of order
    old.location = {9.0, 9.0, 9.0};
    f.adapter.apply(entity_state(old), f.t0);
    EXPECT_EQ(f.frame(f.t0).entities[0].ecef.x, s.location[0]);
    EXPECT_EQ(f.adapter.stats().stale.load(), 1U);
    // Across the hour (another entity): just past it is newer than just
    // before it.
    Es late = s;
    late.entity = 20;
    late.timestamp = (0x7FFFFFF0U << 1U) | 1U;
    f.adapter.apply(entity_state(late), f.t0);
    Es wrapped = late;
    wrapped.timestamp = (5U << 1U) | 1U;
    wrapped.location = {7.0, 7.0, 7.0};
    f.adapter.apply(entity_state(wrapped), f.t0);
    const auto x_of = [&](std::uint16_t entity) {
        const RemoteFrame& fr = f.frame(f.t0);
        for (std::size_t i = 0; i < fr.count; ++i) {
            if (fr.entities[i].key == dis::entity_key(0x0102, 0x0304, entity)) {
                return fr.entities[i].ecef.x;
            }
        }
        return -1.0;
    };
    EXPECT_EQ(x_of(20), 7.0);
    // An equal stamp (a sender that doesn't stamp): taken.
    Es same = wrapped;
    same.location = {8.0, 8.0, 8.0};
    f.adapter.apply(entity_state(same), f.t0);
    EXPECT_EQ(x_of(20), 8.0);
    EXPECT_EQ(f.adapter.stats().stale.load(), 1U);
}

TEST(DisAdapter, DeactivatedAndSilentEntitiesGo) {
    Fixture f;
    Es a;
    Es b;
    b.entity = 7;
    b.dead_reckoning = 1;  // static: the stationary timeout
    f.adapter.apply(entity_state(a), f.t0);
    f.adapter.apply(entity_state(b), f.t0);
    EXPECT_EQ(f.frame(f.t0).count, 2U);
    // 12 s on: the moving one has timed out, the static one not.
    EXPECT_EQ(f.frame(f.t0 + std::chrono::milliseconds(12001)).count, 1U);
    EXPECT_EQ(f.adapter.stats().timed_out.load(), 1U);
    EXPECT_EQ(f.frame(f.t0 + std::chrono::milliseconds(144001)).count, 0U);
    // Deactivated (State, bit 23): removed at once.
    f.adapter.apply(entity_state(a), f.t0);
    Es gone = a;
    gone.appearance = 1U << 23U;
    gone.timestamp = a.timestamp + 2;
    f.adapter.apply(entity_state(gone), f.t0);
    EXPECT_EQ(f.frame(f.t0).count, 0U);
    EXPECT_EQ(f.adapter.stats().deactivated.load(), 1U);
}

TEST(DisAdapter, FiltersAndBundles) {
    Fixture f;
    Es other;
    other.exercise = 4;
    f.adapter.apply(entity_state(other), f.t0);
    Es old;
    old.version = 5;
    f.adapter.apply(entity_state(old), f.t0);
    Es v6;
    v6.version = 6;
    v6.entity = 9;
    // Two PDUs in one datagram (each its Length long), then a fire PDU type.
    Bytes d = entity_state(Es{});
    const Bytes second = entity_state(v6);
    d.insert(d.end(), second.begin(), second.end());
    Bytes fire = entity_state(Es{});
    fire[2] = 2;
    d.insert(d.end(), fire.begin(), fire.end());
    f.adapter.apply(d, f.t0);
    EXPECT_EQ(f.frame(f.t0).count, 2U);
    EXPECT_EQ(f.adapter.stats().other_exercise.load(), 1U);
    EXPECT_EQ(f.adapter.stats().other_version.load(), 1U);
    EXPECT_EQ(f.adapter.stats().other_types.load(), 1U);
    EXPECT_EQ(f.adapter.stats().pdus.load(), 5U);
    // A length past the datagram's end: the rest refused.
    Bytes bad = entity_state(Es{});
    bad[9] = 0xFF;
    f.adapter.apply(bad, f.t0);
    EXPECT_EQ(f.adapter.stats().rejected.load(), 1U);
}

TEST(DisAdapter, AFullTableDropsNewEntities) {
    Fixture f;  // capacity 4
    for (std::uint16_t i = 0; i < 6; ++i) {
        Es s;
        s.entity = i;
        f.adapter.apply(entity_state(s), f.t0);
    }
    EXPECT_EQ(f.frame(f.t0).count, 4U);
    EXPECT_EQ(f.adapter.stats().table_full.load(), 2U);
}

TEST(DisAdapter, ReceivesOverUdp) {
    Fixture f;
    UdpSocket sender(0, kLoopback);
    const Bytes d = entity_state(Es{});
    ASSERT_TRUE(sender.send_to(d, {kLoopback, f.adapter.port()}));
    for (int i = 0; i < 200 && f.adapter.stats().entity_states.load() == 0; ++i) {
        (void)f.adapter.poll();
    }
    EXPECT_EQ(f.adapter.stats().entity_states.load(), 1U);
    EXPECT_EQ(f.state.latest().count, 1U);
}

// The review's cases: a clock gone back is taken, not held out; values
// that aren't finite refused; a Deactivated update removes; a Deactivated
// PDU for an unknown entity counted; a state older than a deactivation
// doesn't bring the entity back; zero and short Lengths in a bundle; a
// PDU of another family.
TEST(DisAdapter, AClockGoneBackIsTakenNotHeldOut) {
    Fixture f;
    Es s;
    s.timestamp = (20U * 60U * 596523U) << 1U;  // relative, 20 min past the hour
    f.adapter.apply(entity_state(s), f.t0);
    Es restarted = s;
    restarted.timestamp = (60U * 596523U) << 1U;  // 1 min: 19 min back, past 12 s
    restarted.location = {5.0, 5.0, 5.0};
    f.adapter.apply(entity_state(restarted), f.t0 + std::chrono::seconds(1));
    EXPECT_EQ(f.frame(f.t0 + std::chrono::seconds(1)).entities[0].ecef.x, 5.0);
    Es just_behind = restarted;
    just_behind.timestamp = restarted.timestamp - (596523U << 1U);  // 1 s back: out of order
    just_behind.location = {6.0, 6.0, 6.0};
    f.adapter.apply(entity_state(just_behind), f.t0 + std::chrono::seconds(1));
    EXPECT_EQ(f.frame(f.t0 + std::chrono::seconds(1)).entities[0].ecef.x, 5.0);
    EXPECT_EQ(f.adapter.stats().stale.load(), 1U);
}

TEST(DisAdapter, ValuesThatArentFiniteAreRefused) {
    Fixture f;
    for (int field = 0; field < 4; ++field) {
        Es s;
        s.entity = static_cast<std::uint16_t>(field);
        const float nan = std::numeric_limits<float>::quiet_NaN();
        if (field == 0) {
            s.location[1] = std::numeric_limits<double>::infinity();
        } else if (field == 1) {
            s.orientation[0] = nan;
        } else if (field == 2) {
            s.velocity[2] = nan;
        } else {
            s.angular_velocity[0] = nan;
        }
        f.adapter.apply(entity_state(s), f.t0);
    }
    EXPECT_EQ(f.frame(f.t0).count, 0U);
    EXPECT_EQ(f.adapter.stats().rejected.load(), 4U);
}

TEST(DisAdapter, DeactivationsAndWhatComesAfter) {
    Fixture f;
    Es s;
    // Deactivated, for an entity never held: counted, nothing else.
    Es unknown = s;
    unknown.appearance = 1U << 23U;
    f.adapter.apply(entity_state(unknown), f.t0);
    EXPECT_EQ(f.adapter.stats().deactivated_unknown.load(), 1U);
    // Held, then a Deactivated update: removed.
    f.adapter.apply(entity_state(s), f.t0);
    Es gone = s;
    gone.appearance = 1U << 23U;
    gone.timestamp = s.timestamp + 4;
    f.adapter.apply(entity_state_update(gone), f.t0);
    EXPECT_EQ(f.frame(f.t0).count, 0U);
    EXPECT_EQ(f.adapter.stats().deactivated.load(), 1U);
    // A state older than the deactivation, delivered late: not back.
    Es late = s;
    late.timestamp = s.timestamp + 2;
    f.adapter.apply(entity_state(late), f.t0);
    EXPECT_EQ(f.frame(f.t0).count, 0U);
    EXPECT_EQ(f.adapter.stats().stale.load(), 1U);
    // A newer one: it has come back into the exercise.
    Es back = s;
    back.timestamp = s.timestamp + 6;
    f.adapter.apply(entity_state(back), f.t0);
    EXPECT_EQ(f.frame(f.t0).count, 1U);
}

TEST(DisAdapter, LengthsAndFamiliesInABundle) {
    Fixture f;
    // A good PDU, then a Length of 0: the good one taken, the rest refused.
    Bytes d = entity_state(Es{});
    Bytes zero = entity_state(Es{});
    zero[8] = 0;
    zero[9] = 0;
    d.insert(d.end(), zero.begin(), zero.end());
    f.adapter.apply(d, f.t0);
    EXPECT_EQ(f.frame(f.t0).count, 1U);
    EXPECT_EQ(f.adapter.stats().rejected.load(), 1U);
    // A Length under an Entity State's fixed part: the PDU refused.
    Es other;
    other.entity = 2;
    Bytes short_one = entity_state(other);
    short_one[8] = 0;
    short_one[9] = 100;
    short_one.resize(100);
    f.adapter.apply(short_one, f.t0);
    EXPECT_EQ(f.adapter.stats().rejected.load(), 2U);
    // Another Protocol Family: skipped.
    Bytes family = entity_state(other);
    family[3] = 2;
    f.adapter.apply(family, f.t0);
    EXPECT_EQ(f.adapter.stats().other_types.load(), 1U);
    EXPECT_EQ(f.frame(f.t0).count, 1U);
}

// Annex E's algorithms (Table E.1, p. 675) as motions: world 2-5, body
// 6-9; accelerating 4, 5, 8, 9; turning 3, 4, 7, 8; the rest held.
TEST(Dis, DeadReckoningAlgorithmsAsMotions) {
    using A = Motion::Axes;
    const std::array<Motion, 8> want{Motion{A::world, false, false}, Motion{A::world, false, true},
                                     Motion{A::world, true, true},   Motion{A::world, true, false},
                                     Motion{A::body, false, false},  Motion{A::body, false, true},
                                     Motion{A::body, true, true},    Motion{A::body, true, false}};
    for (std::uint8_t alg = 2; alg <= 9; ++alg) {
        EXPECT_EQ(dis::motion_of(alg), want[alg - 2U]) << unsigned{alg};
    }
    for (const int alg : {0, 1, 10, 255}) {
        EXPECT_EQ(dis::motion_of(static_cast<std::uint8_t>(alg)).axes, A::held) << alg;
    }
}

// D-069: the entity types seen, each reported once as it's first seen,
// with how many entities have been stated with it.
TEST(DisAdapter, ReportsEachEntityTypeOnce) {
    std::vector<DisTypeSeen> reported;
    DisAdapterOptions o = Fixture::make_options();
    o.on_new_type = [&](const DisTypeSeen& t) { reported.push_back(t); };
    Fixture f(o);
    Es a;  // a UH-60A, entity 1:1:1
    a.site = 1;
    a.application = 1;
    a.entity = 1;
    Es b = a;  // another UH-60A
    b.entity = 2;
    Es c = a;  // a tank (1.1.225.1.1.3.0)
    c.entity = 3;
    c.type = {1, 1, 0, 225, 1, 1, 3, 0};
    f.adapter.apply(entity_state(a), f.t0);
    f.adapter.apply(entity_state(b), f.t0);
    f.adapter.apply(entity_state(c), f.t0);
    // A's updates and states again: the same entity, not counted again.
    a.timestamp += 2;
    f.adapter.apply(entity_state_update(a), f.t0);
    f.adapter.apply(entity_state(a), f.t0);
    const std::uint64_t uh60 = dis::type_key(1, 2, 225, 21, 2, 1, 0);
    const std::uint64_t tank = dis::type_key(1, 1, 225, 1, 1, 3, 0);
    ASSERT_EQ(reported.size(), 2U);
    EXPECT_EQ(reported[0].type, uh60);
    EXPECT_EQ(reported[0].first_entity, dis::entity_key(1, 1, 1));
    EXPECT_EQ(reported[1].type, tank);
    EXPECT_EQ(reported[1].first_entity, dis::entity_key(1, 1, 3));
    auto seen = f.adapter.types_seen();
    ASSERT_EQ(seen.size(), 2U);
    EXPECT_EQ(seen[0].entities, 2U);
    EXPECT_EQ(seen[1].entities, 1U);
    // A's type changed (a new state saying so): counted under its new one.
    a.timestamp += 2;
    a.type = {1, 1, 0, 225, 1, 1, 3, 0};
    f.adapter.apply(entity_state(a), f.t0);
    seen = f.adapter.types_seen();
    EXPECT_EQ(seen[1].entities, 2U);
    EXPECT_EQ(reported.size(), 2U);
    // Another exercise's: not seen at all.
    Es other = a;
    other.exercise = 9;
    other.entity = 4;
    other.type = {1, 3, 0, 225, 1, 1, 1, 0};
    f.adapter.apply(entity_state(other), f.t0);
    EXPECT_EQ(f.adapter.types_seen().size(), 2U);
    EXPECT_EQ(dis::type_text(uh60), "1.2.225.21.2.1.0");
    EXPECT_EQ(dis::entity_text(dis::entity_key(1, 65535, 42)), "1:65535:42");
}

// D-069's paths: a rejected state (stale, Deactivated) not counted; an
// entity over the capacity listed by its type, not counted; one back after
// its timeout counted again; the type "Other" (all zero) counted for a new
// entity as any other.
TEST(DisAdapter, CountsOnlyStatesItKeeps) {
    std::vector<DisTypeSeen> reported;
    DisAdapterOptions o = Fixture::make_options();
    o.on_new_type = [&](const DisTypeSeen& t) { reported.push_back(t); };
    RemoteEntityState state{2};
    DisAdapter adapter(o, state);
    const LocalTime t0 = LocalTime{} + std::chrono::hours(1);
    Es a;
    a.entity = 1;
    a.timestamp = 0x00010001;
    adapter.apply(entity_state(a), t0);  // a UH-60A, held
    // A stale state of A, saying another type: refused, not counted.
    Es stale = a;
    stale.timestamp = 0x00000801;
    stale.type = {1, 1, 0, 225, 1, 1, 3, 0};
    adapter.apply(entity_state(stale), t0);
    // A first state already Deactivated: not held, not counted.
    Es gone = a;
    gone.entity = 2;
    gone.appearance = 1U << 23U;
    gone.type = {1, 3, 0, 225, 1, 1, 1, 0};
    adapter.apply(entity_state(gone), t0);
    ASSERT_EQ(adapter.types_seen().size(), 1U);
    EXPECT_EQ(adapter.types_seen()[0].entities, 1U);
    // Type "Other" (all zero), a new entity: counted.
    Es other = a;
    other.entity = 3;
    other.type = {0, 0, 0, 0, 0, 0, 0, 0};
    adapter.apply(entity_state(other), t0);
    ASSERT_EQ(adapter.types_seen().size(), 2U);
    EXPECT_EQ(adapter.types_seen()[1].type, 0U);
    EXPECT_EQ(adapter.types_seen()[1].entities, 1U);
    // Over the capacity (2): its type listed and reported, 0 entities held;
    // its next state not counted either.
    Es over = a;
    over.entity = 4;
    over.type = {1, 1, 0, 225, 1, 1, 3, 0};
    adapter.apply(entity_state(over), t0);
    over.timestamp += 2;
    adapter.apply(entity_state(over), t0);
    ASSERT_EQ(adapter.types_seen().size(), 3U);
    EXPECT_EQ(adapter.types_seen()[2].entities, 0U);
    EXPECT_EQ(reported.size(), 3U);
    EXPECT_EQ(adapter.stats().table_full.load(), 2U);
    // A held entity back after its timeout: counted again.
    const LocalTime later = t0 + o.timeout + std::chrono::seconds(1);
    adapter.publish(later);
    a.timestamp += 4;
    adapter.apply(entity_state(a), later);
    EXPECT_EQ(adapter.types_seen()[0].entities, 2U);
}

// Past kMaxTypesSeen types: the rest counted, not listed or reported; a
// report that throws doesn't stop the link.
TEST(DisAdapter, TypesPastTheListAreCounted) {
    std::size_t reported = 0;
    DisAdapterOptions o = Fixture::make_options();
    o.on_new_type = [&](const DisTypeSeen&) {
        ++reported;
        throw std::runtime_error("a report failing");
    };
    RemoteEntityState state{DisAdapter::kMaxTypesSeen + 8};
    DisAdapter adapter(o, state);
    const LocalTime t0 = LocalTime{} + std::chrono::hours(1);
    for (std::size_t i = 0; i < DisAdapter::kMaxTypesSeen + 3; ++i) {
        Es e;
        e.entity = static_cast<std::uint16_t>(i + 1);
        e.type = {
            1, 2, 0, 225, static_cast<std::uint8_t>(i & 0xFFU), static_cast<std::uint8_t>(i >> 8U),
            0, 0};
        adapter.apply(entity_state(e), t0);
    }
    EXPECT_EQ(adapter.types_seen().size(), DisAdapter::kMaxTypesSeen);
    EXPECT_EQ(reported, DisAdapter::kMaxTypesSeen);
    EXPECT_EQ(adapter.stats().types_unlisted.load(), 3U);
    EXPECT_EQ(adapter.stats().reports_failed.load(), DisAdapter::kMaxTypesSeen);
    EXPECT_EQ(adapter.stats().entity_states.load(), DisAdapter::kMaxTypesSeen + 3);
}

// D-071: the Entity Marking record (6.2.29, Table 55): its character set
// and 11 octets at 128-139, read; shown as printable ASCII.
TEST(Dis, EntityMarkingIsReadAndShown) {
    Es s;
    Bytes b = entity_state(s);
    b[128] = 1;  // ASCII (SISO-REF-010 UID 45)
    const char text[] = "UH60 DUSTY";
    std::memcpy(b.data() + 129, text, 10);
    b[139] = 0;
    const auto h = dis::read_header(b);
    ASSERT_TRUE(h.has_value());
    const auto e = dis::read_entity_state(*h, b);
    ASSERT_TRUE(e.has_value());
    EXPECT_EQ(e->marking_set, 1);
    EXPECT_STREQ(dis::marking_text(e->marking).data(), "UH60 DUSTY");
    std::array<std::uint8_t, 11> odd{'A', 0x07, 0xC3, 'Z', 0, 'Q'};
    EXPECT_STREQ(dis::marking_text(odd).data(), "A??Z");  // to the NUL; others '?'
    std::array<std::uint8_t, 11> full{};
    full.fill('X');
    EXPECT_STREQ(dis::marking_text(full).data(), "XXXXXXXXXXX");  // 11, terminated
    // Kept with the entity.
    Fixture f;
    f.adapter.apply(b, f.t0);
    EXPECT_STREQ(f.frame(f.t0).entities[0].name.data(), "UH60 DUSTY");
}

}  // namespace
}  // namespace fovea
