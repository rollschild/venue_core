// A second parser for the differential test (docs/SPEC.md §8.1).
// It cuts the whole line into fields first, then checks each field by its
// index. It does not use std::from_chars. A different structure finds
// different bugs. It is slow and simple, as a test oracle must be.
#ifndef VENUE_CORE_TESTS_PARSER_MODEL_HPP
#define VENUE_CORE_TESTS_PARSER_MODEL_HPP

#include <expected>
#include <string_view>
#include <venue_core/messages.hpp>
#include <venue_core/parser.hpp>

namespace venue_core::testing {

// The SPEC §8.1 result for one line: the command, or the first error.
[[nodiscard]] std::expected<VenueCommand, ParseError> model_parse(
    std::string_view line);

}  // namespace venue_core::testing

#endif  // VENUE_CORE_TESTS_PARSER_MODEL_HPP
