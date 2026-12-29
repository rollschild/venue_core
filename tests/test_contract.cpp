// Tests for the contract checkers (docs/DESIGN.md §4): the event ledger, the
// public feed book and StreamCheck. C1: a real stream is clean. C2: one bad
// event for each ledger rule gives that rule's fault. C3: the feed book keeps
// the queue order. C3b: an EXEC hits the front of the best level. C4: each
// feed fault. C5: book_view and the book compare.
#include <catch2/catch_message.hpp>
#include <catch2/catch_test_macros.hpp>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <initializer_list>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>
#include <venue_core/engine.hpp>
#include <venue_core/messages.hpp>
#include <venue_core/types.hpp>

#include "golden_support.hpp"
#include "public_feed_book.hpp"
#include "stream_check.hpp"

using namespace venue_core;
using namespace venue_core::testing;

namespace {

// One command of the baseline stream, as the engine gave it.
struct Recorded {
    Disposition disposition{};
    std::vector<VenueEventEnvelope> events;
    std::string state;
};

// The baseline: each event type of continuous trading, with the event
// lines that the engine gives (SPEC §6.2).
std::vector<Recorded> baseline() {
    const std::vector<VenueCommand> commands{
        // 0: ACCEPT, ADD. 1: ACCEPT, ADD.
        submit(CommandSequence{1}, OrderId{1}, Side::Sell, Price{100},
               Quantity{10}),
        submit(CommandSequence{2}, OrderId{2}, Side::Sell, Price{101},
               Quantity{5}),
        // 2: ACCEPT, fill group 1 (order 1, 10 at 100, done), fill group 2
        // (order 2, 2 at 101, leaves 3). The taker is done.
        submit(CommandSequence{3}, OrderId{3}, Side::Buy, Price{101},
               Quantity{12}),
        // 3: REDUCED (total 4, leaves 2, removed 1), PUB CANCEL 1.
        reduce(CommandSequence{4}, OrderId{2}, Quantity{4}),
        // 4: REPLACED (order 4 at 102, total 6, leaves 4), PUB REPLACE.
        replace(CommandSequence{5}, OrderId{2}, OrderId{4}, Price{102},
                Quantity{6}),
        // 5: ACCEPT, CANCELED (IOC remainder 3).
        submit(CommandSequence{6}, OrderId{5}, Side::Buy, Price{90},
               Quantity{3}, TimeInForce::Ioc),
        // 6: CANCELED (user, 4), PUB DELETE.
        cancel(CommandSequence{7}, OrderId{4}),
        // 7: CXL_REJECT.
        cancel(CommandSequence{8}, OrderId{99}),
    };
    MapEngine engine{VenueConfig{}};
    std::vector<Recorded> out;
    for (const VenueCommand& command : commands) {
        const ProcessResult result = engine.process(command);
        Recorded r{.disposition = result.disposition,
                   .events = {result.events.begin(), result.events.end()},
                   .state = {}};
        engine.canonical_state(r.state);
        out.push_back(std::move(r));
    }
    return out;
}

ProcessResult as_result(const Recorded& r) {
    return ProcessResult{.disposition = r.disposition, .events = r.events};
}

using Change = std::function<void(std::vector<VenueEventEnvelope>&)>;

// One planted fault: change the events of one command of the baseline.
struct Plant {
    const char* label;
    std::size_t command;
    Change change;
    std::string_view fault;  // a part of the expected fault
    bool renumber{true};     // give the events consecutive sequences again
};

template <class Event>
Event& payload(std::vector<VenueEventEnvelope>& events, std::size_t index) {
    return std::get<Event>(events.at(index).payload);
}

void erase_event(std::vector<VenueEventEnvelope>& events, std::size_t index) {
    events.erase(events.begin() + static_cast<std::ptrdiff_t>(index));
}

std::vector<Plant> plants() {
    return {
        {.label = "a gap in the venue sequences",
         .command = 1,
         .change = [](auto& e) { e.at(1).sequence.value += 1; },
         .fault = "venue sequence, expected",
         .renumber = false},
        {.label = "a public event on the private channel",
         .command = 0,
         .change =
             [](auto& e) { e.at(1).channel = EventChannel::PrivateOrder; },
         .fault = "the event type and the channel do not agree"},
        {.label = "a reject with a second event",
         .command = 7,
         .change = [](auto& e) { e.push_back(e.at(0)); },
         .fault = "a rejected command makes 2 events, expected 1"},
        {.label = "an ID accepted again",
         .command = 1,
         .change =
             [](auto& e) {
                 payload<OrderAccepted>(e, 0).order_id = OrderId{1};
             },
         .fault = "order 1 is accepted again"},
        {.label = "a gap in the match IDs",
         .command = 2,
         .change =
             [](auto& e) {
                 payload<OrderExecuted>(e, 1).match_id = MatchId{2};
             },
         .fault = "match_id 2, expected 1"},
        {.label = "a fill that is not at the maker price",
         .command = 2,
         .change =
             [](auto& e) { payload<OrderExecuted>(e, 1).price = Price{99}; },
         .fault = "the fill price is not the price of maker order 1"},
        {.label = "wrong maker leaves after a fill",
         .command = 2,
         .change =
             [](auto& e) { payload<OrderExecuted>(e, 1).leaves = Quantity{1}; },
         .fault = "EXEC leaves 1 for order 1, expected 0"},
        {.label = "a taker fill of another quantity",
         .command = 2,
         .change =
             [](auto& e) {
                 payload<OrderExecuted>(e, 2).quantity = Quantity{9};
             },
         .fault = "the taker fill does not agree with the maker fill"},
        {.label = "the taker fill marked as maker",
         .command = 2,
         .change =
             [](auto& e) {
                 payload<OrderExecuted>(e, 2).liquidity = Liquidity::Maker;
             },
         .fault = "the second event is not the taker fill of order 3"},
        {.label = "a fill outside the limit of the taker",
         .command = 2,
         .change =
             [](auto& e) { payload<OrderAccepted>(e, 0).price = Price{99}; },
         .fault = "the fill price is outside the limit of the taker"},
        {.label = "a PUB EXEC of another quantity",
         .command = 2,
         .change =
             [](auto& e) {
                 payload<PublicOrderExecuted>(e, 3).quantity = Quantity{9};
             },
         .fault = "PUB EXEC does not agree with the maker fill"},
        {.label = "a TRADE at another price",
         .command = 2,
         .change =
             [](auto& e) { payload<PublicTrade>(e, 4).price = Price{101}; },
         .fault = "TRADE does not agree with the maker fill"},
        {.label = "a TRADE with the wrong aggressor",
         .command = 2,
         .change =
             [](auto& e) { payload<PublicTrade>(e, 4).aggressor = Side::Sell; },
         .fault = "TRADE aggressor is not the side of the taker"},
        {.label = "a fill group without its TRADE",
         .command = 2,
         .change = [](auto& e) { erase_event(e, 4); },
         .fault = "fill group 1: event 4 of 4 is missing"},
        {.label = "the last fill group without its TRADE",
         .command = 2,
         .change = [](auto& e) { e.pop_back(); },
         .fault = "fill group 2 is not complete at the end of the command"},
        {.label = "a reduce with the wrong removed quantity",
         .command = 3,
         .change =
             [](auto& e) {
                 payload<OrderReduced>(e, 0).removed_quantity = Quantity{2};
             },
         .fault = "REDUCED total 4 leaves 2 removed 2 does not agree"},
        {.label = "a PUB CANCEL of another quantity",
         .command = 3,
         .change =
             [](auto& e) {
                 payload<PublicOrderCanceled>(e, 1).canceled_quantity =
                     Quantity{2};
             },
         .fault = "PUB CANCEL qty 2 != removed 1"},
        {.label = "a replace with the wrong leaves",
         .command = 4,
         .change =
             [](auto& e) { payload<OrderReplaced>(e, 0).leaves = Quantity{6}; },
         .fault = "REPLACED leaves 6, expected 6 - 2 and not 0"},
        {.label = "a PUB REPLACE at another price",
         .command = 4,
         .change =
             [](auto& e) {
                 payload<PublicOrderReplaced>(e, 1).price = Price{103};
             },
         .fault = "PUB REPLACE does not agree with the price or leaves"},
        // The shared misreading of the blueprint's mutant 12: the IOC
        // remainder reports the total, not the leaves.
        {.label = "an IOC remainder that reports the total",
         .command = 5,
         .change =
             [](auto& e) {
                 payload<OrderCanceled>(e, 1).canceled_quantity = Quantity{4};
             },
         .fault = "CANCELED qty 4 != leaves 3"},
        {.label = "a user cancel of part of the leaves",
         .command = 6,
         .change =
             [](auto& e) {
                 payload<OrderCanceled>(e, 0).canceled_quantity = Quantity{3};
             },
         .fault = "CANCELED qty 3 != leaves 4"},
        {.label = "a DELETE of a live order",
         .command = 6,
         .change = [](auto& e) { erase_event(e, 0); },
         .fault = "PUB DELETE of live order 4"},
        {.label = "a canceled order without its DELETE",
         .command = 6,
         .change = [](auto& e) { e.pop_back(); },
         .fault = "order 4 is done but still in the public book"},
        {.label = "a rested order without its ADD",
         .command = 1,
         .change = [](auto& e) { e.pop_back(); },
         .fault = "order 2 is live but not in the public book"},
        {.label = "an ADD of an order that is not of this command",
         .command = 1,
         .change =
             [](auto& e) {
                 payload<PublicAddOrder>(e, 1).order_id = OrderId{1};
             },
         .fault = "PUB ADD of order 1, which is not the order of this command"},
        {.label = "an ADD with another quantity",
         .command = 1,
         .change =
             [](auto& e) {
                 payload<PublicAddOrder>(e, 1).quantity = Quantity{4};
             },
         .fault = "PUB ADD of order 2 does not agree with its side, limit or "
                  "leaves"},
    };
}

// Give the events of a command consecutive venue sequences from the first.
void renumber(std::vector<VenueEventEnvelope>& events, std::uint64_t first) {
    for (VenueEventEnvelope& e : events) {
        e.sequence = VenueSequence{first++};
    }
}

void check_plant(const std::vector<Recorded>& stream, const Plant& plant) {
    INFO(plant.label);
    StreamCheck check;
    for (std::size_t i = 0; i < plant.command; ++i) {
        REQUIRE(check.add(as_result(stream[i]), stream[i].state).empty());
    }
    Recorded changed = stream[plant.command];
    const std::uint64_t first = changed.events.front().sequence.value;
    plant.change(changed.events);
    if (plant.renumber) {
        renumber(changed.events, first);
    }
    const std::string fault = check.add(as_result(changed), changed.state);
    INFO("fault: " << fault);
    CHECK(fault.find(plant.fault) != std::string::npos);
}

// The events of one command, written by hand for the feed book tests.
std::vector<VenueEventEnvelope> pub(std::initializer_list<VenueEvent> events) {
    std::vector<VenueEventEnvelope> out;
    std::uint64_t sequence = 1;
    for (const VenueEvent& e : events) {
        out.push_back(public_event(sequence++, e));
    }
    return out;
}

std::string book_of(const PublicFeedBook& feed) {
    std::string out;
    feed.append_book(out);
    return out;
}

}  // namespace

