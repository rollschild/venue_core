// Seeded generators for the parser tests (docs/DESIGN.md §3.6).
// gen_command makes valid commands with edge values. gen_line makes a valid
// line, then changes 0 to 3 bytes. The Ph6 fuzz target uses them for seeds.
#ifndef VENUE_CORE_TESTS_LINE_GEN_HPP
#define VENUE_CORE_TESTS_LINE_GEN_HPP

#include <array>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <random>
#include <string>
#include <string_view>
#include <venue_core/messages.hpp>
#include <venue_core/parser.hpp>
#include <venue_core/types.hpp>

namespace venue_core::testing {

using Rng = std::mt19937_64;

// A number in [0, n). Do not use n = 0.
inline std::uint64_t below(Rng& rng, std::uint64_t n) {
    return std::uniform_int_distribution<std::uint64_t>{0, n - 1}(rng);
}

// An unsigned field. One value in four is an edge value.
inline std::uint64_t gen_u64(Rng& rng) {
    constexpr auto max = std::numeric_limits<std::uint64_t>::max();
    constexpr std::array<std::uint64_t, 7> edges{
        0, 1, 9, 10, max / 2, (max / 2) + 1, max};
    switch (below(rng, 4)) {
        case 0:
            return edges.at(below(rng, edges.size()));
        case 1:
            return below(rng, 1000);
        case 2:
            return below(rng, 1'000'000'000);
        default:
            return rng();
    }
}

// A price. One value in four is an edge value. Half of the others are
// negative.
inline std::int64_t gen_i64(Rng& rng) {
    using Limits = std::numeric_limits<std::int64_t>;
    constexpr std::array<std::int64_t, 8> edges{
        Limits::min(), Limits::min() + 1, -10, -1, 0, 1, 10, Limits::max()};
    switch (below(rng, 4)) {
        case 0:
            return edges.at(below(rng, edges.size()));
        case 1:
            return static_cast<std::int64_t>(below(rng, 2000)) - 1000;
        case 2:
            return static_cast<std::int64_t>(below(rng, 2'000'000'000)) -
                   1'000'000'000;
        default:
            return static_cast<std::int64_t>(rng());
    }
}

// A valid command of a random type.
inline VenueCommand gen_command(Rng& rng) {
    const Side side = below(rng, 2) == 0 ? Side::Buy : Side::Sell;
    const TimeInForce tif =
        below(rng, 2) == 0 ? TimeInForce::Gtc : TimeInForce::Ioc;
    // Each braced initializer calls the generators from left to right, so
    // a seed always gives the same command.
    switch (below(rng, 5)) {
        case 0:
            return SubmitLimit{
                .command_sequence = CommandSequence{gen_u64(rng)},
                .order_id = OrderId{gen_u64(rng)},
                .side = side,
                .limit_price = Price{gen_i64(rng)},
                .quantity = Quantity{gen_u64(rng)},
                .tif = tif};
        case 1:
            return Cancel{.command_sequence = CommandSequence{gen_u64(rng)},
                          .order_id = OrderId{gen_u64(rng)}};
        case 2:
            return Reduce{.command_sequence = CommandSequence{gen_u64(rng)},
                          .order_id = OrderId{gen_u64(rng)},
                          .new_total_quantity = Quantity{gen_u64(rng)}};
        case 3:
            return Replace{.command_sequence = CommandSequence{gen_u64(rng)},
                           .old_order_id = OrderId{gen_u64(rng)},
                           .new_order_id = OrderId{gen_u64(rng)},
                           .new_price = Price{gen_i64(rng)},
                           .new_total_quantity = Quantity{gen_u64(rng)},
                           .tif = tif};
        default:
            return Uncross{.command_sequence = CommandSequence{gen_u64(rng)},
                           .reference_price = Price{gen_i64(rng)}};
    }
}

// The bytes that a change can put in a line: the bytes of the protocol, a
// space, '\r', a NUL and 0xFF.
inline constexpr std::string_view mutation_bytes{
    ",0123456789-+BSGTCIONDRUx \r\0\xff", 29};

// A valid line with 0 to 3 changes. A change removes a byte, adds a byte,
// replaces a byte or cuts the line.
inline std::string gen_line(Rng& rng) {
    std::string line;
    format_command(line, gen_command(rng));
    const std::uint64_t changes = below(rng, 4);
    for (std::uint64_t c = 0; c < changes; ++c) {
        const std::size_t at = below(rng, line.size() + 1);
        const char byte = mutation_bytes[below(rng, mutation_bytes.size())];
        switch (below(rng, 4)) {
            case 0:
                if (at < line.size()) {
                    line.erase(at, 1);
                }
                break;
            case 1:
                line.insert(at, 1, byte);
                break;
            case 2:
                line.resize(at);
                break;
            default:
                if (at < line.size()) {
                    line[at] = byte;
                }
                break;
        }
    }
    // D11: one line in four gets the '\r' of a "\r\n" line end.
    if (below(rng, 4) == 0) {
        line += '\r';
    }
    return line;
}

}  // namespace venue_core::testing

#endif  // VENUE_CORE_TESTS_LINE_GEN_HPP
