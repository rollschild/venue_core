#include "parser_model.hpp"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <limits>
#include <span>
#include <string_view>
#include <vector>
#include <venue_core/messages.hpp>
#include <venue_core/parser.hpp>
#include <venue_core/types.hpp>

namespace venue_core::testing {
namespace {

enum class Kind : std::uint8_t { U64, I64, Side, Tif };

// The field kinds after the type field, in SPEC §8.1 order.
constexpr std::array submit_kinds{Kind::U64, Kind::U64, Kind::Side,
                                  Kind::I64, Kind::U64, Kind::Tif};
constexpr std::array cancel_kinds{Kind::U64, Kind::U64};
constexpr std::array reduce_kinds{Kind::U64, Kind::U64, Kind::U64};
constexpr std::array replace_kinds{Kind::U64, Kind::U64, Kind::U64,
                                   Kind::I64, Kind::U64, Kind::Tif};
constexpr std::array uncross_kinds{Kind::U64, Kind::I64};

std::span<const Kind> kinds_of(char type) {
    switch (type) {
        case 'N':
            return submit_kinds;
        case 'C':
            return cancel_kinds;
        case 'D':
            return reduce_kinds;
        case 'R':
            return replace_kinds;
        default:
            return uncross_kinds;
    }
}

struct Field {
    std::string_view text;
    std::size_t column{0};
};

// Each ',' ends one field and starts the next. A line with k commas has
// k + 1 fields. Some fields can be empty.
std::vector<Field> split(std::string_view line) {
    std::vector<Field> fields;
    std::size_t start = 0;
    for (std::size_t i = 0; i <= line.size(); ++i) {
        if (i == line.size() || line[i] == ',') {
            fields.push_back(
                Field{.text = line.substr(start, i - start), .column = start});
            start = i + 1;
        }
    }
    return fields;
}

// One parsed field. Only the member of the field kind has a value.
struct Value {
    std::uint64_t u{0};
    std::int64_t i{0};
    Side side{};
    TimeInForce tif{};
};

bool is_digit(char c) { return c >= '0' && c <= '9'; }

// D3: one spelling for each value. D4: the spelling first, then the value.
std::expected<Value, ParseErrc> read_integer(std::string_view text,
                                             bool is_signed) {
    const bool negative = is_signed && text.starts_with('-');
    const std::string_view digits = negative ? text.substr(1) : text;
    if (digits.empty() || !std::ranges::all_of(digits, is_digit)) {
        return std::unexpected(ParseErrc::BadInteger);
    }
    if (digits.size() > 1 && digits.front() == '0') {
        return std::unexpected(ParseErrc::BadInteger);
    }
    if (negative && digits == "0") {
        return std::unexpected(ParseErrc::BadInteger);
    }

    constexpr auto max = std::numeric_limits<std::uint64_t>::max();
    std::uint64_t magnitude = 0;
    for (const char c : digits) {
        const auto digit = static_cast<std::uint64_t>(c - '0');
        if (magnitude > (max - digit) / 10) {
            return std::unexpected(ParseErrc::IntegerOutOfRange);
        }
        magnitude = (magnitude * 10) + digit;
    }

    Value value;
    if (!is_signed) {
        value.u = magnitude;
        return value;
    }
    constexpr auto i64_max =
        static_cast<std::uint64_t>(std::numeric_limits<std::int64_t>::max());
    if (negative) {
        if (magnitude > i64_max + 1) {
            return std::unexpected(ParseErrc::IntegerOutOfRange);
        }
        value.i = magnitude == i64_max + 1
                      ? std::numeric_limits<std::int64_t>::min()
                      : -static_cast<std::int64_t>(magnitude);
        return value;
    }
    if (magnitude > i64_max) {
        return std::unexpected(ParseErrc::IntegerOutOfRange);
    }
    value.i = static_cast<std::int64_t>(magnitude);
    return value;
}

std::expected<Value, ParseErrc> read_field(Kind kind, std::string_view text) {
    Value value;
    switch (kind) {
        case Kind::U64:
            return read_integer(text, false);
        case Kind::I64:
            return read_integer(text, true);
        case Kind::Side:
            if (text == "B" || text == "S") {
                value.side = text == "B" ? Side::Buy : Side::Sell;
                return value;
            }
            return std::unexpected(ParseErrc::BadSide);
        case Kind::Tif:
            if (text == "GTC" || text == "IOC") {
                value.tif = text == "GTC" ? TimeInForce::Gtc : TimeInForce::Ioc;
                return value;
            }
            return std::unexpected(ParseErrc::BadTif);
    }
    return std::unexpected(ParseErrc::BadInteger);
}

std::unexpected<ParseError> error(ParseErrc code, std::size_t column) {
    return std::unexpected(
        ParseError{.code = code, .column = static_cast<std::uint32_t>(column)});
}

}  // namespace

std::expected<VenueCommand, ParseError> model_parse(std::string_view line) {
    // D11: the line is all bytes before a last '\r'.
    if (!line.empty() && line[line.size() - 1] == '\r') {
        line = line.substr(0, line.size() - 1);
    }
    if (line.empty()) {
        return error(ParseErrc::EmptyLine, 0);
    }
    const std::vector<Field> fields = split(line);
    const std::string_view type = fields.front().text;
    if (type.size() != 1 || !std::string_view{"NCDRU"}.contains(type.front())) {
        return error(ParseErrc::UnknownType, 0);
    }

    // Check the fields that the type needs, from left to right.
    const std::span<const Kind> kinds = kinds_of(type.front());
    std::array<Value, submit_kinds.size()> v{};
    for (std::size_t k = 0; k < kinds.size(); ++k) {
        if (k + 1 >= fields.size()) {
            return error(ParseErrc::MissingField, line.size());
        }
        const Field& field = fields[k + 1];
        const auto value = read_field(kinds[k], field.text);
        if (!value) {
            return error(value.error(), field.column);
        }
        v.at(k) = *value;
    }
    // More fields: the extra text starts at the ',' before the next field.
    if (fields.size() > kinds.size() + 1) {
        return error(ParseErrc::TrailingCharacters,
                     fields[kinds.size() + 1].column - 1);
    }

    switch (type.front()) {
        case 'N':
            return SubmitLimit{.command_sequence = CommandSequence{v[0].u},
                               .order_id = OrderId{v[1].u},
                               .side = v[2].side,
                               .limit_price = Price{v[3].i},
                               .quantity = Quantity{v[4].u},
                               .tif = v[5].tif};
        case 'C':
            return Cancel{.command_sequence = CommandSequence{v[0].u},
                          .order_id = OrderId{v[1].u}};
        case 'D':
            return Reduce{.command_sequence = CommandSequence{v[0].u},
                          .order_id = OrderId{v[1].u},
                          .new_total_quantity = Quantity{v[2].u}};
        case 'R':
            return Replace{.command_sequence = CommandSequence{v[0].u},
                           .old_order_id = OrderId{v[1].u},
                           .new_order_id = OrderId{v[2].u},
                           .new_price = Price{v[3].i},
                           .new_total_quantity = Quantity{v[4].u},
                           .tif = v[5].tif};
        default:
            return Uncross{.command_sequence = CommandSequence{v[0].u},
                           .reference_price = Price{v[1].i}};
    }
}

}  // namespace venue_core::testing
