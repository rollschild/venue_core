// Canonical text (docs/SPEC.md §8.2–§8.4, docs/DESIGN.md §3): the event
// lines, the state text and the FNV-1a digest. The text comes from field
// values, never from object bytes, so padding never gets into it.
#ifndef VENUE_CORE_CANONICAL_HPP
#define VENUE_CORE_CANONICAL_HPP

#include <array>
#include <charconv>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <string_view>
#include <venue_core/messages.hpp>
#include <venue_core/types.hpp>

namespace venue_core {

// ----- Integers -----

// The shortest decimal spelling (std::to_chars): no leading zeros, no '+'.
inline void append_u64(std::string& out, std::uint64_t value) {
    std::array<char, 24> buf{};
    const auto res =
        std::to_chars(buf.data(), std::to_address(buf.end()), value);
    out.append(std::string_view{buf.data(), res.ptr});
}

inline void append_i64(std::string& out, std::int64_t value) {
    std::array<char, 24> buf{};
    const auto res =
        std::to_chars(buf.data(), std::to_address(buf.end()), value);
    out.append(std::string_view{buf.data(), res.ptr});
}

// 16 lowercase hexadecimal digits, with leading zeros (a digest).
inline void append_hex64(std::string& out, std::uint64_t value) {
    std::array<char, 16> buf{};
    const auto res =
        std::to_chars(buf.data(), std::to_address(buf.end()), value, 16);
    const std::string_view digits{buf.data(), res.ptr};
    out.append(buf.size() - digits.size(), '0');
    out.append(digits);
}

// ----- Codes shared by the command lines and the event lines -----

[[nodiscard]] constexpr std::string_view to_code(Side side) noexcept {
    return side == Side::Buy ? "B" : "S";
}

[[nodiscard]] constexpr std::string_view to_code(TimeInForce tif) noexcept {
    return tif == TimeInForce::Gtc ? "GTC" : "IOC";
}

// ----- Event lines (SPEC §8.2) -----

// Append the line of one event, with '\n'.
void append_event(std::string& out, const VenueEventEnvelope& envelope);

// ----- State text (SPEC §8.3) -----

// The hidden counters of a venue. Named fields, so that two counters cannot
// change places at the call site.
struct StateHeader {
    CommandSequence last_command;
    PrioritySequence next_priority;
    VenueSequence next_venue_sequence;
    MatchId next_match_id;
    TradingPhase phase{};
};

inline void append_state_header(std::string& out, const StateHeader& header) {
    out += "venue_core.state v1\nseq cmd=";
    append_u64(out, header.last_command.value);
    out += " prio=";
    append_u64(out, header.next_priority.value);
    out += " event=";
    append_u64(out, header.next_venue_sequence.value);
    out += " match=";
    append_u64(out, header.next_match_id.value);
    out +=
        header.phase == TradingPhase::Continuous ? " phase=C\n" : " phase=P\n";
}

// "L <B|A> <price> <total> <count>". A for an ask: the book side, not the
// order side.
inline void append_level(std::string& out, Side side, Price price,
                         Quantity total, std::size_t count) {
    out += side == Side::Buy ? "L B " : "L A ";
    append_i64(out, price.value);
    out += ' ';
    append_u64(out, total.value);
    out += ' ';
    append_u64(out, count);
    out += '\n';
}

// "O <id> <leaves> <filled> <total> <priority>". A template, because the
// engine (RestingOrder) and the oracle (LiveOrder) use different types with
// the same field names.
template <class Order>
void append_order(std::string& out, const Order& order) {
    out += "O ";
    append_u64(out, order.id.value);
    out += ' ';
    append_u64(out, order.leaves.value);
    out += ' ';
    append_u64(out, order.filled.value);
    out += ' ';
    append_u64(out, order.total.value);
    out += ' ';
    append_u64(out, order.priority.value);
    out += '\n';
}

// ----- Digest (SPEC §8.4) -----

inline constexpr std::uint64_t fnv_offset_basis = 0xcbf29ce484222325ULL;
inline constexpr std::uint64_t fnv_prime = 0x100000001b3ULL;

// Continue the FNV-1a 64 hash `hash` over `bytes`. Thus
// fnv1a64(b, fnv1a64(a)) == fnv1a64(a + b).
[[nodiscard]] constexpr std::uint64_t fnv1a64(
    std::string_view bytes, std::uint64_t hash = fnv_offset_basis) noexcept {
    for (const char b : bytes) {
        // hash = static_cast<unsigned char>(b) xor hash;
        hash ^= static_cast<unsigned char>(b);
        hash *= fnv_prime;
    }

    return hash;
}

}  // namespace venue_core

#endif  // VENUE_CORE_CANONICAL_HPP
