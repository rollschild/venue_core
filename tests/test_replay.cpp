// Tests for replay_log (docs/DESIGN.md §3, docs/ARCHITECTURE.md F5).
// R1: the same log gives the same result. R2: replay against the oracle.
// R3: golden digests. R4: parse errors. R5: edges. R8: the texts (D8).
// R6 and R7 run venue_tools in new processes (cli_test.cmake).
#include <catch2/catch_message.hpp>
#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>
#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <utility>
#include <vector>
#include <venue_core/canonical.hpp>
#include <venue_core/messages.hpp>
#include <venue_core/parser.hpp>
#include <venue_core/replay.hpp>
#include <venue_core/types.hpp>

#include "command_stream.hpp"
#include "oracle.hpp"

using namespace venue_core;
using venue_core::testing::CommandStream;
using venue_core::testing::Oracle;

namespace {

constexpr std::uint64_t seeds = 10;
constexpr std::size_t commands_per_seed = 2000;

// The first count commands of the seeded stream (CommandStream).
struct Stream {
    std::uint64_t seed{0};
    std::size_t count{0};
};

// The log of the stream, one line for each command.
std::string make_log(Stream stream_spec) {
    CommandStream stream{stream_spec.seed};
    std::string log;
    for (std::size_t i = 0; i < stream_spec.count; ++i) {
        format_command(log, stream.next());
        log += '\n';
    }
    return log;
}

// What replay must give. The oracle gets the same commands as values, thus
// this path has no text input, no parser and no for_each_line.
struct Expected {
    ReplayResult result;
    ReplayTexts texts;
};

Expected run_oracle(const VenueConfig& config, Stream stream_spec) {
    const auto [seed, count] = stream_spec;
    Oracle oracle{config};
    CommandStream stream{seed};
    Expected out;
    std::string text;
    std::uint64_t hash = fnv_offset_basis;
    for (std::size_t i = 0; i < count; ++i) {
        const ProcessResult result = oracle.process(stream.next());
        text.clear();
        for (const VenueEventEnvelope& e : result.events) {
            append_event(text, e);
        }
        hash = fnv1a64(text, hash);
        out.texts.events += text;
        out.result.events += result.events.size();
    }
    oracle.canonical_state(out.texts.state);
    out.result.commands = count;
    out.result.event_digest = hash;
    out.result.state_digest = fnv1a64(out.texts.state);
    return out;
}

void check_same(const ReplayResult& actual, const ReplayResult& expected) {
    CHECK(actual.commands == expected.commands);
    CHECK(actual.events == expected.events);
    CHECK(actual.event_digest == expected.event_digest);
    CHECK(actual.state_digest == expected.state_digest);
}

// The four configurations of the S3 differential test.
std::pair<const char*, VenueConfig> any_config() {
    return GENERATE(
        std::pair{"continuous, session_unique", VenueConfig{}},
        std::pair{"continuous, strictly_increasing",
                  VenueConfig{.id_policy = IdPolicy::StrictlyIncreasing}},
        std::pair{"pre-open, session_unique",
                  VenueConfig{.start_in_auction = true}},
        std::pair{"pre-open, strictly_increasing",
                  VenueConfig{.id_policy = IdPolicy::StrictlyIncreasing,
                              .start_in_auction = true}});
}

// A log written by hand from the golden trace "a reject still uses its
// command sequence" (test_golden.cpp), with its texts from SPEC §8.2, §8.3.
constexpr std::string_view hand_log =
    "N,1,3,B,100,5,GTC\n"
    "N,7,3,B,100,5,GTC\n"
    "C,7,3\n"
    "C,8,3\n"
    "N,8,4,B,100,5,GTC\n";

constexpr std::string_view hand_events =
    "#1 PRV ACCEPT id=3 side=B px=100 qty=5 tif=GTC\n"
    "#2 PUB ADD id=3 side=B px=100 qty=5\n"
    "#3 PRV REJECT cmd=7 id=3 reason=duplicate_order_id\n"
    "#4 PRV CXL_REJECT cmd=7 id=3 reason=non_monotonic_command_sequence\n"
    "#5 PRV CANCELED id=3 qty=5 reason=user\n"
    "#6 PUB DELETE id=3\n"
    "#7 PRV REJECT cmd=8 id=4 reason=non_monotonic_command_sequence\n";

constexpr std::string_view hand_state =
    "venue_core.state v1\n"
    "seq cmd=8 prio=2 event=8 match=1 phase=C\n";

constexpr std::string_view good_line = "N,1,1,B,100,5,GTC";

// One row of R4: a log, and the line that must stop it.
struct ErrorRow {
    const char* label;
    std::string log;
    std::size_t line_number;
    std::string_view bad_line;  // its error comes from parse_command
    ParseErrc code;             // written by hand, to check the row
};

std::vector<ErrorRow> error_rows() {
    const std::string good{good_line};
    return {
        {.label = "the first line",
         .log = "BOGUS\n" + good + "\n",
         .line_number = 1,
         .bad_line = "BOGUS",
         .code = ParseErrc::UnknownType},
        {.label = "a middle line",
         .log = good + "\n" + good + "\nN,3,x,B,100,5,GTC\n" + good + "\n",
         .line_number = 3,
         .bad_line = "N,3,x,B,100,5,GTC",
         .code = ParseErrc::BadInteger},
        {.label = "the last line, with its newline",
         .log = good + "\nC,2\n",
         .line_number = 2,
         .bad_line = "C,2",
         .code = ParseErrc::MissingField},
        {.label = "the last line, without a newline",
         .log = good + "\nC,2",
         .line_number = 2,
         .bad_line = "C,2",
         .code = ParseErrc::MissingField},
        {.label = "an empty line",
         .log = good + "\n\n" + good + "\n",
         .line_number = 2,
         .bad_line = "",
         .code = ParseErrc::EmptyLine},
        {.label = "a newline only",
         .log = "\n",
         .line_number = 1,
         .bad_line = "",
         .code = ParseErrc::EmptyLine},
        {.label = "two carriage returns before the newline (D11)",
         .log = good + "\r\r\n",
         .line_number = 1,
         .bad_line = "N,1,1,B,100,5,GTC\r\r",
         .code = ParseErrc::BadTif},
        {.label = "two bad lines: the first one stops replay",
         .log = good + "\nBOGUS\nN,3,x\n",
         .line_number = 2,
         .bad_line = "BOGUS",
         .code = ParseErrc::UnknownType},
    };
}

void check_error_row(const ErrorRow& row) {
    INFO(row.label);
    const auto result = replay_log(row.log);
    REQUIRE_FALSE(result.has_value());
    const auto expected = parse_command(row.bad_line);
    REQUIRE_FALSE(expected.has_value());
    CHECK(expected.error().code == row.code);
    CHECK(result.error().line_number == row.line_number);
    CHECK(result.error().error == expected.error());
}

// R8: one log. The texts do not change the result. The digests are the
// hashes of the texts, and the texts are the texts of the oracle.
void check_texts(const VenueConfig& config, Stream stream_spec) {
    INFO("seed " << stream_spec.seed);
    const std::string log = make_log(stream_spec);
    ReplayTexts texts;
    const auto with_texts = replay_log(log, config, &texts);
    const auto without_texts = replay_log(log, config);
    REQUIRE(with_texts.has_value());
    REQUIRE(without_texts.has_value());
    check_same(*with_texts, *without_texts);
    CHECK(fnv1a64(texts.events) == with_texts->event_digest);
    CHECK(fnv1a64(texts.state) == with_texts->state_digest);
    const Expected expected = run_oracle(config, stream_spec);
    // Compare with == on the bools: a failure does not print the texts.
    const bool same_events = texts.events == expected.texts.events;
    const bool same_state = texts.state == expected.texts.state;
    CHECK(same_events);
    CHECK(same_state);
}

}  // namespace

