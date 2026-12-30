// The fuzz target (docs/DESIGN.md §5). Byte 0 selects the configuration. The
// other bytes are a command log. For each line, the target checks P1 to P4.
// After the last line, it checks P5. A failed property calls abort(), and
// libFuzzer then keeps the input. The target keeps no state between inputs.
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <expected>
#include <span>
#include <string>
#include <string_view>
#include <variant>
#include <venue_core/canonical.hpp>
#include <venue_core/engine.hpp>
#include <venue_core/messages.hpp>
#include <venue_core/parser.hpp>
#include <venue_core/types.hpp>

#include "oracle.hpp"
#include "parser_model.hpp"
#include "stream_check.hpp"

namespace {

using namespace venue_core;

// At most this many lines of one input go to the venues. A long input is slow
// and finds no more than a short one.
constexpr std::size_t max_lines = 256;

// Room for a few live orders only. A new venue then starts in microseconds,
// not in the time to make two 65,536-bucket tables (DESIGN.md §5.2).
constexpr std::size_t fuzz_live_orders = 64;

// Byte 0: bit 0 starts in the auction, bit 1 selects strictly_increasing IDs,
// bit 2 selects a narrow price collar, bit 3 a small maximum quantity. Small
// ranges put the limits near the values that the fuzzer makes.
constexpr std::uint64_t small_max_quantity = 20;
VenueConfig config_of(std::uint8_t byte) {
    VenueConfig config{};
    config.expected_live_orders = fuzz_live_orders;
    config.start_in_auction = (byte & 1U) != 0;
    if ((byte & 2U) != 0) {
        config.id_policy = IdPolicy::StrictlyIncreasing;
    }
    if ((byte & 4U) != 0) {
        config.min_price = Price{95};
        config.max_price = Price{105};
    }
    if ((byte & 8U) != 0) {
        config.max_order_quantity = Quantity{small_max_quantity};
    }
    return config;
}

std::string printable(std::string_view line) {
    std::string out;
    for (const char c : line) {
        const auto byte = static_cast<unsigned char>(c);
        if (byte >= 0x20U && byte < 0x7fU) {
            out += c;
        } else {
            constexpr std::string_view digits{"0123456789abcdef"};
            out += "\\x";
            out += digits[byte / 16U];
            out += digits[byte % 16U];
        }
    }
    return out;
}

// A failed property: its name, the line and what the check saw.
struct Failure {
    std::string_view property;
    std::string_view line;
    std::string detail;
};

// Write the failure to stderr, then stop.
[[noreturn]] void fail(const Failure& failure) {
    std::string message = "fuzz_venue: ";
    message += failure.property;
    message += " failed on line \"";
    message += printable(failure.line);
    message += "\"\n";
    message += failure.detail;
    message += '\n';
    static_cast<void>(std::fwrite(message.data(), 1, message.size(), stderr));
    std::abort();
}

std::string describe(const std::expected<VenueCommand, ParseError>& parsed) {
    if (parsed) {
        std::string out = "ok ";
        format_command(out, *parsed);
        return out;
    }
    std::string out{to_string(parsed.error().code)};
    out += '@';
    append_u64(out, parsed.error().column);
    return out;
}

std::string events_text(const ProcessResult& result) {
    std::string out = result.disposition == Disposition::Accepted
                          ? "accepted\n"
                          : "rejected\n";
    for (const VenueEventEnvelope& e : result.events) {
        append_event(out, e);
    }
    return out;
}

// One input: the two venues, the checkers and the text buffers.
class Run {
   public:
    explicit Run(const VenueConfig& config)
        : oracle_{config},
          engine_{config},
          in_auction_{config.start_in_auction} {}

    // P1 to P4 for one line. Return false after max_lines lines.
    bool line(std::string_view line) {
        if (++lines_ > max_lines) {
            return false;
        }
        const auto parsed = parse_command(line);
        // P1: the product parser and the model parser give the same result.
        if (const auto model = testing::model_parse(line); parsed != model) {
            fail({.property = "P1",
                  .line = line,
                  .detail = "parse_command: " + describe(parsed) +
                            "\nmodel_parse:   " + describe(model)});
        }
        if (!parsed) {
            return true;  // a line that does not parse goes to no venue
        }
        // P2: the formatter gives the line again, without its last '\r'.
        std::string_view expected = line;
        if (expected.ends_with('\r')) {
            expected.remove_suffix(1);
        }
        formatted_.clear();
        format_command(formatted_, *parsed);
        if (formatted_ != expected) {
            fail({.property = "P2",
                  .line = line,
                  .detail = "format_command: " + printable(formatted_)});
        }
        // Until Ph8, the engine stops at an accepted Uncross (fail-stop).
        // In the auction an Uncross can be accepted, so it goes to no venue.
        // Ph8 removes this filter.
        if (in_auction_ && std::holds_alternative<Uncross>(*parsed)) {
            return true;
        }
        // P3: the oracle and the engine give the same events and state.
        const std::string oracle_events = events_text(oracle_.process(*parsed));
        const ProcessResult result = engine_.process(*parsed);
        if (const std::string engine_events = events_text(result);
            engine_events != oracle_events) {
            fail({.property = "P3",
                  .line = line,
                  .detail = "oracle events:\n" + oracle_events +
                            "engine events:\n" + engine_events});
        }
        oracle_state_.clear();
        oracle_.canonical_state(oracle_state_);
        engine_state_.clear();
        engine_.canonical_state(engine_state_);
        if (engine_state_ != oracle_state_) {
            fail({.property = "P3",
                  .line = line,
                  .detail = "oracle state:\n" + oracle_state_ +
                            "engine state:\n" + engine_state_});
        }
        // P4: the contract checkers find no fault.
        if (const std::string fault = check_.add(result, engine_state_);
            !fault.empty()) {
            fail({.property = "P4", .line = line, .detail = fault});
        }
        return true;
    }

    // P5: the engine's own invariants hold after the last line.
    void finish() const {
        if (const std::string audit = engine_.audit(); !audit.empty()) {
            fail({.property = "P5",
                  .line = "(after the last line)",
                  .detail = audit});
        }
    }

   private:
    testing::Oracle oracle_;
    MapEngine engine_;
    testing::StreamCheck check_;
    std::string formatted_;
    std::string oracle_state_;
    std::string engine_state_;
    std::size_t lines_{0};
    bool in_auction_;
};

}  // namespace

extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t* data,
                                      std::size_t size) {
    const std::span<const std::uint8_t> input{data, size};
    if (input.empty()) {
        return 0;
    }
    const std::span<const std::uint8_t> log_bytes = input.subspan(1);
    // The log is text: the same bytes, seen as char.
    // NOLINTNEXTLINE(cppcoreguidelines-pro-type-reinterpret-cast)
    const std::string_view log{reinterpret_cast<const char*>(log_bytes.data()),
                               log_bytes.size()};
    Run run{config_of(input.front())};
    static_cast<void>(for_each_line(
        log, [&run](std::string_view line) { return run.line(line); }));
    run.finish();
    return 0;
}