// ---- C1: a real stream is clean, and the ledger and the feed agree with
// the engine at the end.

TEST_CASE("contract: the baseline stream has no fault", "[contract]") {
    const std::vector<Recorded> stream = baseline();
    REQUIRE(stream.size() == 8);
    StreamCheck check;
    for (const Recorded& r : stream) {
        CHECK(check.add(as_result(r), r.state).empty());
    }
    CHECK(check.ledger().live_orders() == 0);
    CHECK(check.feed().size() == 0);
}

// ---- C2: each ledger rule.

TEST_CASE("contract: each planted fault gives the fault of its rule",
          "[contract]") {
    const std::vector<Recorded> stream = baseline();
    for (const Plant& plant : plants()) {
        check_plant(stream, plant);
    }
}

// ---- C3: the feed book keeps the queue order of SPEC §6.1.

TEST_CASE("contract: the feed book keeps the queue order", "[contract]") {
    PublicFeedBook feed;
    REQUIRE(feed.apply(pub({
                           PublicAddOrder{.order_id = OrderId{1},
                                          .side = Side::Buy,
                                          .price = Price{100},
                                          .quantity = Quantity{5}},
                           PublicAddOrder{.order_id = OrderId{2},
                                          .side = Side::Buy,
                                          .price = Price{100},
                                          .quantity = Quantity{6}},
                           PublicAddOrder{.order_id = OrderId{3},
                                          .side = Side::Buy,
                                          .price = Price{100},
                                          .quantity = Quantity{7}},
                           PublicAddOrder{.order_id = OrderId{9},
                                          .side = Side::Sell,
                                          .price = Price{105},
                                          .quantity = Quantity{1}},
                       }))
                .empty());
    // A partial cancel keeps the place: bids at 100 are 1, 2, 3. A replace
    // goes to the back: 2, 3, 4. A partial fill of the front keeps the place.
    // A full fill removes the order. A TRADE does not change the book.
    REQUIRE(
        feed.apply(pub({
                       PublicOrderCanceled{.order_id = OrderId{2},
                                           .canceled_quantity = Quantity{4}},
                       PublicOrderReplaced{.old_order_id = OrderId{1},
                                           .new_order_id = OrderId{4},
                                           .price = Price{100},
                                           .quantity = Quantity{5}},
                       PublicOrderExecuted{.order_id = OrderId{2},
                                           .match_id = MatchId{1},
                                           .quantity = Quantity{1}},
                       PublicTrade{.match_id = MatchId{1},
                                   .price = Price{100},
                                   .quantity = Quantity{1},
                                   .aggressor = Side::Sell},
                       PublicOrderExecuted{.order_id = OrderId{9},
                                           .match_id = MatchId{2},
                                           .quantity = Quantity{1}},
                       PublicTrade{.match_id = MatchId{2},
                                   .price = Price{105},
                                   .quantity = Quantity{1},
                                   .aggressor = Side::Buy},
                   }))
            .empty());
    CHECK(book_of(feed) ==
          "L B 100 13 3\n"
          "O 2 1\n"
          "O 3 7\n"
          "O 4 5\n");
    CHECK(feed.leaves(OrderId{9}) == std::nullopt);
    CHECK(feed.leaves(OrderId{2}) == Quantity{1});
}

