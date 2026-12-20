// The command line protocol (docs/SPEC.md §8.1, docs/DESIGN.md §3).
// The parser checks only the syntax. The engine checks the meaning
// (SPEC §3), so each layer can be tested alone.
#ifndef VENUE_CORE_PARSER_HPP
#define VENUE_CORE_PARSER_HPP

#include <cstdint>
#include <expected>
#include <string>
#include <string_view>
#include <venue_core/messages.hpp>

namespace venue_core {

enum class ParseErrc : std::uint8_t {
    EmptyLine,
    UnknownType,
    MissingField,
    BadInteger,
    IntegerOutOfRange,
    BadSide,
    BadTif,
    TrailingCharacters,
};

struct ParseError {
    ParseErrc code{};
    std::uint32_t column{0};  // a byte offset in the line (SPEC §8.1)
    friend bool operator==(const ParseError&, const ParseError&) = default;
};

// The name of SPEC §8.1, for example "missing_field".
[[nodiscard]] std::string_view to_string(ParseErrc code) noexcept;

// Parse one line, without its '\n'. Return the command, or the first error
// from left to right. No allocation, no exception.
[[nodiscard]] std::expected<VenueCommand, ParseError> parse_command(
    std::string_view line) noexcept;

// Append the line of the command, without '\n'. parse_command of the result
// gives the command again.
void format_command(std::string& out, const VenueCommand& command);

}  // namespace venue_core

#endif  // VENUE_CORE_PARSER_HPP
