// The two contract checkers after each command (docs/DESIGN.md §4): the event
// ledger and the public feed book. Watched<Venue> (watched.hpp) runs them
// inside a golden trace. The S3 differential test and the fuzz target call
// StreamCheck with their state text. No Catch2 here: the fuzz target uses it.
// The feed book needs no compare with the ledger. The ledger checks each
// public quantity against its private quantity, and each public event against
// an order of the same command. Thus the two books are equal after each
// command (checker mutant CM7, 2026-12-25).
#ifndef VENUE_CORE_TESTS_STREAM_CHECK_HPP
#define VENUE_CORE_TESTS_STREAM_CHECK_HPP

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

}  // namespace venue_core::testing

#endif  // VENUE_CORE_TESTS_STREAM_CHECK_HPP