// ---- R1: the same log gives the same result. The third run reads a copy
// of the log at a different address.

TEST_CASE("replay: the same log gives the same result twice", "[replay]") {
    const auto [name, config] = any_config();
    INFO(name);
    for (std::uint64_t seed = 1; seed <= seeds; ++seed) {
        INFO("seed " << seed);
        const std::string log =
            make_log({.seed = seed, .count = commands_per_seed});
        // A copy of the log at a different address.
        const std::string copy{log.begin(), log.end()};
        const auto first = replay_log(log, config);
        const auto second = replay_log(log, config);
        const auto third = replay_log(copy, config);
        REQUIRE(first.has_value());
        REQUIRE(second.has_value());
        REQUIRE(third.has_value());
        check_same(*second, *first);
        check_same(*third, *first);
    }
}

// ---- R2: replay against the oracle. Both digests and both counts.

TEST_CASE("replay: the digests and the counts agree with the oracle",
          "[replay]") {
    const auto [name, config] = any_config();
    INFO(name);
    for (std::uint64_t seed = 1; seed <= seeds; ++seed) {
        INFO("seed " << seed);
        const auto result = replay_log(
            make_log({.seed = seed, .count = commands_per_seed}), config);
        REQUIRE(result.has_value());
        check_same(*result, run_oracle(config, {.seed = seed,
                                                .count = commands_per_seed})
                                .result);
    }
}

// ---- R3: golden digests.

