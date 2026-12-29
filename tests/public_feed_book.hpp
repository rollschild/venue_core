// A market-data client for the tests (docs/DESIGN.md §4, D9). It reads only
// the public events, and rebuilds the book order by order. It keeps the queue
// order of SPEC §6.1: a new or replaced order goes to the back, a fill or a
// reduce keeps the place. An EXEC must hit the front order of the best level
// of its side (price-time priority). It has no code of the engine or of the
// oracle.
#ifndef VENUE_CORE_TESTS_PUBLIC_FEED_BOOK_HPP
#define VENUE_CORE_TESTS_PUBLIC_FEED_BOOK_HPP

#include <cstddef>
#include <cstdint>
#include <functional>
#include <map>
#include <optional>
#include <span>
#include <string>
#include <unordered_map>
#include <vector>
#include <venue_core/messages.hpp>
#include <venue_core/types.hpp>

namespace venue_core::testing {

class PublicFeedBook {
   public:
    // Apply the public events of one command, and skip the private events.
    // Return an empty string, or the first fault.
    std::string apply(std::span<const VenueEventEnvelope> events);

    // Append the book in the form of book_view (stream_check.hpp): each
    // level as "L <side> <price> <total> <count>", then "O <id> <leaves>"
    // for each order, front to back.
    void append_book(std::string& out) const;

    // The leaves of a resting order. Empty if the order is not in the book.
    [[nodiscard]] std::optional<Quantity> leaves(OrderId id) const;

    [[nodiscard]] std::size_t size() const noexcept { return orders_.size(); }

   private:
    struct Resting {
        Side side{};
        Price price;
        Quantity quantity;
    };
    using Queue = std::vector<OrderId>;

    std::string on(const VenueEvent& payload);
    std::string add(OrderId id, Side side, Price price, Quantity quantity);
    // A fill (EXEC) or a partial cancel (CANCEL) of removed from the order.
    std::string take(OrderId id, std::uint64_t removed, bool fill);
    std::string erase(OrderId id);
    std::string replace(const PublicOrderReplaced& e);
    // True if the order is the front order of the best level of its side.
    [[nodiscard]] bool at_front(OrderId id, Side side) const;
    using Orders = std::unordered_map<OrderId, Resting, OrderIdHash>;
    // Remove the order at it. it must not be end().
    void remove(Orders::iterator it);

    Orders orders_;
    std::map<Price, Queue, std::greater<>> bids_;  // best (highest) first
    std::map<Price, Queue> asks_;                  // best (lowest) first
};

}  // namespace venue_core::testing

#endif  // VENUE_CORE_TESTS_PUBLIC_FEED_BOOK_HPP