// ---- C3b: an EXEC must hit the front order of the best level (SPEC §6.1).

TEST_CASE("contract: an EXEC off the front of the best level is a fault",
          "[contract]") {
    // Bids: 101 [3], 100 [1, 2]. Asks: 105 [5, 6], 106 [7].
    const auto add = [](std::uint64_t id, Side side, std::int64_t price) {
        return VenueEvent{PublicAddOrder{.order_id = OrderId{id},
                                         .side = side,
                                         .price = Price{price},
                                         .quantity = Quantity{5}}};
    };
    const auto exec = [](std::uint64_t id) {
        return VenueEvent{PublicOrderExecuted{.order_id = OrderId{id},
                                              .match_id = MatchId{1},
                                              .quantity = Quantity{1}}};
    };
    const std::vector<VenueEventEnvelope> book =
        pub({add(1, Side::Buy, 100), add(2, Side::Buy, 100),
             add(3, Side::Buy, 101), add(5, Side::Sell, 105),
             add(6, Side::Sell, 105), add(7, Side::Sell, 106)});
    struct Row {
        const char* label;
        std::uint64_t order;
        std::string_view fault;
    };
    const std::vector<Row> rows{
        {.label = "the front of the best bid", .order = 3, .fault = ""},
        {.label = "the front of the best ask", .order = 5, .fault = ""},
        {.label = "a bid on a worse level",
         .order = 1,
         .fault = "#1: order 1: EXEC is not on the front order of the best "
                  "level"},
        {.label = "a bid behind the front",
         .order = 2,
         .fault = "#1: order 2: EXEC is not on the front order of the best "
                  "level"},
        {.label = "an ask behind the front",
         .order = 6,
         .fault = "#1: order 6: EXEC is not on the front order of the best "
                  "level"},
        {.label = "an ask on a worse level",
         .order = 7,
         .fault = "#1: order 7: EXEC is not on the front order of the best "
                  "level"},
    };
    for (const Row& row : rows) {
        INFO(row.label);
        PublicFeedBook feed;
        const std::string setup = feed.apply(book);
        const std::string fault = feed.apply(pub({exec(row.order)}));
        CHECK(setup.empty());
        CHECK(fault == row.fault);
    }
}

