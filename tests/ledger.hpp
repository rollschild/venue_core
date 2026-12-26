// The event ledger for the tests (docs/DESIGN.md §4, D10). It checks the
// arithmetic of the event contract (SPEC §4, §6.2, §6.3) on the stream
// alone. It has no code of the engine or of the oracle, and it does not
// match orders. Thus it finds a bug that the engine and the oracle share.
#ifndef VENUE_CORE_TESTS_LEDGER_HPP
#define VENUE_CORE_TESTS_LEDGER_HPP

#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <unordered_map>
#include <vector>
#include <venue_core/messages.hpp>
#include <venue_core/types.hpp>

namespace venue_core::testing {

class EventLedger {
   public:
    // Check the events of one command. Return an empty string, or the first
    // fault with its venue sequence.
    std::string add(const ProcessResult& result);

    [[nodiscard]] std::size_t live_orders() const noexcept { return live_; }

   private:
    // What the private events say about one order. A terminal order stays in
    // the map, so that its ID cannot come back.
    struct Order {
        Side side{};
        Price limit;
        std::uint64_t total{0};
        std::uint64_t filled{0};
        std::uint64_t leaves{0};
        bool live{false};
        bool rested{false};  // on the public feed now
    };

    // The fill group in progress: PRV maker, PRV taker, PUB EXEC, PUB TRADE.
    struct FillGroup {
        MatchId match;
        OrderId maker;
        OrderId taker;
        Price price;
        Quantity quantity;
        int step{1};  // the next event: 1 PRV taker, 2 PUB EXEC, 3 PUB TRADE
        // 4: the group is complete.
    };

    // The state of the command in progress.
    struct Command {
        std::optional<OrderId> taker;     // accepted or replaced in it
        std::optional<OrderId> replaced;  // the old ID of a replace
        std::optional<OrderId> reduced;   // the order of a reduce
        std::uint64_t reduced_by{0};
        std::optional<FillGroup> group;
        std::vector<OrderId> touched;  // each order with a private event
    };

    std::string on_event(const VenueEventEnvelope& e, std::size_t index);
    std::string on_fill_step(FillGroup& group, const VenueEvent& payload);
    std::string end_of_command();

    // One handler for each event type that can start or stand alone.
    std::string on(const OrderAccepted& e, std::size_t index);
    std::string on(const OrderReplaced& e, std::size_t index);
    std::string on(const OrderExecuted& e, std::size_t index);
    std::string on(const OrderCanceled& e, std::size_t index);
    std::string on(const OrderReduced& e, std::size_t index);
    std::string on(const PublicAddOrder& e, std::size_t index);
    std::string on(const PublicOrderReplaced& e, std::size_t index);
    std::string on(const PublicOrderCanceled& e, std::size_t index) const;
    std::string on(const PublicOrderDeleted& e, std::size_t index);

    // The fill group steps 1 to 3.
    std::string taker_fill(FillGroup& group, const OrderExecuted& e);
    std::string public_fill(FillGroup& group, const PublicOrderExecuted& e);
    std::string trade(FillGroup& group, const PublicTrade& e);

    // A fill of quantity q on the order. The order must be live.
    std::string fill(OrderId id, Order& order, Quantity q, Quantity leaves);
    Order* live_order(OrderId id);
    void touch(OrderId id);
    void finish(Order& order);

    std::unordered_map<OrderId, Order, OrderIdHash> orders_;
    std::size_t live_{0};
    std::uint64_t next_sequence_{1};
    std::uint64_t next_match_{1};
    Command command_;
};

}  // namespace venue_core::testing

#endif  // VENUE_CORE_TESTS_LEDGER_HPP
