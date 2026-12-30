// Watched<Venue>: a venue that runs a StreamCheck (stream_check.hpp) after each
// command, and stops the Catch2 test at the first fault.
#ifndef VENUE_CORE_TESTS_WATCHED_HPP
#define VENUE_CORE_TESTS_WATCHED_HPP

#include <catch2/catch_message.hpp>
#include <catch2/catch_test_macros.hpp>
#include <cstddef>
#include <string>
#include <venue_core/messages.hpp>
#include <venue_core/types.hpp>

#include "stream_check.hpp"

namespace venue_core::testing {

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

#endif  // VENUE_CORE_TESTS_WATCHED_HPP