// ---- C4: each feed fault.

TEST_CASE("contract: each bad public event gives a feed fault", "[contract]") {
    const PublicAddOrder add_1{.order_id = OrderId{1},
                               .side = Side::Buy,
                               .price = Price{100},
                               .quantity = Quantity{5}};
    struct Row {
        const char* label;
        VenueEvent event;
        std::string_view fault;
    };
    const std::vector<Row> rows{
        {.label = "a second ADD of order 1",
         .event = add_1,
         .fault = "order 1 is already in the book"},
        {.label = "an EXEC of an unknown order",
         .event = PublicOrderExecuted{.order_id = OrderId{2},
                                      .match_id = MatchId{1},
                                      .quantity = Quantity{1}},
         .fault = "order 2 is not in the book"},
        {.label = "an EXEC of more than the quantity",
         .event = PublicOrderExecuted{.order_id = OrderId{1},
                                      .match_id = MatchId{1},
                                      .quantity = Quantity{6}},
         .fault = "order 1: removes 6 of 5"},
        {.label = "a CANCEL of all the quantity",
         .event = PublicOrderCanceled{.order_id = OrderId{1},
                                      .canceled_quantity = Quantity{5}},
         .fault = "CANCEL removes all, expected DELETE"},
        {.label = "a DELETE of an unknown order",
         .event = PublicOrderDeleted{.order_id = OrderId{2}},
         .fault = "order 2 is not in the book"},
        {.label = "a REPLACE of an unknown order",
         .event = PublicOrderReplaced{.old_order_id = OrderId{2},
                                      .new_order_id = OrderId{3},
                                      .price = Price{100},
                                      .quantity = Quantity{1}},
         .fault = "order 2 is not in the book"},
        {.label = "a private event on the public channel",
         .event = OrderAccepted{.order_id = OrderId{3},
                                .side = Side::Buy,
                                .price = Price{100},
                                .quantity = Quantity{1},
                                .tif = TimeInForce::Gtc},
         .fault = "a private event on the public channel"},
    };
    for (const Row& row : rows) {
        INFO(row.label);
        PublicFeedBook feed;
        REQUIRE(feed.apply(pub({add_1})).empty());
        const std::string fault = feed.apply(pub({row.event}));
        INFO("fault: " << fault);
        CHECK(fault.find(row.fault) != std::string::npos);
    }
}

