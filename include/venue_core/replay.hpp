// Replay of a command log (docs/DESIGN.md §3, docs/ARCHITECTURE.md F5).
// The same log gives the same digests on each run: the Ph5 exit check.
// No file I/O: the caller gives the bytes (D7).
#ifndef VENUE_CORE_REPLAY_HPP
#define VENUE_CORE_REPLAY_HPP

#include <cstddef>
#include <cstdint>
#include <expected>
#include <string>
#include <string_view>
#include <venue_core/parser.hpp>
#include <venue_core/types.hpp>

namespace venue_core {

struct ReplayResult {
    std::size_t commands{0};        // the lines that replay ran
    std::size_t events{0};          // all events of all commands
    std::uint64_t event_digest{0};  // FNV-1a 64 over all event lines
    std::uint64_t state_digest{0};  // FNV-1a 64 over the final state text
};

struct ReplayError {
    std::size_t line_number{0};  // 1 for the first line of the log
    ParseError error;
};

// The texts that the two digests cover. Use them to find the first different
// line when two digests are not equal (ARCHITECTURE.md F5.3, D8).
struct ReplayTexts {
    std::string events;  // all event lines, in order
    std::string state;   // the state text after the last command
};

// Run each line of log on a new MapEngine with this config. Stop at the
// first line that does not parse (DESIGN.md §3.5). If texts is not null,
// also append the event lines and the state text to it. After a parse error,
// texts has the event lines of the lines before the error, and no state text.
[[nodiscard]] std::expected<ReplayResult, ReplayError> replay_log(
    std::string_view log, const VenueConfig& config = {},
    ReplayTexts* texts = nullptr);

}  // namespace venue_core

#endif  // VENUE_CORE_REPLAY_HPP
