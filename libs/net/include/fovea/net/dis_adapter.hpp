#pragma once

// The DIS adapter (D-066): receives other simulations' Entity State and
// Entity State Update PDUs (IEEE 1278.1-2012) on a UDP port, keeps each
// entity's latest state, and publishes them as RemoteFrames for the
// renderer. It runs on its own thread (PollThread), apart from CIGI, as the
// puff stream does (D-039): a network's traffic never delays the host's.
// Nothing allocates after the constructor, but what on_new_type does (the
// caller's, on the adapter's thread, at most kMaxTypesSeen times).

#include <array>
#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <span>
#include <vector>

#include "fovea/core/remote_entities.hpp"
#include "fovea/core/time.hpp"
#include "fovea/net/dis.hpp"
#include "fovea/net/udp.hpp"

namespace fovea {

// An entity type the adapter has seen (D-069): the first entity stated
// with it, and how many entities held have been (0: only entities over the
// capacity, not held).
struct DisTypeSeen {
    std::uint64_t type = 0;
    std::uint64_t first_entity = 0;
    std::uint64_t entities = 0;
};

struct DisAdapterOptions {
    std::uint16_t port = 0;     // 0: any free port (tests)
    std::uint32_t address = 0;  // the local address to listen on; 0: every interface
    // A multicast group to join (0: none): then `address` is the interface
    // it's joined on, and the port is bound on every interface.
    std::uint32_t group = 0;
    std::uint8_t exercise = 1;  // the DIS exercise read; others' PDUs are counted, not read
    // An entity not heard of for this long is removed (4.2.7.2, p. 37): its
    // heartbeat times the timeout multiplier, Table 25's defaults (pp. 224-
    // 228): 5 s × 2.4 for a moving entity, 1 min × 2.4 for one whose dead
    // reckoning is Static.
    std::chrono::milliseconds timeout{12000};
    std::chrono::milliseconds stationary_timeout{144000};
    std::chrono::milliseconds publish_period{16};  // at most this often (about 60 Hz)
    int wait_ms = 5;                               // poll()'s wait for a datagram
    // Called on the adapter's thread when an entity is stated with a type
    // not seen before (at most DisAdapter::kMaxTypesSeen times): a report
    // of what the network sends (D-069). Empty: none.
    std::function<void(const DisTypeSeen&)> on_new_type;
};

// Counts, written by the adapter's thread; read them with relaxed loads (a
// live display) or after the thread stops.
struct DisAdapterStats {
    std::atomic<std::uint64_t> datagrams{0};
    std::atomic<std::uint64_t> pdus{0};
    std::atomic<std::uint64_t> rejected{0};  // malformed: lengths that don't fit, values not finite
    std::atomic<std::uint64_t> other_exercise{0};       // PDUs of another exercise
    std::atomic<std::uint64_t> other_version{0};        // not version 6 or 7
    std::atomic<std::uint64_t> other_types{0};          // PDUs it doesn't read (Fire, Signal, ...)
    std::atomic<std::uint64_t> entity_states{0};        // Entity State PDUs applied
    std::atomic<std::uint64_t> updates{0};              // Entity State Update PDUs applied
    std::atomic<std::uint64_t> unknown_updates{0};      // an update for an entity not yet stated
    std::atomic<std::uint64_t> stale{0};                // older than the state held (out of order)
    std::atomic<std::uint64_t> table_full{0};           // new entities over the capacity, dropped
    std::atomic<std::uint64_t> deactivated{0};          // removed: their State said Deactivated
    std::atomic<std::uint64_t> deactivated_unknown{0};  // Deactivated, for an entity not held
    std::atomic<std::uint64_t> timed_out{0};            // removed: not heard of for their timeout
    std::atomic<std::uint64_t> alive{0};                // entities in the last published frame
    std::atomic<std::uint64_t> types_unlisted{0};       // entities of types past kMaxTypesSeen
    std::atomic<std::uint64_t> reports_failed{0};       // on_new_type calls that threw
    std::atomic<std::uint64_t> publishes{0};
};

class DisAdapter {
public:
    // Binds the socket (throws std::runtime_error if it can't); the state's
    // capacity is the most entities kept.
    DisAdapter(const DisAdapterOptions& options, RemoteEntityState& state);
    DisAdapter(const DisAdapter&) = delete;
    DisAdapter& operator=(const DisAdapter&) = delete;

    // Waits for datagrams, applies them, and publishes when due. Always true
    // (a PollThread runs it until stopped).
    bool poll();
    // One datagram (one or more PDUs end to end), as if received at `t`.
    void apply(std::span<const std::uint8_t> datagram, LocalTime t) noexcept;
    // Removes the entities timed out by `t` and publishes.
    void publish(LocalTime t) noexcept;

    std::uint16_t port() const { return socket_.local_port(); }
    std::size_t receive_buffer_bytes() const { return socket_.receive_buffer_bytes(); }
    const DisAdapterStats& stats() const { return stats_; }
    // The entity types seen (D-069), in the order first seen: read it once
    // the adapter's thread has stopped (or from that thread).
    std::span<const DisTypeSeen> types_seen() const { return {types_.data(), types_count_}; }

    static constexpr std::size_t kMaxTypesSeen = 256;

private:
    // An entity deactivated lately: a state older than its deactivation
    // (out of order) doesn't bring it back, for its timeout.
    struct Gone {
        std::uint64_t key = 0;
        std::uint32_t timestamp = 0;
        LocalTime until;
    };
    static constexpr std::size_t kMaxGone = 64;
    struct Held {
        RemoteEntity e;
        std::uint32_t timestamp = 0;  // the state's PDU's, for judging what's more current
        std::uint8_t algorithm = 0;   // its Dead Reckoning Algorithm (Static: its timeout)
        LocalTime heard;
    };
    std::chrono::milliseconds timeout_of(const Held& h) const noexcept;
    void apply_pdu(const dis::Header& h, std::span<const std::uint8_t> pdu, LocalTime t) noexcept;
    std::size_t find(std::uint64_t key) const noexcept;  // npos if absent
    void remove(std::size_t at) noexcept;
    void saw(std::uint64_t type, std::uint64_t entity, bool held) noexcept;
    static bool older(std::uint32_t timestamp, std::uint32_t held,
                      std::chrono::milliseconds window) noexcept;

    static constexpr std::size_t npos = static_cast<std::size_t>(-1);
    static constexpr int kMaxDatagramsPerPoll = 256;
    DisAdapterOptions options_;
    RemoteEntityState& state_;
    UdpSocket socket_;
    std::array<std::uint8_t, dis::kMaxPduSize> buffer_{};
    std::vector<Held> held_;  // the first count_ are live; sized at construction
    std::array<Gone, kMaxGone> gone_{};
    std::size_t next_gone_ = 0;
    std::size_t count_ = 0;
    std::array<DisTypeSeen, kMaxTypesSeen> types_{};
    std::size_t types_count_ = 0;
    LocalTime last_publish_;
    DisAdapterStats stats_;
};

}  // namespace fovea