// ---- C5: book_view and the compare with the state text.

TEST_CASE("contract: book_view keeps the levels and the leaves", "[contract]") {
    CHECK(book_view("venue_core.state v1\n"
                    "seq cmd=5 prio=5 event=26 match=5 phase=C\n"
                    "L B 103 2 1\n"
                    "O 5 2 1 3 4\n"
                    "L A 104 9 2\n"
                    "O 6 4 0 4 2\n"
                    "O 7 5 1 6 3\n") ==
          "L B 103 2 1\n"
          "O 5 2\n"
          "L A 104 9 2\n"
          "O 6 4\n"
          "O 7 5\n");
    CHECK(book_view("venue_core.state v1\n"
                    "seq cmd=0 prio=1 event=1 match=1 phase=C\n")
              .empty());
}

TEST_CASE("contract: a feed book that is not the venue's book is a fault",
          "[contract]") {
    const std::vector<Recorded> stream = baseline();
    StreamCheck check;
    // The venue claims a second order at 100 that the feed never saw.
    const std::string wrong = stream[0].state + "O 77 1 0 1 9\n";
    const std::string fault = check.add(as_result(stream[0]), wrong);
    INFO("fault: " << fault);
    CHECK(fault.find("the rebuilt book is not the book of the venue") !=
          std::string::npos);
}
