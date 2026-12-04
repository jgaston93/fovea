#include "session.hpp"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <thread>

#include "fovea/core/scene.hpp"

namespace fovea::test_host {

Session::Session(const UdpEndpoint& ig, std::uint16_t local_port, std::uint32_t local_address,
                 bool smoothing, cigi::ByteOrder order)
    : socket_(local_port, local_address),
      ig_(ig),
      start_(now()),
      smoothing_(smoothing),
      swap_(cigi::swaps(order)) {}

void Session::read_start_of_frames(LocalTime t) {
    std::array<std::uint8_t, 2048> buffer{};
    while (const auto r = socket_.receive(buffer)) {
        if (r->truncated) {
            continue;
        }
        cigi::MessageReader reader{std::span(buffer).first(r->size), cigi::kStartOfFrameId};
        cigi::MessageReader::Packet p;
        if (!reader.next(p)) {
            continue;
        }
        const auto sof = cigi::decode_start_of_frame(p.bytes, reader.swapped());
        if (!sof) {
            continue;
        }
        ++stats_.start_of_frames;
        last_ig_frame_ = sof->ig_frame_number;
        stats_.last_ig_frame = sof->ig_frame_number;
        operating_ = sof->ig_mode == cigi::IgMode::operate;
        // The host frame it acknowledges, if still remembered.
        auto& sent = sent_[sof->last_host_frame_number % sent_.size()];
        if (operating_ && sent) {
            const double ms = std::chrono::duration<double, std::milli>(t - *sent).count();
            ++stats_.round_trips;
            stats_.round_trip_mean_ms +=
                (ms - stats_.round_trip_mean_ms) / static_cast<double>(stats_.round_trips);
            stats_.round_trip_max_ms = std::max(stats_.round_trip_max_ms, ms);
            sent.reset();  // count each host frame once
        }
    }
}

bool Session::wait_start_of_frame(int timeout_ms) {
    const std::uint64_t before = stats_.start_of_frames;
    if (socket_.wait_readable(timeout_ms)) {
        read_start_of_frames(now());
    }
    return stats_.start_of_frames > before;
}

void Session::wait_until(LocalTime deadline) {
    for (;;) {
        const auto left = deadline - now();
        if (left <= LocalTime::duration::zero()) {
            return;
        }
        // Whole milliseconds for the socket wait, the rest slept exactly.
        const auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(left).count();
        if (ms == 0) {
            std::this_thread::sleep_until(deadline);
            return;
        }
        if (socket_.wait_readable(static_cast<int>(ms))) {
            read_start_of_frames(now());
        }
    }
}

void Session::send_frame(const FlightState& state, LocalTime t) {
    read_start_of_frames(t);
    ++host_frame_;
    cigi::IgControl ig;
    ig.ig_mode = cigi::IgMode::operate;
    ig.host_frame_number = host_frame_;
    ig.last_ig_frame_number = last_ig_frame_;
    ig.timestamp_valid = true;
    ig.extrapolation_enable = smoothing_;
    const auto us = std::chrono::duration_cast<std::chrono::microseconds>(t - start_).count();
    ig.timestamp = static_cast<std::uint32_t>(static_cast<std::uint64_t>(us) / 10U);

    // IG Control, entity 0, and an environment change at most: the
    // celestial sphere, the atmosphere and six weather layers.
    std::array<std::uint8_t,
               cigi::kIgControlSize + cigi::kEntityControlSize + cigi::kCelestialSphereControlSize +
                   cigi::kAtmosphereControlSize + kMaxWeatherLayers * cigi::kWeatherControlSize +
                   kMaxArticulations*(cigi::kArticulatedPartControlSize + cigi::kRateControlSize)>
        out{};
    std::size_t n = cigi::encode(ig, out, swap_);
    // Until the IG reports Operate, IG Control alone (ICD 2.8).
    if (operating_) {
        cigi::EntityControl e;
        e.entity_id = 0;
        e.entity_state = cigi::EntityState::active;
        e.extrapolation_enable = smoothing_;
        e.lat_or_x = state.position.lat_deg;
        e.lon_or_y = state.position.lon_deg;
        e.alt_or_z = state.position.alt_m;
        e.yaw_deg = static_cast<float>(state.attitude.yaw_deg);
        e.pitch_deg = static_cast<float>(state.attitude.pitch_deg);
        e.roll_deg = static_cast<float>(state.attitude.roll_deg);
        n += cigi::encode(e, std::span(out).subspan(n), swap_);
        const double since_s = std::chrono::duration<double>(t - start_).count();
        for (const SpinningPart& part : articulations_) {
            cigi::ArticulatedPartControl a;
            a.entity_id = 0;
            a.part_id = part.part;
            a.part_enable = true;
            const float angle = spinning_angle(part, since_s);
            if (part.dof == cigi::DofSelect::roll) {
                a.roll_enable = true;
                a.roll_deg = angle;
            } else {
                a.yaw_enable = true;
                a.yaw_deg = angle;
            }
            n += cigi::encode(a, std::span(out).subspan(n), swap_);
            // Its rate too (D-064), so the IG turns it between messages.
            cigi::RateControl r;
            r.entity_id = 0;
            r.part_id = part.part;
            r.apply_to_part = true;
            const auto rate = static_cast<float>(part.rate_dps);
            (part.dof == cigi::DofSelect::roll ? r.roll_rate_dps : r.yaw_rate_dps) = rate;
            n += cigi::encode(r, std::span(out).subspan(n), swap_);
        }
        if (pending_.celestial) {
            n += cigi::encode(*pending_.celestial, std::span(out).subspan(n), swap_);
        }
        if (pending_.atmosphere) {
            n += cigi::encode(*pending_.atmosphere, std::span(out).subspan(n), swap_);
        }
        for (const cigi::WeatherControl& w : pending_.weather) {
            n += cigi::encode(w, std::span(out).subspan(n), swap_);
        }
        pending_ = {};
    }
    if (socket_.send_to(std::span(out).first(n), ig_)) {
        ++stats_.messages_sent;
        sent_[host_frame_ % sent_.size()] = t;
    }
}

float spinning_angle(const SpinningPart& part, double since_s) {
    double wrapped = std::fmod(part.rate_dps * since_s, 360.0);
    wrapped += wrapped < 0.0 ? 360.0 : 0.0;
    auto angle = static_cast<float>(wrapped);
    if (angle >= 360.0F) {
        angle = 0.0F;  // a hair under 360, rounded up
    }
    if (part.dof == cigi::DofSelect::roll && angle >= 180.0F) {
        angle -= 360.0F;
    }
    return angle;
}

void Session::set_articulations(const std::vector<SpinningPart>& parts) {
    articulations_ = parts;
}

void Session::queue_environment(const EnvironmentChange& change) {
    if (change.celestial) {
        pending_.celestial = change.celestial;
    }
    if (change.atmosphere) {
        pending_.atmosphere = change.atmosphere;
    }
    for (const cigi::WeatherControl& w : change.weather) {
        // The newest for each layer; as many as the message has room for.
        auto same =
            std::find_if(pending_.weather.begin(), pending_.weather.end(),
                         [&](const cigi::WeatherControl& p) { return p.layer_id == w.layer_id; });
        if (same != pending_.weather.end()) {
            *same = w;
        } else if (pending_.weather.size() < kMaxWeatherLayers) {
            pending_.weather.push_back(w);
        }
    }
}

}  // namespace fovea::test_host
