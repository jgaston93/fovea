#include <memory>
#include <thread>

#include <gtest/gtest.h>

#include "fovea/core/scene.hpp"
#include "support/alloc_counter.hpp"

namespace fovea {
namespace {

TEST(SceneState, NothingPublishedReadsAsSequenceZero) {
    auto scene = std::make_unique<SceneState>();
    EXPECT_EQ(scene->latest().sequence, 0U);
}

TEST(SceneState, ReaderSeesTheLatestPublishAndEditsKeepTheirState) {
    auto scene = std::make_unique<SceneState>();
    scene->edit().environment.visibility_m = 6.5;
    scene->publish();
    EntityState e;
    e.id = 7;
    ASSERT_TRUE(scene->edit().entities.push_back(e));
    scene->publish();

    const SceneSnapshot& s = scene->latest();
    EXPECT_EQ(s.sequence, 2U);
    EXPECT_EQ(s.environment.visibility_m, 6.5);  // kept from the first edit
    ASSERT_EQ(s.entities.size(), 1U);
    EXPECT_EQ(s.entities[0].id, 7U);
}

TEST(SceneState, FindEntityById) {
    // On the heap: a snapshot is over a megabyte, past Windows's 1 MB stack.
    const auto owned = std::make_unique<SceneSnapshot>();
    SceneSnapshot& s = *owned;
    EntityState a;
    a.id = 3;
    EntityState b;
    b.id = 9;
    b.model = 5;
    ASSERT_TRUE(s.entities.push_back(a));
    ASSERT_TRUE(s.entities.push_back(b));
    ASSERT_NE(find_entity(s, 9), nullptr);
    EXPECT_EQ(find_entity(s, 9)->model, 5U);
    EXPECT_EQ(find_entity(s, 4), nullptr);
}

TEST(SceneState, UnpublishedEditsAreNotVisible) {
    auto scene = std::make_unique<SceneState>();
    scene->publish();
    scene->edit().environment.visibility_m = 20.0;
    EXPECT_EQ(scene->latest().environment.visibility_m, 50000.0);
}

TEST(SceneState, PublishAndReadAllocateNothing) {
    auto scene = std::make_unique<SceneState>();
    const test::AllocationCounter counter;
    for (int i = 0; i < 10; ++i) {
        scene->edit().environment.visibility_m = i;
        scene->publish();
        EXPECT_EQ(scene->latest().environment.visibility_m, i);
    }
    EXPECT_EQ(counter.count(), 0U);
}

TEST(SceneState, ConcurrentReaderSeesWholeSnapshotsInOrder) {
    // The writer keeps visibility_m equal to the entity count; a torn
    // snapshot would break that.
    auto scene = std::make_unique<SceneState>();
    constexpr int kPublishes = 3000;
    std::thread writer([&] {
        for (int i = 1; i <= kPublishes; ++i) {
            SceneSnapshot& s = scene->edit();
            s.entities.clear();
            for (int k = 0; k < i % 50; ++k) {
                (void)s.entities.push_back({});
            }
            s.environment.visibility_m = static_cast<double>(i % 50);
            scene->publish();
        }
    });
    std::uint64_t last = 0;
    int torn = 0;
    int older = 0;
    while (last < kPublishes) {
        const SceneSnapshot& s = scene->latest();
        if (s.sequence == 0) {
            continue;  // the default snapshot, before the first publish
        }
        torn += (static_cast<double>(s.entities.size()) != s.environment.visibility_m) ? 1 : 0;
        older += (s.sequence < last) ? 1 : 0;
        last = s.sequence;
    }
    writer.join();
    EXPECT_EQ(torn, 0);
    EXPECT_EQ(older, 0);
}

// The environment's clock (D-029): the date it was set to, plus the time
// since while it runs; the same date at any time while frozen.
TEST(SceneState, TheEnvironmentClockRunsFromWhenItWasSet) {
    EnvironmentState e;
    e.julian_date = 2461000.25;
    e.set_at = now();
    const LocalTime later = e.set_at + std::chrono::hours(6);
    EXPECT_EQ(julian_date_at(e, later), 2461000.25);
    e.time_runs = true;
    EXPECT_DOUBLE_EQ(julian_date_at(e, e.set_at), 2461000.25);
    EXPECT_NEAR(julian_date_at(e, later), 2461000.5, 1e-9);
}

// A part carried on by its rates (D-064): from where it was set, wrapped
// into the ICD's ranges; nothing moves without rates.
TEST(SceneState, ArticulationsCarryOnAtTheirRates) {
    Articulation a;
    a.angles = Euler{350.0, 170.0, 170.0};
    a.offset_m = DVec3(1.0, 0.0, 0.0);
    a.set_at = LocalTime{} + std::chrono::seconds(10);
    const LocalTime later = a.set_at + std::chrono::milliseconds(500);
    Articulation still = articulation_at(a, later);
    EXPECT_EQ(still.angles.yaw_deg, 350.0);
    EXPECT_EQ(still.set_at, later);
    a.rate_dps = Euler{40.0, 30.0, 40.0};  // yaw, pitch, roll
    a.offset_rate_mps = DVec3(0.5, 2.0, -4.0);
    const Articulation m = articulation_at(a, later);
    EXPECT_NEAR(m.angles.yaw_deg, 10.0, 1e-9);      // 350 + 20, wrapped
    EXPECT_NEAR(m.angles.pitch_deg, -175.0, 1e-9);  // 185, wrapped as roll is, not yaw
    EXPECT_NEAR(m.angles.roll_deg, -170.0, 1e-9);   // 190, wrapped
    EXPECT_NEAR(m.offset_m.x, 1.25, 1e-12);
    EXPECT_NEAR(m.offset_m.y, 1.0, 1e-12);
    EXPECT_NEAR(m.offset_m.z, -2.0, 1e-12);
    EXPECT_EQ(m.set_at, later);
    // Carried on in two steps or one: the same place.
    const Articulation two =
        articulation_at(articulation_at(a, a.set_at + std::chrono::milliseconds(200)), later);
    EXPECT_NEAR(two.angles.yaw_deg, m.angles.yaw_deg, 1e-9);
    EXPECT_NEAR(two.angles.roll_deg, m.angles.roll_deg, 1e-9);
    // Backwards too.
    a.rate_dps = Euler{-100.0, 0.0, 0.0};
    EXPECT_NEAR(articulation_at(a, later).angles.yaw_deg, 300.0, 1e-9);
    // A hair under a whole turn stays under it: [0, 360), [-180, 180).
    Articulation edge;
    edge.angles = Euler{-1e-14, -180.0 - 1e-14, 0.0};
    edge.rate_dps = Euler{1e-20, 0.0, 0.0};
    const Articulation e = articulation_at(edge, edge.set_at + std::chrono::seconds(1));
    EXPECT_GE(e.angles.yaw_deg, 0.0);
    EXPECT_LT(e.angles.yaw_deg, 360.0);
    EXPECT_GE(e.angles.pitch_deg, -180.0);
    EXPECT_LT(e.angles.pitch_deg, 180.0);
}

}  // namespace
}  // namespace fovea
