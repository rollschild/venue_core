// Tests for the state text (docs/SPEC.md §8.3). S1: the empty venue.
// S2 is in test_golden.cpp: texts written by hand from the golden traces.
// S3: the differential test, the oracle against the engine after each
// command, with the ledger and the feed book. S4: the append contract. S5: the
// text has no ID state.
#include <algorithm>
#include <catch2/catch_message.hpp>
#include <catch2/catch_template_test_macros.hpp>
#include <catch2/catch_test_macros.hpp>
#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <variant>
#include <venue_core/canonical.hpp>
#include <venue_core/engine.hpp>
#include <venue_core/messages.hpp>
#include <venue_core/parser.hpp>
#include <venue_core/types.hpp>

#include "command_stream.hpp"
#include "golden_support.hpp"
#include "oracle.hpp"
#include "stream_check.hpp"

using namespace venue_core;
using venue_core::testing::CommandStream;
using venue_core::testing::Oracle;
using venue_core::testing::StreamCheck;

namespace {

template <class Venue>
std::string state_of(const Venue& venue) {
    std::string text;
    venue.canonical_state(text);
    return text;
}

// The first line where two texts are not equal, for a failure message.
std::string first_difference(std::string_view a, std::string_view b) {
    const auto [ia, ib] = std::ranges::mismatch(a, b);
    const auto at = static_cast<std::size_t>(ia - a.begin());
    const std::size_t start = a.rfind('\n', at == 0 ? 0 : at - 1);
    const std::size_t from = start == std::string_view::npos ? 0 : start + 1;
    const auto line = [from](std::string_view text) {
        return std::string{text.substr(from, text.find('\n', from) - from)};
    };
    static_cast<void>(ib);
    return "oracle: \"" + line(a) + "\", engine: \"" + line(b) + "\"";
}

// What the random commands did, so that the test can show that it tested
// the paths that change the book.
struct Coverage {
    std::size_t commands{0};
    std::size_t executions{0};  // OrderExecuted events, 2 for each fill
    std::size_t reduces{0};
    std::size_t replaces{0};
    std::size_t cancels{0};
    std::size_t rejects{0};
    std::size_t states_with_orders{0};

    void count(const ProcessResult& result) {
        ++commands;
        for (const VenueEventEnvelope& e : result.events) {
            executions += is<OrderExecuted>(e);
            reduces += is<OrderReduced>(e);
            replaces += is<OrderReplaced>(e);
            cancels += is<OrderCanceled>(e);
        }
        rejects += static_cast<std::size_t>(result.disposition ==
                                            Disposition::Rejected);
    }

    template <class Event>
    static std::size_t is(const VenueEventEnvelope& e) {
        return std::holds_alternative<Event>(e.payload) ? 1U : 0U;
    }
};

constexpr int seeds = 30;
constexpr int commands_per_seed = 500;

// The event digest of one venue, as replay makes it: the event lines of one
// command, then the hash continues over them.
struct EventDigest {
    std::string lines;
    std::uint64_t hash{fnv_offset_basis};