TEST_CASE("replay: an empty log gives the digests of a new venue", "[replay]") {
    const auto continuous = replay_log("");
    REQUIRE(continuous.has_value());
    CHECK(continuous->commands == 0);
    CHECK(continuous->events == 0);
    CHECK(continuous->event_digest == 0xcbf29ce484222325ULL);  // SPEC §8.4
    CHECK(continuous->state_digest ==
          fnv1a64("venue_core.state v1\n"
                  "seq cmd=0 prio=1 event=1 match=1 phase=C\n"));

    const auto pre_open = replay_log("", VenueConfig{.start_in_auction = true});
    REQUIRE(pre_open.has_value());
    CHECK(pre_open->state_digest ==
          fnv1a64("venue_core.state v1\n"
                  "seq cmd=0 prio=1 event=1 match=1 phase=P\n"));
}

TEST_CASE("replay: a hand-written log gives the digests of its texts",
          "[replay]") {
    const auto result = replay_log(hand_log);
    REQUIRE(result.has_value());
    CHECK(result->commands == 5);
    CHECK(result->events == 7);
    CHECK(result->event_digest == fnv1a64(hand_events));
    CHECK(result->state_digest == fnv1a64(hand_state));
}

// The digests of `venue_tools gen 42 10000`. The oracle gives the same
// values, thus the pin is correct now. Later, it shows each change of
// behavior, also a change that the oracle has too. cli_test.cmake uses the
// same values.
TEST_CASE("replay: gen 42 10000 gives the pinned digests", "[replay]") {
    const auto result = replay_log(make_log({.seed = 42, .count = 10'000}));
    REQUIRE(result.has_value());
    check_same(*result,
               run_oracle(VenueConfig{}, {.seed = 42, .count = 10'000}).result);
    CHECK(result->commands == 10'000);
    CHECK(result->events == 30'325);
    CHECK(result->event_digest == 0x99f3b4b97d08a68aULL);
    CHECK(result->state_digest == 0x6757c3532a59827fULL);
}

// ---- R4: a parse error stops replay at its line (DESIGN.md §3.5).

TEST_CASE("replay: a parse error gives its line, column and code", "[replay]") {
    for (const ErrorRow& row : error_rows()) {
        check_error_row(row);
    }
}

// ---- R5: edges.

TEST_CASE("replay: a log without its last newline gives the same result",
          "[replay]") {
    std::string log = make_log({.seed = 7, .count = commands_per_seed});
    const auto with_newline = replay_log(log);
    log.pop_back();
    const auto without_newline = replay_log(log);
    REQUIRE(with_newline.has_value());
    REQUIRE(without_newline.has_value());
    check_same(*without_newline, *with_newline);
}

// D11: a "\r\n" log is the same log. Same pinned digests as "\n".
TEST_CASE("replay: a CRLF log gives the pinned digests", "[replay]") {
    std::string crlf;
    for (const char c : make_log({.seed = 42, .count = 10'000})) {
        if (c == '\n') {
            crlf += '\r';
        }
        crlf += c;
    }
    const auto result = replay_log(crlf);
    REQUIRE(result.has_value());
    CHECK(result->commands == 10'000);
    CHECK(result->events == 30'325);
    CHECK(result->event_digest == 0x99f3b4b97d08a68aULL);
    CHECK(result->state_digest == 0x6757c3532a59827fULL);
}

// ---- R8: the texts (D8). The digests are the hashes of the texts, and the
// texts are the oracle's texts.

TEST_CASE("replay: the texts are the texts that the digests cover",
          "[replay][texts]") {
    const auto [name, config] = any_config();
    INFO(name);
    for (std::uint64_t seed = 1; seed <= 3; ++seed) {
        check_texts(config, {.seed = seed, .count = commands_per_seed});
    }
}

TEST_CASE("replay: a hand-written log gives its hand-written texts",
          "[replay][texts]") {
    ReplayTexts texts;
    REQUIRE(replay_log(hand_log, VenueConfig{}, &texts).has_value());
    CHECK(texts.events == hand_events);
    CHECK(texts.state == hand_state);
}

TEST_CASE("replay: the texts are appended to", "[replay][texts]") {
    ReplayTexts texts{.events = "x\n", .state = "y\n"};
    REQUIRE(replay_log(hand_log, VenueConfig{}, &texts).has_value());
    CHECK(texts.events == "x\n" + std::string{hand_events});
    CHECK(texts.state == "y\n" + std::string{hand_state});
}

TEST_CASE("replay: after a parse error the texts have the lines before it",
          "[replay][texts]") {
    // Lines 1 to 4 of the hand log, then a bad line 5.
    const std::string_view first_four = hand_log.substr(0, hand_log.rfind('N'));
    const std::string log = std::string{first_four} + "BOGUS\n";
    ReplayTexts texts;
    const auto result = replay_log(log, VenueConfig{}, &texts);
    REQUIRE_FALSE(result.has_value());
    CHECK(result.error().line_number == 5);
    CHECK(texts.events == hand_events.substr(0, hand_events.rfind('#')));
    CHECK(texts.state.empty());
}
