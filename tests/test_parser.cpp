// Tests for the command line parser (docs/SPEC.md §8.1, docs/DESIGN.md §3.6).
// T1: the SPEC table, written by hand. T2: property 1, parse(format(c)) == c.
// T3: property 2, format(parse(line)) == line. T4: the differential test with
// the model parser. T5: the contract: noexcept, no allocation, hostile bytes.
#include <catch2/catch_message.hpp>
#include <catch2/catch_test_macros.hpp>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <expected>
#include <limits>
#include <map>
#include <new>
#include <string>
#include <string_view>
#include <vector>
#include <venue_core/messages.hpp>
#include <venue_core/parser.hpp>
#include <venue_core/types.hpp>

#include "line_gen.hpp"
#include "parser_model.hpp"

// ---- Allocation counter (T5). It replaces the global operator new of the
// test binary. It counts only while a test sets g_count_allocations.

namespace {
// NOLINTBEGIN(cppcoreguidelines-avoid-non-const-global-variables): the
// replaced operator new must reach the counter.
bool g_count_allocations = false;
std::size_t g_allocations = 0;
// NOLINTEND(cppcoreguidelines-avoid-non-const-global-variables)
}  // namespace

void* operator new(std::size_t size) {
    if (g_count_allocations) {
        ++g_allocations;
    }
    // A replaced operator new cannot use new. Thus it uses malloc.
    // misc-const-correctness: operator new must give a void *, not a
    // const void *. The check does not see this.
    // NOLINTBEGIN(cppcoreguidelines-no-malloc,cppcoreguidelines-owning-memory,misc-const-correctness)
    if (void* const p = std::malloc(size == 0 ? 1 : size); p != nullptr) {
        return p;
    }
    throw std::bad_alloc{};
}
void operator delete(void* p) noexcept { std::free(p); }
void operator delete(void* p, std::size_t /*size*/) noexcept { std::free(p); }
// NOLINTEND(cppcoreguidelines-no-malloc,cppcoreguidelines-owning-memory,misc-const-correctness)

using namespace venue_core;
using venue_core::testing::gen_command;
using venue_core::testing::gen_line;
using venue_core::testing::model_parse;
using venue_core::testing::Rng;