    void add(const ProcessResult& result) {
        lines.clear();
        for (const VenueEventEnvelope& e : result.events) {
            append_event(lines, e);
        }
        hash = fnv1a64(lines, hash);
    }
};

// The two venues must give the same disposition, the same events and the
// same state text.
void check_same(const ProcessResult& expected, const ProcessResult& actual,
                const std::string& oracle_state,
                const std::string& engine_state) {
    REQUIRE(actual.disposition == expected.disposition);
    REQUIRE(std::ranges::equal(actual.events, expected.events));
    INFO(first_difference(oracle_state, engine_state));
    REQUIRE(engine_state == oracle_state);
}

// One random run. Check the two venues after each command. At the end, the
// event digests and the state digests must be equal.
void run_differential(const VenueConfig& config, std::uint64_t seed,
                      Coverage& coverage) {
    Oracle oracle{config};
    MapEngine engine{config};
    CommandStream stream{seed};
    EventDigest oracle_digest;
    EventDigest engine_digest;
    StreamCheck contract;
    for (int i = 0; i < commands_per_seed; ++i) {
        const VenueCommand command = stream.next();
        std::string line;
        format_command(line, command);
        INFO("seed " << seed << ", command " << i << ": " << line);

        const ProcessResult expected = oracle.process(command);
        const ProcessResult actual = engine.process(command);
        const std::string engine_state = state_of(engine);
        check_same(expected, actual, state_of(oracle), engine_state);
        // The contract checkers find a bug that the two venues share.
        const std::string fault = contract.add(actual, engine_state);
        INFO("contract: " << fault);
        REQUIRE(fault.empty());
        coverage.count(expected);
        coverage.states_with_orders += engine.live_orders() > 0 ? 1U : 0U;
        oracle_digest.add(expected);
        engine_digest.add(actual);
    }
    REQUIRE(engine_digest.hash == oracle_digest.hash);
    REQUIRE(fnv1a64(state_of(engine)) == fnv1a64(state_of(oracle)));
}

void check_at_least(std::string_view what, std::size_t count,
                    std::size_t minimum) {
    INFO(what << ": " << count << ", minimum " << minimum);
    CHECK(count >= minimum);
}

// The minimums are about half of the counts of the first run (2026-12-20,
// 30 seeds). In pre-open, nothing trades (SPEC §6.2).
void check_coverage(const Coverage& c, bool continuous) {
    INFO("commands " << c.commands << ", executions " << c.executions
                     << ", reduces " << c.reduces << ", replaces " << c.replaces
                     << ", cancels " << c.cancels << ", rejects " << c.rejects
                     << ", states with orders " << c.states_with_orders);
    if (continuous) {
        check_at_least("executions", c.executions, 5'000);
        check_at_least("reduces", c.reduces, 75);
        check_at_least("replaces", c.replaces, 150);
        check_at_least("cancels", c.cancels, 800);
    } else {
        CHECK(c.executions == 0);
        check_at_least("reduces", c.reduces, 200);
        check_at_least("replaces", c.replaces, 350);
        check_at_least("cancels", c.cancels, 650);
    }
    // Rejects are tested, but most commands must change the book.
    check_at_least("rejects", c.rejects, 1'500);
    check_at_least("accepted commands", c.commands - c.rejects, c.commands / 2);
    check_at_least("states with orders", c.states_with_orders, c.commands / 2);
}

// One test case for each configuration, so that CTest runs them in
// parallel and each one stays far below the timeout.
void run_config(const VenueConfig& config) {
    Coverage coverage;
    for (std::uint64_t seed = 1; seed <= seeds; ++seed) {
        run_differential(config, seed, coverage);
    }
    check_coverage(coverage, !config.start_in_auction);
}

}  // namespace

// ---- S1: the empty venue gives only the two header lines (SPEC §8.3).

TEMPLATE_TEST_CASE("state: an empty venue gives only the header", "[state]",
                   Oracle, MapEngine) {
    CHECK(state_of(TestType{VenueConfig{}}) ==
          "venue_core.state v1\n"
          "seq cmd=0 prio=1 event=1 match=1 phase=C\n");
    CHECK(state_of(TestType{VenueConfig{.start_in_auction = true}}) ==
          "venue_core.state v1\n"
          "seq cmd=0 prio=1 event=1 match=1 phase=P\n");
}

// ---- S3: the differential test. Each configuration: 30 seeds x 500
// commands. The oracle and the engine share only the types, the messages and
// the text functions. Each command also runs the ledger and the feed book.

TEST_CASE(
    "state: engine = oracle in continuous trading with session_unique IDs",
    "[state]") {
    run_config(VenueConfig{});
}

TEST_CASE(
    "state: engine = oracle in continuous trading with strictly_increasing IDs",
    "[state]") {
    run_config(VenueConfig{.id_policy = IdPolicy::StrictlyIncreasing});
}

TEST_CASE("state: engine = oracle in pre-open with session_unique IDs",
          "[state]") {
    run_config(VenueConfig{.start_in_auction = true});
}

TEST_CASE("state: engine = oracle in pre-open with strictly_increasing IDs",
          "[state]") {
    run_config(VenueConfig{.id_policy = IdPolicy::StrictlyIncreasing,
                           .start_in_auction = true});
}

// ---- S4: canonical_state appends. It does not clear the text, and it does
// not change the venue.

TEMPLATE_TEST_CASE("state: the text is appended, and a second call is equal",
                   "[state]", Oracle, MapEngine) {
    TestType venue{VenueConfig{}};
    CommandStream stream{7};
    for (int i = 0; i < 50; ++i) {
        static_cast<void>(venue.process(stream.next()));
    }
    const std::string first = state_of(venue);
    std::string out = "prefix\n";
    venue.canonical_state(out);
    CHECK(out == "prefix\n" + first);
    CHECK(state_of(venue) == first);
}

// ---- S5: the text has no ID state (SPEC §8.3). Two venues with the same
// text can still accept different IDs.

TEMPLATE_TEST_CASE("state: used IDs are not in the text", "[state]", Oracle,
                   MapEngine) {
    using testing::submit;
    // session_unique: venue a used ID 1, venue b used ID 2.
    TestType a{VenueConfig{}};
    TestType b{VenueConfig{}};
    static_cast<void>(a.process(submit(CommandSequence{1}, OrderId{1},
                                       Side::Buy, Price{100}, Quantity{1})));
    static_cast<void>(a.process(Cancel{.command_sequence = CommandSequence{2},
                                       .order_id = OrderId{1}}));
    static_cast<void>(b.process(submit(CommandSequence{1}, OrderId{2},
                                       Side::Buy, Price{100}, Quantity{1})));
    static_cast<void>(b.process(Cancel{.command_sequence = CommandSequence{2},
                                       .order_id = OrderId{2}}));
    REQUIRE(state_of(a) == state_of(b));
    const SubmitLimit again = submit(CommandSequence{3}, OrderId{1}, Side::Buy,
                                     Price{100}, Quantity{1});
    CHECK(a.process(again).disposition == Disposition::Rejected);
    CHECK(b.process(again).disposition == Disposition::Accepted);
}

TEMPLATE_TEST_CASE("state: the highest ID is not in the text", "[state]",
                   Oracle, MapEngine) {
    using testing::submit;
    // strictly_increasing: venue a accepted ID 5, venue b accepted ID 9.
    const VenueConfig config{.id_policy = IdPolicy::StrictlyIncreasing};
    TestType a{config};
    TestType b{config};
    static_cast<void>(a.process(submit(CommandSequence{1}, OrderId{5},
                                       Side::Sell, Price{100}, Quantity{1})));
    static_cast<void>(b.process(submit(CommandSequence{1}, OrderId{9},
                                       Side::Sell, Price{100}, Quantity{1})));
    static_cast<void>(a.process(Cancel{.command_sequence = CommandSequence{2},
                                       .order_id = OrderId{5}}));
    static_cast<void>(b.process(Cancel{.command_sequence = CommandSequence{2},
                                       .order_id = OrderId{9}}));
    REQUIRE(state_of(a) == state_of(b));
    const SubmitLimit seven = submit(CommandSequence{3}, OrderId{7}, Side::Sell,
                                     Price{100}, Quantity{1});
    CHECK(a.process(seven).disposition == Disposition::Accepted);
    CHECK(b.process(seven).disposition == Disposition::Rejected);
}
