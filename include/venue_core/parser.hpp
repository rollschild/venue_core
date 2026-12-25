// The command line protocol (docs/SPEC.md §8.1, docs/DESIGN.md §3).
// The parser checks only the syntax. The engine checks the meaning
// (SPEC §3), so each layer can be tested alone.
#ifndef VENUE_CORE_PARSER_HPP
#define VENUE_CORE_PARSER_HPP

#include <concepts>
#include <cstddef>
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

// Call f(line) for each line of buf, without its '\n'. A last line with no
// '\n' is also a line. A '\n' at the end of buf does not start a new line.
// If f returns false, stop (DESIGN.md §3.2, D6). Return the number of lines
// given to f. f is a value, as in the standard algorithms.
template <class F>
/* boolean-testable */
    requires std::predicate<F&, std::string_view>
std::size_t for_each_line(std::string_view buf, F f) {
    // In libstdc++, `std::string_view::iterator` is raw `const char*`
    // const std::string_view::iterator end = buf.end();
    // std::string_view::iterator pos = buf.begin();
    const std::size_t end_pos = buf.size();
    std::size_t pos{};
    std::size_t count{};
    while (pos < end_pos) {
        const auto new_line_pos = buf.find('\n', pos);
        const auto line = buf.substr(pos, new_line_pos == std::string_view::npos
                                              ? end_pos - pos
                                              : new_line_pos - pos);
        ++count;
        if (!f(line)) {
            break;
        }
        pos =
            new_line_pos == std::string_view::npos ? end_pos : new_line_pos + 1;
    }

    return count;
}

}  // namespace venue_core

#endif  // VENUE_CORE_PARSER_HPP
