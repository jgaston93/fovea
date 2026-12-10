#pragma once

// Entities from a network of simulations (D-066), beside the host's: what a
// DIS adapter receives, kept by its own thread and published for the
// renderer, as the particle stream is (D-039). Protocol-neutral: an entity's
// identity and type are opaque 64-bit keys, its state where it was last
// told to be, with what's needed to carry it on (dead reckoning, D-067).
// Nothing allocates after the constructor.

#include <array>
#include <cstddef>
#include <cstdint>
#include <vector>

#include "fovea/core/containers.hpp"
#include "fovea/core/math.hpp"
#include "fovea/core/time.hpp"

namespace fovea {

// How an entity is carried on between its states (D-067), as its sender
// says: held, or moved by its velocity (and acceleration) in world or body
// axes, its orientation turning at its angular velocity or fixed. Protocol-
// neutral: an adapter maps its protocol's algorithm onto it (DIS's Annex E,
// dis::motion_of).
struct Motion {
    enum class Axes : std::uint8_t { held, world, body };
    Axes axes = Axes::held;
    bool accelerating = false;  // second order in position: the acceleration used
    bool turning = false;       // the orientation turns; else it stays as stated
    bool operator==(const Motion&) const = default;
};

struct RemoteEntity {
    std::uint64_t key = 0;   // its identity on the network (DIS: site, application, entity)
    std::uint64_t type = 0;  // what it is (DIS: its Entity Type's seven fields, packed)
    std::uint8_t force = 0;
    // Where it was at `sample_t`: its origin (the centre of its bounding
    // volume), ECEF metres, and its body axes (x forward, y right, z down)
    // to ECEF.
    DVec3 ecef{0.0};
    DQuat to_ecef{1.0, 0.0, 0.0, 0.0};
    // Its motion, for dead reckoning (D-067): how it's carried on, its
    // velocity and acceleration (world or body axes, as `motion` says), its
    // angular velocity (body axes, rad/s).
    Motion motion;
    Vec3 velocity{0.0F};
    Vec3 acceleration{0.0F};
    Vec3 angular_velocity{0.0F};
    bool frozen = false;           // held where it is, not carried on
    std::uint32_t appearance = 0;  // as sent (its bits by its kind and domain)
    LocalTime sample_t;            // when this state was taken (received)
    // A label for people (DIS: its marking, printable ASCII), NUL-terminated.
    std::array<char, 12> name{};
};

// The most remote entities kept and drawn (D-066's capacity's limit, D-068's
// placements a frame).
inline constexpr std::size_t kMaxRemoteEntities = 4096;

struct RemoteFrame {
    std::vector<RemoteEntity> entities;  // sized to the capacity at start; the first `count` live
    std::size_t count = 0;
    std::uint64_t sequence = 0;  // incremented by every publish
};

// One writer (the adapter's thread), one reader (the render thread).
class RemoteEntityState {
public:
    explicit RemoteEntityState(std::size_t capacity) : capacity_(capacity) {
        buffer_.init_slots([capacity](RemoteFrame& f) { f.entities.resize(capacity); });
    }

    std::size_t capacity() const noexcept { return capacity_; }

    // Writer: the slot holds an older frame; overwrite `count` entities.
    RemoteFrame& write_slot() noexcept { return buffer_.write_slot(); }

    void publish() noexcept {
        buffer_.write_slot().sequence = ++sequence_;
        buffer_.publish();
    }

    // Reader: the newest published frame, valid until the next latest().
    const RemoteFrame& latest() noexcept { return buffer_.read(); }

private:
    std::size_t capacity_;
    std::uint64_t sequence_ = 0;
    TripleBuffer<RemoteFrame> buffer_;
};

}  // namespace fovea
