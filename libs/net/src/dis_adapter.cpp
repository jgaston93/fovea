#include "fovea/net/dis_adapter.hpp"

#include "fovea/core/attitude.hpp"

namespace fovea {

DisAdapter::DisAdapter(const DisAdapterOptions& options, RemoteEntityState& state)
    : options_(options),
      state_(state),
      socket_(options.port, options.group != 0 ? 0 : options.address) {
    if (options.group != 0) {
        socket_.join_group(options.group, options.address);
    }
    held_.resize(state.capacity());
}

bool DisAdapter::poll() {
    if (socket_.wait_readable(options_.wait_ms)) {
        for (int i = 0; i < kMaxDatagramsPerPoll; ++i) {
            const auto r = socket_.receive(buffer_);
            if (!r) {
                break;
            }
            if (r->truncated) {
                stats_.datagrams.fetch_add(1, std::memory_order_relaxed);
                stats_.rejected.fetch_add(1, std::memory_order_relaxed);
                continue;
            }
            apply(std::span<const std::uint8_t>(buffer_).first(r->size), now());
        }
    }
    const LocalTime t = now();
    if (t - last_publish_ >= options_.publish_period) {
        publish(t);
    }
    return true;
}

void DisAdapter::apply(std::span<const std::uint8_t> d, LocalTime t) noexcept {
    stats_.datagrams.fetch_add(1, std::memory_order_relaxed);
    // PDUs end to end, each its header's Length long.
    std::size_t at = 0;
    while (d.size() - at >= dis::kHeaderSize) {
        const auto h = dis::read_header(d.subspan(at));
        if (!h || h->length < dis::kHeaderSize || h->length > d.size() - at) {
            stats_.rejected.fetch_add(1, std::memory_order_relaxed);
            return;
        }
        stats_.pdus.fetch_add(1, std::memory_order_relaxed);
        apply_pdu(*h, d.subspan(at, h->length), t);
        at += h->length;
    }
    if (at != d.size()) {
        stats_.rejected.fetch_add(1, std::memory_order_relaxed);  // a tail too short for a header
    }
}

// A timestamp older than the one held (6.2.88, p. 323): the time past the
// hour in its upper 31 bits; older if it is behind by under half an hour
// (the hour wraps), and both are the same kind (absolute or relative). An
// equal one isn't older: some senders don't stamp.
bool DisAdapter::older(std::uint32_t timestamp, std::uint32_t held) noexcept {
    if ((timestamp & 1U) != (held & 1U)) {
        return false;
    }
    const std::uint32_t behind = ((held >> 1U) - (timestamp >> 1U)) & 0x7FFFFFFFU;
    return behind != 0 && behind < (1U << 30U);
}

void DisAdapter::apply_pdu(const dis::Header& h, std::span<const std::uint8_t> pdu,
                           LocalTime t) noexcept {
    if (h.type != dis::kEntityStatePdu && h.type != dis::kEntityStateUpdatePdu) {
        stats_.other_types.fetch_add(1, std::memory_order_relaxed);
        return;
    }
    if (h.version != dis::kVersion2012 && h.version != dis::kVersion1998) {
        stats_.other_version.fetch_add(1, std::memory_order_relaxed);
        return;
    }
    if (h.exercise != options_.exercise) {
        stats_.other_exercise.fetch_add(1, std::memory_order_relaxed);
        return;
    }
    const auto s = dis::read_entity_state(h, pdu);
    if (!s) {
        stats_.rejected.fetch_add(1, std::memory_order_relaxed);
        return;
    }
    std::size_t at = find(s->key);
    if (at != npos && older(h.timestamp, held_[at].timestamp)) {
        stats_.stale.fetch_add(1, std::memory_order_relaxed);  // not more current (5.3.2.5, p. 54)
        return;
    }
    if (dis::deactivated(s->appearance)) {
        // It has left the exercise: removed (5.3.2.5, p. 54).
        if (at != npos) {
            remove(at);
            stats_.deactivated.fetch_add(1, std::memory_order_relaxed);
        }
        return;
    }
    if (at == npos) {
        if (s->update) {
            // Its type and dead reckoning come only with an Entity State.
            stats_.unknown_updates.fetch_add(1, std::memory_order_relaxed);
            return;
        }
        if (count_ == held_.size()) {
            stats_.table_full.fetch_add(1, std::memory_order_relaxed);
            return;
        }
        at = count_++;
        held_[at] = Held{};
        held_[at].e.key = s->key;
    }
    Held& held = held_[at];
    RemoteEntity& e = held.e;
    if (!s->update) {
        e.type = s->type;
        e.force = s->force;
        e.dead_reckoning = s->dead_reckoning;
        e.acceleration = Vec3(s->acceleration[0], s->acceleration[1], s->acceleration[2]);
        e.angular_velocity =
            Vec3(s->angular_velocity[0], s->angular_velocity[1], s->angular_velocity[2]);
        stats_.entity_states.fetch_add(1, std::memory_order_relaxed);
    } else {
        stats_.updates.fetch_add(1, std::memory_order_relaxed);
    }
    e.ecef = DVec3(s->location[0], s->location[1], s->location[2]);
    // Body to world: about Z by psi, the new y by theta, the newest x by phi
    // (1.6.3.2, p. 5; E.7.2.5, p. 678): the composition body_to_ned makes,
    // its parent axes ECEF's here.
    e.to_ecef = body_to_ned(Euler{glm::degrees(static_cast<double>(s->orientation[0])),
                                  glm::degrees(static_cast<double>(s->orientation[1])),
                                  glm::degrees(static_cast<double>(s->orientation[2]))});
    e.velocity = Vec3(s->velocity[0], s->velocity[1], s->velocity[2]);
    e.appearance = s->appearance;
    e.frozen = dis::frozen(s->appearance);
    e.sample_t = t;
    held.timestamp = h.timestamp;
    held.heard = t;
}

std::size_t DisAdapter::find(std::uint64_t key) const noexcept {
    for (std::size_t i = 0; i < count_; ++i) {
        if (held_[i].e.key == key) {
            return i;
        }
    }
    return npos;
}

void DisAdapter::remove(std::size_t at) noexcept {
    held_[at] = held_[count_ - 1];
    --count_;
}

void DisAdapter::publish(LocalTime t) noexcept {
    for (std::size_t i = count_; i-- > 0;) {
        const Held& h = held_[i];
        // Static (algorithm 1): the stationary timeout (4.2.7.2 d, p. 37).
        const auto timeout =
            h.e.dead_reckoning == 1 ? options_.stationary_timeout : options_.timeout;
        if (t - h.heard > timeout) {
            remove(i);
            stats_.timed_out.fetch_add(1, std::memory_order_relaxed);
        }
    }
    RemoteFrame& f = state_.write_slot();
    for (std::size_t i = 0; i < count_; ++i) {
        f.entities[i] = held_[i].e;
    }
    f.count = count_;
    state_.publish();
    last_publish_ = t;
    stats_.alive.store(count_, std::memory_order_relaxed);
    stats_.publishes.fetch_add(1, std::memory_order_relaxed);
}

}  // namespace fovea
