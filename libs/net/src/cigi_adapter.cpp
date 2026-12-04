#include "fovea/net/cigi_adapter.hpp"

#include <algorithm>
#include <chrono>
#include <cmath>

#include "fovea/core/attitude.hpp"
#include "fovea/core/celestial.hpp"
#include "fovea/core/geodesy.hpp"

namespace fovea {

namespace {

// Datagrams handled per poll(): enough for a host at many times the frame
// rate, few enough that a flood can't delay the next Start of Frame much.
constexpr int kMaxMessagesPerPoll = 64;

constexpr double kSecondsPerTick = 10e-6;  // CIGI timestamps (ICD p. 44)

// A message stamped earlier than the last by up to this much arrived out of
// order; further back, the host's clock restarted.
constexpr std::int64_t kReorderWindowTicks = 100000;  // one second

// How fast the host clock's zero may creep later (drift between two
// machines' clocks is tens of ppm).
constexpr double kEpochCreep = 100e-6;

LocalTime::duration ticks_to_duration(std::uint64_t ticks) {
    return std::chrono::duration_cast<LocalTime::duration>(std::chrono::microseconds(ticks * 10));
}

// Removes an entity by moving the last one into its slot (order is not kept).
void remove(SceneSnapshot& scene, EntityState* e) {
    EntityState* last = scene.entities.end() - 1;
    if (e != last) {
        *e = *last;
    }
    scene.entities.pop_back();
}

// Days in a month of the Gregorian calendar.
unsigned days_in_month(std::uint32_t year, std::uint32_t month) {
    constexpr std::array<unsigned, 12> kDays{31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31};
    const bool leap = (year % 4 == 0 && year % 100 != 0) || year % 400 == 0;
    return month == 2 && leap ? 29U : kDays.at(month - 1);
}

// Weather Control's standard Layer IDs 0 to 5 (ICD p. 102) are
// WeatherLayer's ids: fog, three clouds, rain, snow.
static_assert(static_cast<std::uint8_t>(cigi::WeatherLayerId::ground_fog) == 0 &&
              static_cast<std::uint8_t>(cigi::WeatherLayerId::cloud_1) == 1 &&
              static_cast<std::uint8_t>(cigi::WeatherLayerId::rain) == 4 &&
              static_cast<std::uint8_t>(cigi::WeatherLayerId::snow) == 5 && kMaxWeatherLayers == 6);

// What a HAT/HOT answer needs of its request, carried as the query's tag:
// the HAT/HOT ID (bits 0-15), Request Type (16-17) and the Host Frame
// Number's low 4 bits when it was asked (18-21).
std::uint64_t hat_hot_tag(const cigi::HatHotRequest& r, std::uint32_t host_frame) {
    return std::uint64_t{r.hat_hot_id} |
           (std::uint64_t{static_cast<std::uint8_t>(r.request_type)} << 16U) |
           (std::uint64_t{host_frame & 0xFU} << 18U);
}

// The Julian date at the start of its minute.
double to_the_minute(double jd) {
    return (std::floor((jd + 0.5) * 1440.0)) / 1440.0 - 0.5;
}

}  // namespace

CigiAdapter::CigiAdapter(const CigiAdapterOptions& options, FrameStartRing* frame_starts)
    : options_(options),
      frame_starts_(frame_starts),
      socket_(options.port, options.address),
      start_(now()) {}

std::uint32_t CigiAdapter::ig_ticks(LocalTime t) const {
    const auto us = std::chrono::duration_cast<std::chrono::microseconds>(t - start_).count();
    // Rolls over after about 12 hours, as the ICD expects (p. 216).
    return static_cast<std::uint32_t>(static_cast<std::uint64_t>(std::max<std::int64_t>(us, 0)) /
                                      10U);
}

void CigiAdapter::report_frames(const SceneSnapshot& scene) {
    if (frame_starts_ == nullptr) {
        return;
    }
    // Only the newest: older ones waited through a stall and are stale.
    std::optional<FrameStart> newest;
    std::uint32_t started = 0;
    while (const auto f = frame_starts_->try_pop()) {
        if (newest) {
            ++stats_.frames_coalesced;
        }
        newest = f;
        ++started;
    }
    if (!newest) {
        return;
    }
    // Periodic HAT/HOT requests due in these frames, answered with the
    // next; those about a destroyed entity end with an invalid answer.
    for (std::size_t i = 0; i < periodic_.size();) {
        Periodic& p = periodic_[i];
        const bool gone =
            p.request.entity_coordinates && find_entity(scene, p.request.entity_id) == nullptr;
        p.frames += started;
        if (p.frames >= p.request.update_period || gone) {
            p.frames = 0;
            request_height(p.request, scene);
        }
        if (gone) {
            periodic_[i] = periodic_[periodic_.size() - 1];
            periodic_.pop_back();
        } else {
            ++i;
        }
    }
    if (posted_) {
        options_.heights->notify();
        posted_ = false;
    }
    std::optional<UdpEndpoint> to = options_.host ? options_.host : last_sender_;
    if (to && !options_.host && options_.host_port) {
        to->port = *options_.host_port;
    }
    if (!to) {
        ++stats_.frames_unreported;
        // Nowhere to send answers either (a host that asked has an address,
        // so this is only before one has).
        stats_.hat_hot_dropped += local_answers_.size();
        local_answers_.clear();
        while (options_.heights != nullptr && options_.heights->answers.try_pop()) {
            ++stats_.hat_hot_dropped;
        }
        return;
    }
    cigi::StartOfFrame sof;
    sof.ig_mode = mode_;
    sof.timestamp_valid = true;
    sof.timestamp = ig_ticks(newest->t);
    sof.ig_frame_number = static_cast<std::uint32_t>(newest->frame);
    sof.last_host_frame_number = last_host_frame_;
    std::size_t n = cigi::encode(sof, out_, cigi::swaps(options_.byte_order));
    // The answers ready: the query thread's while they fit (the rest stay
    // in the ring for the next frame's), then those made here, asked no
    // earlier (so an invalid answer ending a periodic request comes after
    // the last valid one), which always fit.
    static_assert(cigi::kStartOfFrameSize + (HeightQueries::kCapacity + kMaxLocalAnswers) *
                                                cigi::kHatHotExtendedResponseSize <=
                  std::tuple_size_v<decltype(out_)>);
    if (options_.heights != nullptr) {
        const std::size_t reserved = local_answers_.size() * cigi::kHatHotExtendedResponseSize;
        while (out_.size() - n >= reserved + cigi::kHatHotExtendedResponseSize) {
            const auto a = options_.heights->answers.try_pop();
            if (!a) {
                break;
            }
            n += encode_answer(*a, std::span(out_).subspan(n));
        }
    }
    for (const HeightAnswer& a : local_answers_) {
        n += encode_answer(a, std::span(out_).subspan(n));
    }
    local_answers_.clear();
    if (socket_.send_to(std::span(out_).first(n), *to)) {
        ++stats_.frames_reported;
    } else {
        ++stats_.frames_unreported;
    }
}

std::size_t CigiAdapter::encode_answer(const HeightAnswer& a, std::span<std::uint8_t> out) {
    const auto id = static_cast<std::uint16_t>(a.request.tag & 0xFFFFU);
    const auto type = static_cast<cigi::HatHotRequestType>((a.request.tag >> 16U) & 0x3U);
    const auto lsn = static_cast<std::uint8_t>((a.request.tag >> 18U) & 0xFU);
    const bool swap = cigi::swaps(options_.byte_order);
    const double hat = a.request.alt_m - a.terrain_m;
    const double hot = a.terrain_m - options_.geoid_height_m;  // above mean sea level (D-035)
    std::size_t n = 0;
    if (type == cigi::HatHotRequestType::extended) {
        cigi::HatHotExtendedResponse x;
        x.hat_hot_id = id;
        x.valid = a.valid;
        x.host_frame_number_lsn = lsn;
        if (a.valid) {
            x.hat_m = hat;
            x.hot_m = hot;
            x.normal_azimuth_deg = a.normal_azimuth_deg;
            x.normal_elevation_deg = a.normal_elevation_deg;
        }
        n = cigi::encode(x, out, swap);
    } else {
        cigi::HatHotResponse r;
        r.hat_hot_id = id;
        r.valid = a.valid;
        r.hot = type == cigi::HatHotRequestType::hot;
        r.host_frame_number_lsn = lsn;
        if (a.valid) {
            r.height_m = r.hot ? hot : hat;
        }
        n = cigi::encode(r, out, swap);
    }
    if (n == 0) {
        ++stats_.hat_hot_dropped;  // no room (the caller leaves room for one)
        return 0;
    }
    ++stats_.hat_hot_answers;
    if (!a.valid) {
        ++stats_.hat_hot_invalid;
    }
    return n;
}

void CigiAdapter::answer_invalid(const HeightRequest& request) {
    HeightAnswer a;
    a.request = request;
    if (!local_answers_.push_back(a)) {
        ++stats_.hat_hot_dropped;
    }
}

void CigiAdapter::request_height(const cigi::HatHotRequest& r, const SceneSnapshot& scene) {
    HeightRequest q;
    q.tag = hat_hot_tag(r, last_host_frame_);
    if (r.entity_coordinates) {
        // X, Y, Z in the entity's body axes (forward, right, down) from its
        // latest pose. An entity that isn't there, or isn't drawn, has no
        // answer.
        const EntityState* e = find_entity(scene, r.entity_id);
        if (e == nullptr || !e->active) {
            answer_invalid(q);
            return;
        }
        const Geodetic g = ecef_to_geodetic(
            e->cur.ecef + e->cur.orientation * DVec3{r.lat_or_x, r.lon_or_y, r.alt_or_z});
        q.lat_deg = g.lat_deg;
        q.lon_deg = g.lon_deg;
        q.alt_m = g.alt_m;
    } else {
        q.lat_deg = r.lat_or_x;
        q.lon_deg = r.lon_or_y;
        q.alt_m = r.alt_or_z + options_.geoid_height_m;  // mean sea level to ellipsoid (D-035)
    }
    if (options_.heights == nullptr || !std::isfinite(q.lat_deg) || !std::isfinite(q.lon_deg) ||
        std::abs(q.lat_deg) > 90.0) {
        answer_invalid(q);
        return;
    }
    if (!options_.heights->requests.try_push(q)) {
        ++stats_.hat_hot_dropped;
        return;
    }
    posted_ = true;
}

void CigiAdapter::apply_hat_hot(const cigi::HatHotRequest& r, const SceneSnapshot& scene) {
    ++stats_.hat_hot_requests;
    // A request replaces any periodic one with its ID; Update Period 0 ends it.
    for (std::size_t i = 0; i < periodic_.size(); ++i) {
        if (periodic_[i].request.hat_hot_id == r.hat_hot_id) {
            periodic_[i] = periodic_[periodic_.size() - 1];
            periodic_.pop_back();
            break;
        }
    }
    if (r.update_period > 0 && !periodic_.push_back({r, 0})) {
        ++stats_.hat_hot_periodic_full;
    }
    request_height(r, scene);
}

bool CigiAdapter::poll(SceneState& scene) {
    report_frames(scene.edit());
    if (!socket_.wait_readable(options_.wait_ms)) {
        return true;
    }
    bool changed = false;
    for (int i = 0; i < kMaxMessagesPerPoll; ++i) {
        const auto r = socket_.receive(buffer_);
        if (!r) {
            break;
        }
        const LocalTime received = now();
        if (r->truncated) {
            ++stats_.truncated_messages;
            continue;
        }
        if (apply(std::span(buffer_).first(r->size), scene.edit(), received)) {
            last_sender_ = r->from;
            changed = true;
        }
    }
    if (posted_) {
        options_.heights->notify();
        posted_ = false;
    }
    if (changed) {
        scene.publish();
    }
    return true;
}

bool CigiAdapter::apply(std::span<const std::uint8_t> message, SceneSnapshot& scene,
                        LocalTime received) {
    cigi::MessageReader reader(message, cigi::kIgControlId);
    cigi::MessageReader::Packet packet;
    if (!reader.next(packet)) {
        ++stats_.rejected_messages;
        return false;
    }
    const auto ig = cigi::decode_ig_control(packet.bytes, reader.swapped());
    if (!ig) {
        ++stats_.rejected_messages;
        return false;
    }
    if (ig->timestamp_valid && last_host_ticks_) {
        // Signed: a small step back is a late datagram, a large one a
        // restarted clock; forward steps (rollover included) add up.
        const auto step = static_cast<std::int32_t>(ig->timestamp - *last_host_ticks_);
        if (step < 0 && step >= -kReorderWindowTicks) {
            ++stats_.stale_messages;
            return false;
        }
        if (step < 0) {
            host_epoch_.reset();  // a restarted clock: its zero is placed afresh
        }
        if (step > 0) {
            host_ticks_ += static_cast<std::uint64_t>(step);
        }
    }
    if (ig->timestamp_valid) {
        last_host_ticks_ = ig->timestamp;
        // The host clock's zero as this message places it: no earlier than
        // the true one (the message took some time to arrive), so the
        // earliest seen is the best estimate.
        const LocalTime candidate = received - ticks_to_duration(host_ticks_);
        if (!host_epoch_) {
            host_epoch_ = candidate;
        } else {
            const auto creep = std::chrono::duration_cast<LocalTime::duration>(
                (received - host_epoch_updated_) * kEpochCreep);
            host_epoch_ = std::min(*host_epoch_ + creep, candidate);
        }
        host_epoch_updated_ = received;
    }
    host_time_valid_ = ig->timestamp_valid;
    scene.smoothing_allowed = ig->extrapolation_enable;
    ++stats_.messages;
    last_host_frame_ = ig->host_frame_number;
    if (ig->ig_mode == cigi::IgMode::reset_standby) {
        if (mode_ != cigi::IgMode::reset_standby) {
            scene.entities.clear();  // entering Reset/Standby destroys every entity,
            periodic_.clear();       // ends periodic HAT/HOT requests,
            // and puts the environment back as it started (ICD 2.7.3, p. 13)
            scene.environment = options_.environment;
            last_host_ticks_.reset();  // a new session may start its clock afresh,
            host_epoch_.reset();       // and its zero is placed afresh
        }
        mode_ = cigi::IgMode::reset_standby;
        ++stats_.ignored_in_standby;
        return true;
    }
    if (mode_ == cigi::IgMode::reset_standby) {
        // The IG leaves Reset/Standby now; the rest of this message was sent
        // while it was there, and is ignored (ICD 2.8, p. 13).
        mode_ = ig->ig_mode;
        ++stats_.ignored_in_standby;
        return true;
    }
    mode_ = ig->ig_mode;

    while (reader.next(packet)) {
        const bool swap = reader.swapped();
        if (packet.id == cigi::kEntityControlId) {
            if (const auto e = cigi::decode_entity_control(packet.bytes, swap)) {
                apply_entity(*e, scene, received);
            } else {
                ++stats_.rejected_packets;
            }
        } else if (packet.id == cigi::kArticulatedPartControlId) {
            if (const auto a = cigi::decode_articulated_part_control(packet.bytes, swap)) {
                apply_articulation(*a, scene, sample_time(received));
            } else {
                ++stats_.rejected_packets;
            }
        } else if (packet.id == cigi::kShortArticulatedPartControlId) {
            if (const auto a = cigi::decode_short_articulated_part_control(packet.bytes, swap)) {
                apply_short_articulation(*a, scene, sample_time(received));
            } else {
                ++stats_.rejected_packets;
            }
        } else if (packet.id == cigi::kRateControlId) {
            if (const auto r = cigi::decode_rate_control(packet.bytes, swap)) {
                apply_rate(*r, scene, sample_time(received));
            } else {
                ++stats_.rejected_packets;
            }
        } else if (packet.id == cigi::kCelestialSphereControlId) {
            if (const auto c = cigi::decode_celestial_sphere_control(packet.bytes, swap)) {
                apply_celestial(*c, scene.environment, received);
            } else {
                ++stats_.rejected_packets;
            }
        } else if (packet.id == cigi::kAtmosphereControlId) {
            if (const auto a = cigi::decode_atmosphere_control(packet.bytes, swap)) {
                apply_atmosphere(*a, scene.environment);
            } else {
                ++stats_.rejected_packets;
            }
        } else if (packet.id == cigi::kWeatherControlId) {
            if (const auto w = cigi::decode_weather_control(packet.bytes, swap)) {
                apply_weather(*w, scene.environment);
            } else {
                ++stats_.rejected_packets;
            }
        } else if (packet.id == cigi::kHatHotRequestId) {
            if (const auto r = cigi::decode_hat_hot_request(packet.bytes, swap)) {
                apply_hat_hot(*r, scene);
            } else {
                ++stats_.rejected_packets;
            }
        } else {
            ++stats_.skipped_packets;
        }
    }
    if (reader.error() != cigi::MessageError::none) {
        ++stats_.rejected_messages;  // packets before the bad one are kept
    }
    return true;
}

void CigiAdapter::apply_entity(const cigi::EntityControl& e, SceneSnapshot& scene,
                               LocalTime received) {
    EntityState* entity = find_entity(scene, e.entity_id);
    if (e.entity_state == cigi::EntityState::destroyed) {
        if (entity != nullptr) {
            remove(scene, entity);
        }
        return;
    }
    if (e.attach) {
        // Child entities arrive in milestone 9. Until then one that was top
        // level is hidden rather than left at its old place.
        ++stats_.attached_entities;
        if (entity != nullptr) {
            entity->active = false;
        }
        return;
    }
    const Geodetic g{e.lat_or_x, e.lon_or_y, e.alt_or_z + options_.geoid_height_m};
    const Euler attitude{static_cast<double>(e.yaw_deg), static_cast<double>(e.pitch_deg),
                         static_cast<double>(e.roll_deg)};
    Pose pose;
    pose.ecef = geodetic_to_ecef(g);
    pose.orientation = body_to_ecef(g, attitude);
    pose.host_t.seconds = static_cast<double>(host_ticks_) * kSecondsPerTick;
    pose.host_t.valid = host_time_valid_;
    pose.recv_t = received;
    pose.sample_t = sample_time(received);
    if (entity == nullptr) {
        EntityState created;
        created.id = e.entity_id;
        created.cur = pose;  // no earlier sample: both the same
        created.prev = pose;
        if (!scene.entities.push_back(created)) {
            ++stats_.entity_table_full;
            return;
        }
        entity = scene.entities.end() - 1;
    } else {
        entity->prev = entity->cur;
        entity->cur = pose;
    }
    entity->model = e.entity_type;
    entity->active = e.entity_state == cigi::EntityState::active;
    entity->smooth = e.extrapolation_enable;
    ++stats_.entity_updates;
}

LocalTime CigiAdapter::sample_time(LocalTime received) const {
    return host_time_valid_ && host_epoch_ ? *host_epoch_ + ticks_to_duration(host_ticks_)
                                           : received;
}

// The part `part` of entity `entity`, made if it's new (shown, at rest);
// null with no such entity, or its parts all taken (each counted).
Articulation* CigiAdapter::articulation(SceneSnapshot& scene, std::uint16_t entity,
                                        std::uint8_t part, LocalTime at) {
    EntityState* e = find_entity(scene, entity);
    if (e == nullptr) {
        ++stats_.articulations_unknown_entity;
        return nullptr;
    }
    for (Articulation& a : e->parts) {
        if (a.part == part) {
            // Carried on to now, so what's set next starts from here and
            // what isn't keeps going (ICD 4.1.8, p. 78).
            a = articulation_at(a, at);
            return &a;
        }
    }
    Articulation made;
    made.part = part;
    made.set_at = at;
    if (!e->parts.push_back(made)) {
        ++stats_.articulations_full;
        return nullptr;
    }
    return e->parts.end() - 1;
}

void CigiAdapter::apply_articulation(const cigi::ArticulatedPartControl& p, SceneSnapshot& scene,
                                     LocalTime at) {
    Articulation* a = articulation(scene, p.entity_id, p.part_id, at);
    if (a == nullptr) {
        return;
    }
    a->enabled = p.part_enable;  // every packet: it has no enable of its own
    if (p.x_offset_enable) {
        a->offset_m.x = static_cast<double>(p.x_offset_m);
    }
    if (p.y_offset_enable) {
        a->offset_m.y = static_cast<double>(p.y_offset_m);
    }
    if (p.z_offset_enable) {
        a->offset_m.z = static_cast<double>(p.z_offset_m);
    }
    if (p.yaw_enable) {
        a->angles.yaw_deg = static_cast<double>(p.yaw_deg);
    }
    if (p.pitch_enable) {
        a->angles.pitch_deg = static_cast<double>(p.pitch_deg);
    }
    if (p.roll_enable) {
        a->angles.roll_deg = static_cast<double>(p.roll_deg);
    }
    ++stats_.articulations;
}

void CigiAdapter::apply_short_articulation(const cigi::ShortArticulatedPartControl& p,
                                           SceneSnapshot& scene, LocalTime at) {
    // Each degree of freedom in turn: the second last, so it wins where both
    // set the same one (ICD p. 75).
    const auto one = [&](std::uint8_t part, cigi::DofSelect dof, bool enable, float value) {
        if (dof == cigi::DofSelect::not_used) {
            return;  // its value and enable ignored (Table 13)
        }
        Articulation* a = articulation(scene, p.entity_id, part, at);
        if (a == nullptr) {
            return;
        }
        a->enabled = enable;
        const auto v = static_cast<double>(value);
        switch (dof) {
            case cigi::DofSelect::x_offset:
                a->offset_m.x = v;
                break;
            case cigi::DofSelect::y_offset:
                a->offset_m.y = v;
                break;
            case cigi::DofSelect::z_offset:
                a->offset_m.z = v;
                break;
            case cigi::DofSelect::yaw:
                a->angles.yaw_deg = v;
                break;
            case cigi::DofSelect::pitch:
                a->angles.pitch_deg = v;
                break;
            case cigi::DofSelect::roll:
                a->angles.roll_deg = v;
                break;
            case cigi::DofSelect::not_used:
                break;
        }
        ++stats_.articulations;
    };
    one(p.part_id_1, p.dof_select_1, p.part_enable_1, p.dof_1);
    one(p.part_id_2, p.dof_select_2, p.part_enable_2, p.dof_2);
}

// Rate Control (D-064; ICD 4.1.8): a part's rates, kept until changed,
// carried on from where it is now. An entity's own rates aren't read: an
// entity's motion between its Entity Controls is Fovea's smoothing's.
void CigiAdapter::apply_rate(const cigi::RateControl& p, SceneSnapshot& scene, LocalTime at) {
    if (!p.apply_to_part) {
        ++stats_.entity_rates_ignored;
        return;
    }
    Articulation* a = articulation(scene, p.entity_id, p.part_id, at);
    if (a == nullptr) {
        return;
    }
    a->offset_rate_mps = DVec3(static_cast<double>(p.x_rate_mps), static_cast<double>(p.y_rate_mps),
                               static_cast<double>(p.z_rate_mps));
    a->rate_dps = Euler{static_cast<double>(p.yaw_rate_dps), static_cast<double>(p.pitch_rate_dps),
                        static_cast<double>(p.roll_rate_dps)};
    ++stats_.part_rates;
}

void CigiAdapter::apply_celestial(const cigi::CelestialSphereControl& c, EnvironmentState& e,
                                  LocalTime received) {
    // The time now, carried on from the last setting, unless the packet
    // sets it.
    double jd = julian_date_at(e, received);
    bool set = false;
    if (c.date_time_valid) {
        if (c.hour > 23 || c.minute > 59) {
            ++stats_.rejected_packets;  // 0-23, 0-59 (p. 83)
            return;
        }
        // MMDDYYYY (p. 84).
        const std::uint32_t month = c.date / 1000000U;
        const std::uint32_t day = c.date / 10000U % 100U;
        const std::uint32_t year = c.date % 10000U;
        if (year < kFirstSkyYear || year > kLastSkyYear || month < 1 || month > 12 || day < 1 ||
            day > days_in_month(year, month)) {
            ++stats_.rejected_packets;
            return;
        }
        const double sent = julian_date(year, month, day, c.hour * 3600.0 + c.minute * 60.0);
        // A host may send its time with every frame: within the minute it
        // names, the clock keeps its seconds, so a running one isn't held
        // to the minute.
        if (std::abs(to_the_minute(jd) - sent) > 0.5 / 86400.0) {
            jd = sent;
            set = true;
        }
    }
    // Rebased only when something changes: every packet adding a rounding
    // to the date would wear it.
    if (set || c.ephemeris_enable != e.time_runs) {
        e.julian_date = jd;
        e.set_at = received;
        e.time_runs = c.ephemeris_enable;
    }
    ++stats_.environment_updates;
}

void CigiAdapter::apply_atmosphere(const cigi::AtmosphereControl& a, EnvironmentState& e) {
    // >= 0 (p. 86), but none at all can't be drawn (nor set in config).
    if (!std::isfinite(a.visibility_range_m) || a.visibility_range_m <= 0.0F) {
        ++stats_.rejected_packets;
        return;
    }
    e.visibility_m = static_cast<double>(a.visibility_range_m);
    ++stats_.environment_updates;
}

void CigiAdapter::apply_weather(const cigi::WeatherControl& w, EnvironmentState& e) {
    const std::optional<WeatherKind> kind = weather_kind_of(w.layer_id);
    if (w.scope != cigi::WeatherScope::global || !kind) {
        ++stats_.weather_ignored;
        return;
    }
    WeatherLayer* found = nullptr;
    for (WeatherLayer& l : e.layers) {
        if (l.id == w.layer_id) {
            found = &l;
        }
    }
    if (!w.weather_enable) {
        if (found != nullptr) {
            *found = *(e.layers.end() - 1);  // order is not kept: the renderer sorts
            e.layers.pop_back();
        }
        ++stats_.environment_updates;
        return;
    }
    if (!std::isfinite(w.base_elevation_m) || !std::isfinite(w.thickness_m) ||
        !std::isfinite(w.visibility_range_m) || !std::isfinite(w.coverage) ||
        w.thickness_m < 0.0F || w.visibility_range_m < 0.0F) {
        ++stats_.rejected_packets;
        return;
    }
    WeatherLayer layer;
    layer.kind = *kind;
    layer.id = w.layer_id;
    layer.base_m = static_cast<double>(w.base_elevation_m) + options_.geoid_height_m;
    layer.thickness_m = static_cast<double>(w.thickness_m);
    layer.coverage = std::clamp(static_cast<double>(w.coverage) / 100.0, 0.0, 1.0);
    layer.visibility_m = static_cast<double>(w.visibility_range_m);
    if (found != nullptr) {
        *found = layer;
    } else {
        // Six ids, six places: never full.
        (void)e.layers.push_back(layer);
    }
    ++stats_.environment_updates;
}

}  // namespace fovea
