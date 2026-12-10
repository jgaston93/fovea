#include "fovea/net/dis_adapter.hpp"

#include <algorithm>
#include <cmath>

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
// hour in its upper 31 bits; older if both are of one kind (absolute or
// relative) and it is behind by less than `window` (the entity's timeout):
// a PDU delivered out of order. Further behind is a sender's clock gone
// back (restarted, or another owner's relative clock), taken as current,
// not held out for its timeout. An equal stamp isn't older: some senders
// don't stamp.
bool DisAdapter::older(std::uint32_t timestamp, std::uint32_t held,
                       std::chrono::milliseconds window) noexcept {
    if ((timestamp & 1U) != (held & 1U)) {
        return false;
    }
    // 2^31 units an hour; at most half an hour (the hour wraps).
    const double units = std::chrono::duration<double>(window).count() * 2147483648.0 / 3600.0;
    const std::uint32_t behind = ((held >> 1U) - (timestamp >> 1U)) & 0x7FFFFFFFU;
    return behind != 0 && static_cast<double>(behind) < std::min(units, 1073741824.0);
}

// Static (algorithm 1): the stationary timeout (4.2.7.2 d, p. 37).
std::chrono::milliseconds DisAdapter::timeout_of(const Held& h) const noexcept {
    return h.algorithm == dis::kStatic ? options_.stationary_timeout : options_.timeout;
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
    if (h.family != dis::kEntityInformationFamily) {
        stats_.other_types.fetch_add(1, std::memory_order_relaxed);
        return;
    }
    if (h.exercise != options_.exercise) {
        stats_.other_exercise.fetch_add(1, std::memory_order_relaxed);
        return;
    }
    const auto s = dis::read_entity_state(h, pdu);
    // From an open port: values that aren't finite are refused, not drawn.
    const auto finite = [](const auto& v) {
        return std::all_of(v.begin(), v.end(), [](auto x) { return std::isfinite(x); });
    };
    if (!s || !finite(s->location) || !finite(s->orientation) || !finite(s->velocity) ||
        !finite(s->acceleration) || !finite(s->angular_velocity)) {
        stats_.rejected.fetch_add(1, std::memory_order_relaxed);
        return;
    }
    std::size_t at = find(s->key);
    if (at == npos) {
        // Deactivated lately: an older state, out of order, isn't it back.
        for (const Gone& g : gone_) {
            if (g.key == s->key && t < g.until &&
                older(h.timestamp, g.timestamp, options_.stationary_timeout)) {
                stats_.stale.fetch_add(1, std::memory_order_relaxed);
                return;
            }
        }
    }
    if (at != npos && older(h.timestamp, held_[at].timestamp, timeout_of(held_[at]))) {
        stats_.stale.fetch_add(1, std::memory_order_relaxed);  // not more current (5.3.2.5, p. 54)
        return;
    }
    if (dis::deactivated(s->appearance)) {
        // It has left the exercise: removed (5.3.2.5, p. 54).
        if (at != npos) {
            gone_[next_gone_] = Gone{s->key, h.timestamp, t + timeout_of(held_[at])};
            next_gone_ = (next_gone_ + 1) % kMaxGone;
            remove(at);
            stats_.deactivated.fetch_add(1, std::memory_order_relaxed);
        } else {
            stats_.deactivated_unknown.fetch_add(1, std::memory_order_relaxed);
        }
        return;
    }
    const bool fresh = at == npos;
    if (at == npos) {
        if (s->update) {
            // Its type and dead reckoning come only with an Entity State.
            stats_.unknown_updates.fetch_add(1, std::memory_order_relaxed);
            return;
        }
        if (count_ == held_.size()) {
            stats_.table_full.fetch_add(1, std::memory_order_relaxed);
            saw(s->type, s->key, false);  // its type listed, the entity not held
            return;
        }
        at = count_++;
        held_[at] = Held{};
        held_[at].e.key = s->key;
    }
    Held& held = held_[at];
    RemoteEntity& e = held.e;
    if (!s->update) {
        // A new entity, or one whose type has changed: counted by its type.
        if (fresh || held.e.type != s->type) {
            saw(s->type, s->key, true);
        }
        e.type = s->type;
        e.force = s->force;
        e.motion = dis::motion_of(s->dead_reckoning);
        held.algorithm = s->dead_reckoning;
        e.acceleration = Vec3(s->acceleration[0], s->acceleration[1], s->acceleration[2]);
        e.angular_velocity =
            Vec3(s->angular_velocity[0], s->angular_velocity[1], s->angular_velocity[2]);
        e.name = dis::marking_text(s->marking);  // D-071: the observer's label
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

// Notes an entity of `type` (`held`: counted; not, over the capacity: its
// type listed alone), a type first seen reported (D-069). Fixed storage: a
// type past kMaxTypesSeen is counted, not listed.
void DisAdapter::saw(std::uint64_t type, std::uint64_t entity, bool held) noexcept {
    for (std::size_t i = 0; i < types_count_; ++i) {
        if (types_[i].type == type) {
            types_[i].entities += held ? 1U : 0U;
            return;
        }
    }
    if (types_count_ == types_.size()) {
        if (held) {
            stats_.types_unlisted.fetch_add(1, std::memory_order_relaxed);
        }
        return;
    }
    types_[types_count_] = DisTypeSeen{type, entity, held ? 1U : 0U};
    const DisTypeSeen& seen = types_[types_count_++];
    if (options_.on_new_type) {
        try {
            options_.on_new_type(seen);
        } catch (...) {  // a report, never the link's end: counted
            stats_.reports_failed.fetch_add(1, std::memory_order_relaxed);
        }
    }
}

void DisAdapter::remove(std::size_t at) noexcept {
    held_[at] = held_[count_ - 1];
    --count_;
}

void DisAdapter::publish(LocalTime t) noexcept {
    for (std::size_t i = count_; i-- > 0;) {
        const Held& h = held_[i];
        if (t - h.heard > timeout_of(h)) {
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