namespace {

using Result = std::expected<VenueCommand, ParseError>;

constexpr auto u64_max = std::numeric_limits<std::uint64_t>::max();
constexpr auto i64_min = std::numeric_limits<std::int64_t>::min();
constexpr auto i64_max = std::numeric_limits<std::int64_t>::max();

// The number of random cases in each of T2, T3 and T4.
constexpr int random_runs = 200'000;

Result ok(VenueCommand command) { return command; }
Result err(ParseErrc code, std::uint32_t column) {
    return std::unexpected(ParseError{.code = code, .column = column});
}

SubmitLimit submit(std::uint64_t seq, std::uint64_t id, Side side,
                   std::int64_t price, std::uint64_t qty, TimeInForce tif) {
    return SubmitLimit{.command_sequence = CommandSequence{seq},
                       .order_id = OrderId{id},
                       .side = side,
                       .limit_price = Price{price},
                       .quantity = Quantity{qty},
                       .tif = tif};
}
Cancel cancel(std::uint64_t seq, std::uint64_t id) {
    return Cancel{.command_sequence = CommandSequence{seq},
                  .order_id = OrderId{id}};
}
Reduce reduce(std::uint64_t seq, std::uint64_t id, std::uint64_t qty) {
    return Reduce{.command_sequence = CommandSequence{seq},
                  .order_id = OrderId{id},
                  .new_total_quantity = Quantity{qty}};
}
Replace replace(std::uint64_t seq, std::uint64_t old_id, std::uint64_t new_id,
                std::int64_t price, std::uint64_t qty, TimeInForce tif) {
    return Replace{.command_sequence = CommandSequence{seq},
                   .old_order_id = OrderId{old_id},
                   .new_order_id = OrderId{new_id},
                   .new_price = Price{price},
                   .new_total_quantity = Quantity{qty},
                   .tif = tif};
}
Uncross uncross(std::uint64_t seq, std::int64_t price) {
    return Uncross{.command_sequence = CommandSequence{seq},
                   .reference_price = Price{price}};
}

// The line in a form that a log can show. A byte that is not printable
// becomes \xHH.
std::string printable(std::string_view line) {
    std::string out;
    for (const char c : line) {
        const auto byte = static_cast<unsigned char>(c);
        if (byte >= 0x20 && byte < 0x7f) {
            out += c;
            continue;
        }
        constexpr std::string_view hex = "0123456789ABCDEF";
        out += "\\x";
        out += hex[byte / 16];
        out += hex[byte % 16];
    }
    return out;
}

// A short text for a result: the line of a command, or "code@column".
std::string describe(const Result& result) {
    if (!result) {
        return std::string{to_string(result.error().code)} + "@" +
               std::to_string(result.error().column);
    }
    std::string line;
    format_command(line, *result);
    return line;
}

struct Row {
    std::string_view line;
    Result expected;
};

// SPEC §8.1, written by hand. Columns are byte offsets from 0.
std::vector<Row> spec_table() {
    using namespace std::string_view_literals;
    using enum ParseErrc;
    constexpr auto B = Side::Buy;
    constexpr auto S = Side::Sell;
    constexpr auto GTC = TimeInForce::Gtc;
    constexpr auto IOC = TimeInForce::Ioc;
    return {
        // Valid lines: each field goes to the correct member.
        {"N,7,42,B,10100,25,GTC", ok(submit(7, 42, B, 10100, 25, GTC))},
        {"N,0,0,S,-5,0,IOC", ok(submit(0, 0, S, -5, 0, IOC))},
        {"N,1,5,B,0,0,GTC", ok(submit(1, 5, B, 0, 0, GTC))},
        {"C,8,42", ok(cancel(8, 42))},
        {"C,0,0", ok(cancel(0, 0))},
        {"C,18446744073709551615,18446744073709551615",
         ok(cancel(u64_max, u64_max))},
        {"D,9,42,10", ok(reduce(9, 42, 10))},
        {"R,10,42,43,10101,30,IOC", ok(replace(10, 42, 43, 10101, 30, IOC))},
        {"R,1,2,3,-9223372036854775808,4,GTC",
         ok(replace(1, 2, 3, i64_min, 4, GTC))},
        {"U,11,10100", ok(uncross(11, 10100))},
        {"U,1,-1", ok(uncross(1, -1))},
        {"U,1,-9223372036854775808", ok(uncross(1, i64_min))},
        {"U,1,9223372036854775807", ok(uncross(1, i64_max))},

        // empty_line
        {"", err(EmptyLine, 0)},

        // unknown_type: always column 0
        {"X", err(UnknownType, 0)},
        {"X,1", err(UnknownType, 0)},
        {"n,1,2", err(UnknownType, 0)},
        {"NC,1,2", err(UnknownType, 0)},
        {",1,2", err(UnknownType, 0)},
        {" N,1", err(UnknownType, 0)},

        // missing_field: the column is the line length
        {"N", err(MissingField, 1)},
        {"C", err(MissingField, 1)},
        {"C,1", err(MissingField, 3)},
        {"D,1,2", err(MissingField, 5)},
        {"U,1", err(MissingField, 3)},
        {"N,7,1", err(MissingField, 5)},
        {"N,7,1,B,1,1", err(MissingField, 11)},
        {"R,1,2,3,4,5", err(MissingField, 11)},

        // An empty field exists. It is not missing.
        {"N,", err(BadInteger, 2)},
        {"C,,", err(BadInteger, 2)},
        {"C,1,", err(BadInteger, 4)},
        {"N,7,1,,1,1,GTC", err(BadSide, 6)},
        {"N,7,1,B,,1,GTC", err(BadInteger, 8)},
        {"N,7,1,B,1,1,", err(BadTif, 12)},

        // bad_integer: not decimal
        {"C,x5,1", err(BadInteger, 2)},
        {"C,5x,1", err(BadInteger, 2)},
        {"C,+5,1", err(BadInteger, 2)},
        {"C,-5,1", err(BadInteger, 2)},
        {"C, 5,1", err(BadInteger, 2)},
        {"C,5 ,1", err(BadInteger, 2)},
        {"U,1,-", err(BadInteger, 4)},
        {"U,1,--5", err(BadInteger, 4)},
        {"U,1,+5", err(BadInteger, 4)},

        // bad_integer: D3, one spelling for each value
        {"C,007,1", err(BadInteger, 2)},
        {"C,00,1", err(BadInteger, 2)},
        {"U,1,-0", err(BadInteger, 4)},
        {"U,1,-007", err(BadInteger, 4)},
        {"N,7,1,B,-0,1,GTC", err(BadInteger, 8)},
        {"N,7,1,B,1,-1,GTC", err(BadInteger, 10)},

        // integer_out_of_range
        {"C,18446744073709551616,1", err(IntegerOutOfRange, 2)},
        {"C,99999999999999999999999999,1", err(IntegerOutOfRange, 2)},
        {"U,1,9223372036854775808", err(IntegerOutOfRange, 4)},
        {"U,1,-9223372036854775809", err(IntegerOutOfRange, 4)},

        // D4: the spelling comes before the value
        {"C,99999999999999999999x,1", err(BadInteger, 2)},
        {"C,099999999999999999999,1", err(BadInteger, 2)},

        // bad_side
        {"N,7,1,X,1,1,GTC", err(BadSide, 6)},
        {"N,7,1,b,1,1,GTC", err(BadSide, 6)},
        {"N,7,1,BB,1,1,GTC", err(BadSide, 6)},
        {"N,7,1,BUY,1,1,GTC", err(BadSide, 6)},

        // bad_tif
        {"N,7,1,B,1,1,FOK", err(BadTif, 12)},
        {"N,7,1,B,1,1,gtc", err(BadTif, 12)},
        {"N,7,1,B,1,1,GTCX", err(BadTif, 12)},
        {"N,7,1,B,1,1,GT", err(BadTif, 12)},
        {"R,1,2,3,4,5,DAY", err(BadTif, 12)},

        // trailing_characters: the column of the ',' after the last field
        {"C,1,5,9", err(TrailingCharacters, 5)},
        {"C,1,5,", err(TrailingCharacters, 5)},
        {"C,1,5,,,", err(TrailingCharacters, 5)},
        {"U,1,2,3", err(TrailingCharacters, 5)},
        {"D,1,2,3,4", err(TrailingCharacters, 7)},
        {"N,7,1,B,1,1,GTC,X", err(TrailingCharacters, 15)},

        // The first error from left to right wins.
        {"N,x", err(BadInteger, 2)},
        {"C,x,y", err(BadInteger, 2)},
        {"C,1,5x,9", err(BadInteger, 4)},
        {"N,7,1,X,1,1,FOK", err(BadSide, 6)},
        {"NX,1,2,3", err(UnknownType, 0)},

        // Bytes that the protocol does not use
        {"C,1\0,2"sv, err(BadInteger, 2)},
        {"C,\xff,1"sv, err(BadInteger, 2)},
        {"\xff,1"sv, err(UnknownType, 0)},
        {"N\0,1"sv, err(UnknownType, 0)},
        // Line ends (D11): one '\r' at the end comes off. Each other '\r'
        // is a usual byte. A bare '\r' is an empty line (F38).
        {"C,1,2\r", ok(Cancel{.command_sequence = CommandSequence{1},
                              .order_id = OrderId{2}})},
        {"\r", err(EmptyLine, 0)},
        {"C,1,2\r\r", err(BadInteger, 4)},
        {"C,1\r,2", err(BadInteger, 2)},
        {"C,1\r", err(MissingField, 3)},
        {"\r\r", err(UnknownType, 0)},
        {"\rC,1,2", err(UnknownType, 0)},
        {"N,7,1,B,100,5,GTC\r",
         ok(SubmitLimit{.command_sequence = CommandSequence{7},
                        .order_id = OrderId{1},
                        .side = Side::Buy,
                        .limit_price = Price{100},
                        .quantity = Quantity{5},
                        .tif = TimeInForce::Gtc})},
        {"N,7,1,B,100,5,GTC,\r", err(TrailingCharacters, 17)},
    };
}

// T1 ---------------------------------------------------------------------

TEST_CASE("parse_command: the SPEC 8.1 table", "[parser]") {
    for (const Row& row : spec_table()) {
        INFO("line: \"" << printable(row.line) << "\"");
        const Result actual = parse_command(row.line);
        CHECK(describe(actual) == describe(row.expected));
        CHECK(actual == row.expected);
    }
}

TEST_CASE("parse_command: the model parser agrees with the SPEC 8.1 table",
          "[parser][model]") {
    // T4 trusts the model. This test is the reason.
    for (const Row& row : spec_table()) {
        INFO("line: \"" << printable(row.line) << "\"");
        const Result actual = model_parse(row.line);
        CHECK(describe(actual) == describe(row.expected));
        CHECK(actual == row.expected);
    }
}

TEST_CASE("to_string gives the SPEC 8.1 error names", "[parser]") {
    CHECK(to_string(ParseErrc::EmptyLine) == "empty_line");
    CHECK(to_string(ParseErrc::UnknownType) == "unknown_type");
    CHECK(to_string(ParseErrc::MissingField) == "missing_field");
    CHECK(to_string(ParseErrc::BadInteger) == "bad_integer");
    CHECK(to_string(ParseErrc::IntegerOutOfRange) == "integer_out_of_range");
    CHECK(to_string(ParseErrc::BadSide) == "bad_side");
    CHECK(to_string(ParseErrc::BadTif) == "bad_tif");
    CHECK(to_string(ParseErrc::TrailingCharacters) == "trailing_characters");
}

// T2 ---------------------------------------------------------------------

TEST_CASE("parse_command: property 1, parse(format(c)) == c",
          "[parser][property]") {
    constexpr std::uint64_t seed = 1;
    Rng rng{seed};
    std::string line;
    for (int run = 0; run < random_runs; ++run) {
        const VenueCommand command = gen_command(rng);
        line.clear();
        format_command(line, command);
        const Result parsed = parse_command(line);
        if (parsed != ok(command)) {
            INFO("seed " << seed << ", run " << run << ", line: \""
                         << printable(line) << "\"");
            CHECK(describe(parsed) == line);
            CHECK(parsed == ok(command));
            return;  // The first failure is sufficient.
        }
    }
    SUCCEED("all " << random_runs << " commands");
}

// T3 ---------------------------------------------------------------------

TEST_CASE("parse_command: property 2, format(parse(line)) == line",
          "[parser][property]") {
    // D11: the line without its last '\r'.
    constexpr std::uint64_t seed = 2;
    Rng rng{seed};
    std::string again;
    int accepted = 0;
    for (int run = 0; run < random_runs; ++run) {
        const std::string line = gen_line(rng);
        const Result parsed = parse_command(line);
        if (!parsed) {
            continue;
        }
        ++accepted;
        again.clear();
        format_command(again, *parsed);
        std::string_view expected{line};
        if (expected.ends_with('\r')) {
            expected.remove_suffix(1);
        }
        if (again != expected) {
            INFO("seed " << seed << ", run " << run << ", line: \""
                         << printable(line) << "\"");
            CHECK(printable(again) == printable(line));
            return;
        }
    }
    INFO("accepted lines: " << accepted);
    // About one line in three is valid. A low count means a weak generator.
    CHECK(accepted > random_runs / 10);
}

// The generator must reach each outcome at least 100 times. Else the
// differential test is weak.
void check_outcomes(std::map<std::string, int>& outcomes) {
    for (const std::string_view name :
         {"ok", "ok with \\r", "empty_line", "unknown_type", "missing_field",
          "bad_integer", "integer_out_of_range", "bad_side", "bad_tif",
          "trailing_characters"}) {
        INFO("outcome " << name << ": " << outcomes[std::string{name}]);
        CHECK(outcomes[std::string{name}] >= 100);
    }
}

// T4 ---------------------------------------------------------------------

TEST_CASE("parse_command: differential test with the model parser",
          "[parser][differential]") {
    constexpr std::uint64_t seed = 3;
    Rng rng{seed};
    std::map<std::string, int> outcomes;
    for (int run = 0; run < random_runs; ++run) {
        const std::string line = gen_line(rng);
        const Result actual = parse_command(line);
        const Result expected = model_parse(line);
        if (actual != expected) {
            INFO("seed " << seed << ", run " << run << ", line: \""
                         << printable(line) << "\"");
            CHECK(describe(actual) == describe(expected));
            CHECK(actual == expected);
            return;
        }
        ++outcomes[actual ? "ok" : std::string{to_string(actual.error().code)}];
        if (actual && line.ends_with('\r')) {
            ++outcomes["ok with \\r"];
        }
    }
    check_outcomes(outcomes);
}

// T5 ---------------------------------------------------------------------

static_assert(noexcept(parse_command(std::string_view{})));

TEST_CASE("parse_command: no allocation", "[parser][contract]") {
    // Make all the lines first: only parse_command runs in the count.
    std::vector<std::string> lines;
    for (const Row& row : spec_table()) {
        lines.emplace_back(row.line);
    }
    Rng rng{4};
    for (int run = 0; run < 1000; ++run) {
        lines.push_back(gen_line(rng));
    }

    std::size_t accepted = 0;
    g_allocations = 0;
    g_count_allocations = true;
    for (const std::string& line : lines) {
        accepted += parse_command(line).has_value() ? 1U : 0U;
    }
    g_count_allocations = false;

    INFO("lines: " << lines.size() << ", accepted: " << accepted);
    CHECK(g_allocations == 0);
}

TEST_CASE("parse_command: very long lines", "[parser][contract]") {
    const std::string commas = "C,1,2" + std::string(10'000, ',');
    const std::string digits = "C," + std::string(10'000, '9') + ",1";
    const std::string zeros = "C," + std::string(10'000, '0') + ",1";
    const std::string type = std::string(10'000, 'N');

    CHECK(parse_command(commas) == err(ParseErrc::TrailingCharacters, 5));
    CHECK(parse_command(digits) == err(ParseErrc::IntegerOutOfRange, 2));
    CHECK(parse_command(zeros) == err(ParseErrc::BadInteger, 2));
    CHECK(parse_command(type) == err(ParseErrc::UnknownType, 0));
    for (const std::string& line : {commas, digits, zeros, type}) {
        CHECK(parse_command(line) == model_parse(line));
    }
}

}  // namespace
