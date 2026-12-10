#pragma once

// DIS, IEEE Std 1278.1-2012 (D-066): the PDUs an image generator reads to
// draw other simulations' entities, written from the standard (cited by
// clause, table and printed page) and SISO-REF-010 (its enumerations, by
// UID; v37, 2026; reprinted with permission from SISO Inc.). Big-endian on
// the wire (6.1, p. 219). Reading only; nothing allocates.

#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <string>

#include "fovea/core/remote_entities.hpp"

namespace fovea::dis {

// Protocol Version (SISO-REF-010 UID 3): 7 is IEEE 1278.1-2012, 6 IEEE
// 1278.1A-1998.
inline constexpr std::uint8_t kVersion2012 = 7;
inline constexpr std::uint8_t kVersion1998 = 6;
// PDU Type (UID 4) and Protocol Family (5.2.4, p. 48).
inline constexpr std::uint8_t kEntityStatePdu = 1;
inline constexpr std::uint8_t kEntityStateUpdatePdu = 67;
inline constexpr std::uint8_t kEntityInformationFamily = 1;

inline constexpr std::size_t kHeaderSize = 12;             // Table 98, p. 303
inline constexpr std::size_t kEntityStateSize = 144;       // Table 134, p. 340, before its records
inline constexpr std::size_t kEntityStateUpdateSize = 72;  // Table 137, p. 346, likewise
inline constexpr std::size_t kVariableParameterSize = 16;  // each record (6.2.94)
inline constexpr std::size_t kMaxPduSize = 8192;           // 6.3.3, p. 336

// The PDU Header record (6.2.66, Table 98, p. 303).
struct Header {
    std::uint8_t version = 0;
    std::uint8_t exercise = 0;
    std::uint8_t type = 0;
    std::uint8_t family = 0;
    std::uint32_t timestamp = 0;  // 6.2.88: bit 0 absolute (1) or relative; the rest past the hour
    std::uint16_t length = 0;     // octets, the header included
    std::uint8_t status = 0;      // PDU Status (6.2.67, p. 303)
};

// The header at the start of `in`, if there's room for one.
std::optional<Header> read_header(std::span<const std::uint8_t> in);

// Entity Identifier (6.2.28): site, application, entity, packed as one key.
inline std::uint64_t entity_key(std::uint16_t site, std::uint16_t application,
                                std::uint16_t entity) {
    return (std::uint64_t{site} << 32U) | (std::uint64_t{application} << 16U) | entity;
}

// Entity Type (6.2.30): kind, domain, country (16 bits), category,
// subcategory, specific, extra, packed most significant first, so a type's
// leading fields compare as its high bits.
inline std::uint64_t type_key(std::uint8_t kind, std::uint8_t domain, std::uint16_t country,
                              std::uint8_t category, std::uint8_t subcategory,
                              std::uint8_t specific, std::uint8_t extra) {
    return (std::uint64_t{kind} << 56U) | (std::uint64_t{domain} << 48U) |
           (std::uint64_t{country} << 32U) | (std::uint64_t{category} << 24U) |
           (std::uint64_t{subcategory} << 16U) | (std::uint64_t{specific} << 8U) | extra;
}

// A type key as DIS writes an Entity Type: kind.domain.country.category.
// subcategory.specific.extra (for reports; allocates).
std::string type_text(std::uint64_t type);
// An entity key as site:application:entity (for reports; allocates).
std::string entity_text(std::uint64_t key);

// An Entity State PDU's (7.2.2, Table 134, pp. 338-340) or an Entity State
// Update PDU's (7.2.5, Table 137, pp. 345-346) fields an image generator
// uses. An update has no types, force or dead reckoning parameters.
struct EntityState {
    bool update = false;  // an Entity State Update: only the fields it carries are set
    std::uint64_t key = 0;
    std::uint8_t force = 0;
    std::uint64_t type = 0;
    std::uint64_t alternate_type = 0;
    std::array<float, 3> velocity{};     // m/s
    std::array<double, 3> location{};    // ECEF, WGS-84, metres (1.6.3.1, p. 3)
    std::array<float, 3> orientation{};  // psi, theta, phi, radians (1.6.3.2, p. 5)
    std::uint32_t appearance = 0;
    std::uint8_t dead_reckoning = 0;          // UID 44
    std::array<float, 3> acceleration{};      // m/s²
    std::array<float, 3> angular_velocity{};  // rad/s, body axes
    // Entity Marking record (6.2.29, Table 55, p. 266): its character set
    // (UID 45: 1 ASCII, 2 U.S. Army Marking, 3 Digit Chevron, 4 UTF-8) and
    // its 11 octets, as sent.
    std::uint8_t marking_set = 0;
    std::array<std::uint8_t, 11> marking{};
};

// A marking's printable ASCII (D-071): its octets up to the first NUL, each
// outside space to tilde shown as '?', NUL-terminated; for a person to read,
// whatever its character set.
std::array<char, 12> marking_text(const std::array<std::uint8_t, 11>& marking);

// Appearance bits (UID 31-43, by kind and domain; the same across them):
// State (bit 23): 1 Deactivated (5.3.2.4 d, p. 54); Is Frozen (bit 21).
inline bool deactivated(std::uint32_t appearance) {
    return ((appearance >> 23U) & 1U) != 0;
}
inline bool frozen(std::uint32_t appearance) {
    return ((appearance >> 21U) & 1U) != 0;
}

// The motion a Dead Reckoning Algorithm (UID 44) names (Annex E, Table
// E.1, p. 675): 2 FPW, 3 RPW, 4 RVW, 5 FVW in world axes; 6 FPB, 7 RPB,
// 8 RVB, 9 FVB in body axes; R the rotating ones, V the accelerating ones.
// 1 Static, 0 Other and any other: held (a receiver isn't told what to do
// with an algorithm the standard doesn't define, 5.3.2.3.2 g, pp. 52-53).
inline constexpr std::uint8_t kStatic = 1;
Motion motion_of(std::uint8_t algorithm);

// An Entity State or Entity State Update PDU whose header is `h`, its
// bytes `in` (the PDU's own, h.length of them). Nothing if it's another
// type, or shorter than its fields and its Variable Parameter records say.
std::optional<EntityState> read_entity_state(const Header& h, std::span<const std::uint8_t> in);

}  // namespace fovea::dis
