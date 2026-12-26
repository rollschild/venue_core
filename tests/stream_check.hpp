// The two contract checkers after each command (docs/DESIGN.md §4): the event
// ledger and the public feed book. Watched<Venue> runs them inside a golden
// trace. The S3 differential test calls StreamCheck with its state text.
// The feed book needs no compare with the ledger. The ledger checks each
// public quantity against its private quantity, and each public event against
// an order of the same command. Thus the two books are equal after each
// command (checker mutant CM7, 2026-12-25).
#ifndef VENUE_CORE_TESTS_STREAM_CHECK_HPP
#define VENUE_CORE_TESTS_STREAM_CHECK_HPP

#include <catch2/catch_message.hpp>
#include <catch2/catch_test_macros.hpp>
#include <cstddef>
#include <string>
#include <string_view>
#include <venue_core/messages.hpp>
#include <venue_core/types.hpp>

#include "ledger.hpp"
#include "public_feed_book.hpp"

namespace venue_core::testing {

// The part of a state text (SPEC §8.3) that a public feed can know: the L
// lines, and each O line as "O <id> <leaves>".
std::string book_view(std::string_view state_text);

class StreamCheck {
   public:
    // Check the events of one command, then compare the feed book with the
    // state text of the venue after the command. Return an empty string, or
    // the first fault.
    std::string add(const ProcessResult& result, std::string_view state_text);

    [[nodiscard]] const EventLedger& ledger() const noexcept { return ledger_; }
    [[nodiscard]] const PublicFeedBook& feed() const noexcept { return feed_; }

   private:
    EventLedger ledger_;
    PublicFeedBook feed_;
};

// A venue with a StreamCheck. Each process() call checks the contract and
// stops the test at the first fault.
template <class Venue>
class Watched {
   public:
    explicit Watched(const VenueConfig& config = {}) : venue_{config} {}

    [[nodiscard]] ProcessResult process(const VenueCommand& command) {
        const ProcessResult result = venue_.process(command);
        std::string state;
        venue_.canonical_state(state);
        const std::string fault = check_.add(result, state);
        INFO("contract: " << fault);
        REQUIRE(fault.empty());
        return result;
    }

    void canonical_state(std::string& out) const {
        venue_.canonical_state(out);
    }

    [[nodiscard]] std::size_t live_orders() const noexcept {
        return venue_.live_orders();
    }

    [[nodiscard]] std::string audit() const
        requires requires(const Venue& v) { v.audit(); }
    {
        return venue_.audit();
    }

   private:
    Venue venue_;
    StreamCheck check_;
};

}  // namespace venue_core::testing

#endif  // VENUE_CORE_TESTS_STREAM_CHECK_HPP
