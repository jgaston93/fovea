#include "fovea/net/dis.hpp"

#include <array>
#include <bit>
#include <cstdio>
#include <cstring>
#include <type_traits>

namespace fovea::dis {
namespace {

// Big-endian fields (6.1, p. 219).
template <typename T>
T get(std::span<const std::uint8_t> in, std::size_t at) {
    using U = std::conditional_t<
        sizeof(T) == 8, std::uint64_t,
        std::conditional_t<sizeof(T) == 4, std::uint32_t,
                           std::conditional_t<sizeof(T) == 2, std::uint16_t, std::uint8_t>>>;
    U v = 0;
    for (std::size_t i = 0; i < sizeof(T); ++i) {
        v = static_cast<U>((v << 8U) | in[at + i]);
    }
    return std::bit_cast<T>(v);
}

std::uint64_t read_type(std::span<const std::uint8_t> in, std::size_t at) {
    return type_key(in[at], in[at + 1], get<std::uint16_t>(in, at + 2), in[at + 4], in[at + 5],
                    in[at + 6], in[at + 7]);
}

std::array<float, 3> read_floats(std::span<const std::uint8_t> in, std::size_t at) {
    return {get<float>(in, at), get<float>(in, at + 4), get<float>(in, at + 8)};
}

}  // namespace

Motion motion_of(std::uint8_t algorithm) {
    if (algorithm < 2 || algorithm > 9) {
        return {};
    }
    Motion m;
    m.axes = algorithm <= 5 ? Motion::Axes::world : Motion::Axes::body;
    m.accelerating = algorithm == 4 || algorithm == 5 || algorithm == 8 || algorithm == 9;
    m.turning = algorithm == 3 || algorithm == 4 || algorithm == 7 || algorithm == 8;
    return m;
}

std::optional<Header> read_header(std::span<const std::uint8_t> in) {
    if (in.size() < kHeaderSize) {
        return std::nullopt;
    }
    // Table 98, p. 303: 0 Protocol Version | 1 Exercise Identifier | 2 PDU
    // Type | 3 Protocol Family | 4-7 Timestamp | 8-9 Length | 10 PDU Status
    // | 11 padding.
    Header h;
    h.version = in[0];
    h.exercise = in[1];
    h.type = in[2];
    h.family = in[3];
    h.timestamp = get<std::uint32_t>(in, 4);
    h.length = get<std::uint16_t>(in, 8);
    h.status = in[10];
    return h;
}

std::optional<EntityState> read_entity_state(const Header& h, std::span<const std::uint8_t> in) {
    if (h.type != kEntityStatePdu && h.type != kEntityStateUpdatePdu) {
        return std::nullopt;
    }
    EntityState e;
    e.update = h.type == kEntityStateUpdatePdu;
    const std::size_t fixed = e.update ? kEntityStateUpdateSize : kEntityStateSize;
    if (in.size() < fixed) {
        return std::nullopt;
    }
    // Both: 12-17 Entity ID (site, application, entity), 19 Number of
    // Variable Parameter Records (N); then N records of 16 octets.
    e.key = entity_key(get<std::uint16_t>(in, 12), get<std::uint16_t>(in, 14),
                       get<std::uint16_t>(in, 16));
    const std::size_t records = in[19];
    if (in.size() < fixed + records * kVariableParameterSize) {
        return std::nullopt;
    }
    if (e.update) {
        // Table 137, p. 345: 18 padding | 20-31 Linear Velocity | 32-55
        // Location | 56-67 Orientation | 68-71 Appearance.
        e.velocity = read_floats(in, 20);
        e.location = {get<double>(in, 32), get<double>(in, 40), get<double>(in, 48)};
        e.orientation = read_floats(in, 56);
        e.appearance = get<std::uint32_t>(in, 68);
        return e;
    }
    // Table 134, pp. 338-340: 18 Force ID | 20-27 Entity Type | 28-35
    // Alternate Entity Type | 36-47 Linear Velocity | 48-71 Location | 72-83
    // Orientation | 84-87 Appearance | 88 Dead Reckoning Algorithm | 89-103
    // Other Parameters | 104-115 Linear Acceleration | 116-127 Angular
    // Velocity | 128-139 Marking | 140-143 Capabilities.
    e.force = in[18];
    e.type = read_type(in, 20);
    e.alternate_type = read_type(in, 28);
    e.velocity = read_floats(in, 36);
    e.location = {get<double>(in, 48), get<double>(in, 56), get<double>(in, 64)};
    e.orientation = read_floats(in, 72);
    e.appearance = get<std::uint32_t>(in, 84);
    e.dead_reckoning = in[88];
    e.acceleration = read_floats(in, 104);
    e.angular_velocity = read_floats(in, 116);
    e.marking_set = in[128];
    std::memcpy(e.marking.data(), in.data() + 129, e.marking.size());
    return e;
}

std::array<char, 12> marking_text(const std::array<std::uint8_t, 11>& marking) {
    std::array<char, 12> text{};
    for (std::size_t i = 0; i < marking.size() && marking[i] != 0; ++i) {
        const std::uint8_t c = marking[i];
        text[i] = c >= 0x20 && c <= 0x7E ? static_cast<char>(c) : '?';
    }
    return text;
}

std::string type_text(std::uint64_t type) {
    std::array<char, 40> text{};
    (void)std::snprintf(
        text.data(), text.size(), "%u.%u.%u.%u.%u.%u.%u", static_cast<unsigned>(type >> 56U),
        static_cast<unsigned>((type >> 48U) & 0xFFU),
        static_cast<unsigned>((type >> 32U) & 0xFFFFU),
        static_cast<unsigned>((type >> 24U) & 0xFFU), static_cast<unsigned>((type >> 16U) & 0xFFU),
        static_cast<unsigned>((type >> 8U) & 0xFFU), static_cast<unsigned>(type & 0xFFU));
    return text.data();
}

std::string entity_text(std::uint64_t key) {
    std::array<char, 24> text{};
    (void)std::snprintf(
        text.data(), text.size(), "%u:%u:%u", static_cast<unsigned>((key >> 32U) & 0xFFFFU),
        static_cast<unsigned>((key >> 16U) & 0xFFFFU), static_cast<unsigned>(key & 0xFFFFU));
    return text.data();
}

}  // namespace fovea::dis
