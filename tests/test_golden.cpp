// Golden tests that run on the oracle and on each engine
// (docs/golden_traces.md). After each command, the engine must also pass
// audit().
#include <catch2/catch_template_test_macros.hpp>
#include <catch2/catch_test_macros.hpp>
#include <cstdint>
#include <vector>
#include <venue_core/engine.hpp>
#include <venue_core/messages.hpp>
#include <venue_core/types.hpp>

#include "golden_support.hpp"
#include "oracle.hpp"

using namespace venue_core;
using namespace venue_core::testing;

namespace {

// The two events of an accepted GTC order that rests and does not trade.
std::vector<VenueEventEnvelope> rests(std::uint64_t sequence, OrderId id,
                                      Side side, Price price,
                                      Quantity quantity) {
    return {private_event(sequence, OrderAccepted{.order_id = id,
                                                  .side = side,
                                                  .price = price,
                                                  .quantity = quantity,
                                                  .tif = TimeInForce::Gtc}),
            public_event(sequence + 1, PublicAddOrder{.order_id = id,
                                                      .side = side,
                                                      .price = price,
                                                      .quantity = quantity})};
}

}  // namespace

TEMPLATE_TEST_CASE("golden: a submit on an empty book rests and is announced",
                   "[golden]", testing::Oracle, MapEngine) {
    // SubmitLimit{seq 1, id 10, Buy, 100, 5, Gtc} on an empty book.
    // Expect: Accepted; #1 PRV OrderAccepted{10, Buy, 100, 5, Gtc};
    //         #2 PUB PublicAddOrder{10, Buy, 100, 5}; 1 live order.
    TestType venue;

    const ProcessResult result = venue.process(SubmitLimit{
        .command_sequence = CommandSequence{1},
        .order_id = OrderId{10},
        .side = Side::Buy,
        .limit_price = Price{100},
        .quantity = Quantity{5},
        .tif = TimeInForce::Gtc,
    });

    const std::vector expected{
        private_event(1, OrderAccepted{.order_id = OrderId{10},
                                       .side = Side::Buy,
                                       .price = Price{100},
                                       .quantity = Quantity{5},
                                       .tif = TimeInForce::Gtc}),
        public_event(2, PublicAddOrder{.order_id = OrderId{10},
                                       .side = Side::Buy,
                                       .price = Price{100},
                                       .quantity = Quantity{5}}),
    };
    CHECK(result.disposition == Disposition::Accepted);
    CHECK(check_events(result.events, expected) == -1);
    check_audit(venue);
    CHECK(venue.live_orders() == 1);
}

TEMPLATE_TEST_CASE("golden: trace 1, a sweep at maker prices", "[golden]",
                   testing::Oracle, MapEngine) {
    TestType venue;

    // seq 1: Sell 3 @ 101 GTC. Events #1, #2.
    ProcessResult result = venue.process(submit(
        CommandSequence{1}, OrderId{1}, Side::Sell, Price{101}, Quantity{3}));
    CHECK(result.disposition == Disposition::Accepted);
    CHECK(check_events(
              result.events,
              std::vector{
                  private_event(
                      1, OrderAccepted{.order_id = OrderId{1},
                                       .side = venue_core::Side::Sell,
                                       .price = Price{101},
                                       .quantity = Quantity{3},
                                       .tif = venue_core::TimeInForce::Gtc}),
                  public_event(2, PublicAddOrder{.order_id = OrderId{1},
                                                 .side = venue_core::Side::Sell,
                                                 .price = Price{101},
                                                 .quantity = Quantity{3}})}) ==
          -1);
    check_audit(venue);

    // seq 2: Sell 2 @ 101 GTC. Events #3, #4.
    result = venue.process(submit(CommandSequence{2}, OrderId{2}, Side::Sell,
                                  Price{101}, Quantity{2}));
    CHECK(result.disposition == Disposition::Accepted);
    CHECK(check_events(
              result.events,
              std::vector{
                  private_event(
                      3, OrderAccepted{.order_id = OrderId{2},
                                       .side = venue_core::Side::Sell,
                                       .price = Price{101},
                                       .quantity = Quantity{2},
                                       .tif = venue_core::TimeInForce::Gtc}),
                  public_event(4, PublicAddOrder{.order_id = OrderId{2},
                                                 .side = venue_core::Side::Sell,
                                                 .price = Price{101},
                                                 .quantity = Quantity{2}})}) ==
          -1);
    check_audit(venue);

    // seq 3: Sell 4 @ 103 GTC. Events #5, #6.
    result = venue.process(submit(CommandSequence{3}, OrderId{3}, Side::Sell,
                                  Price{103}, Quantity{4}));
    CHECK(result.disposition == Disposition::Accepted);
    CHECK(check_events(
              result.events,
              std::vector{
                  private_event(
                      5, OrderAccepted{.order_id = OrderId{3},
                                       .side = venue_core::Side::Sell,
                                       .price = Price{103},
                                       .quantity = Quantity{4},
                                       .tif = venue_core::TimeInForce::Gtc}),
                  public_event(6, PublicAddOrder{.order_id = OrderId{3},
                                                 .side = venue_core::Side::Sell,
                                                 .price = Price{103},
                                                 .quantity = Quantity{4}})}) ==
          -1);
    check_audit(venue);

    // seq 4: Buy 8 @ 104 GTC, the sweep. Events #7 to #19.
    result = venue.process(submit(CommandSequence{4}, OrderId{4}, Side::Buy,
                                  Price{104}, Quantity{8}));
    CHECK(result.disposition == Disposition::Accepted);
    const std::vector seq4{
        private_event(7, OrderAccepted{.order_id = OrderId{4},
                                       .side = Side::Buy,
                                       .price = Price{104},
                                       .quantity = Quantity{8},
                                       .tif = TimeInForce::Gtc}),
        // Fill 1: order 1, 3 @ 101, match 1.
        private_event(8, OrderExecuted{.order_id = OrderId{1},
                                       .match_id = MatchId{1},
                                       .price = Price{101},
                                       .quantity = Quantity{3},
                                       .leaves = Quantity{0},
                                       .liquidity = Liquidity::Maker}),
        private_event(9, OrderExecuted{.order_id = OrderId{4},
                                       .match_id = MatchId{1},
                                       .price = Price{101},
                                       .quantity = Quantity{3},
                                       .leaves = Quantity{5},
                                       .liquidity = Liquidity::Taker}),
        public_event(10, PublicOrderExecuted{.order_id = OrderId{1},
                                             .match_id = MatchId{1},
                                             .quantity = Quantity{3}}),
        public_event(11, PublicTrade{.match_id = MatchId{1},
                                     .price = Price{101},
                                     .quantity = Quantity{3},
                                     .aggressor = Side::Buy}),
        // Fill 2: order 2, 2 @ 101, match 2.
        private_event(12, OrderExecuted{.order_id = OrderId{2},
                                        .match_id = MatchId{2},
                                        .price = Price{101},
                                        .quantity = Quantity{2},
                                        .leaves = Quantity{0},
                                        .liquidity = Liquidity::Maker}),
        private_event(13, OrderExecuted{.order_id = OrderId{4},
                                        .match_id = MatchId{2},
                                        .price = Price{101},
                                        .quantity = Quantity{2},
                                        .leaves = Quantity{3},
                                        .liquidity = Liquidity::Taker}),
        public_event(14, PublicOrderExecuted{.order_id = OrderId{2},
                                             .match_id = MatchId{2},
                                             .quantity = Quantity{2}}),
        public_event(15, PublicTrade{.match_id = MatchId{2},
                                     .price = Price{101},
                                     .quantity = Quantity{2},
                                     .aggressor = Side::Buy}),
        // Fill 3: order 3, 3 @ 103, match 3. Order 3 keeps 1.
        private_event(16, OrderExecuted{.order_id = OrderId{3},
                                        .match_id = MatchId{3},
                                        .price = Price{103},
                                        .quantity = Quantity{3},
                                        .leaves = Quantity{1},
                                        .liquidity = Liquidity::Maker}),
        private_event(17, OrderExecuted{.order_id = OrderId{4},
                                        .match_id = MatchId{3},
                                        .price = Price{103},
                                        .quantity = Quantity{3},
                                        .leaves = Quantity{0},
                                        .liquidity = Liquidity::Taker}),
        public_event(18, PublicOrderExecuted{.order_id = OrderId{3},
                                             .match_id = MatchId{3},
                                             .quantity = Quantity{3}}),
        public_event(19, PublicTrade{.match_id = MatchId{3},
                                     .price = Price{103},
                                     .quantity = Quantity{3},
                                     .aggressor = Side::Buy}),
        // Order 4 is filled: no remainder, never public (D2).
    };
    CHECK(check_events(result.events, seq4) == -1);
    check_audit(venue);

    // seq 5: Buy 3 @ 103 GTC. Events #20 to #25.
    result = venue.process(submit(CommandSequence{5}, OrderId{5}, Side::Buy,
                                  Price{103}, Quantity{3}));
    CHECK(result.disposition == Disposition::Accepted);
    const std::vector seq5{
        private_event(20, OrderAccepted{.order_id = OrderId{5},
                                        .side = Side::Buy,
                                        .price = Price{103},
                                        .quantity = Quantity{3},
                                        .tif = TimeInForce::Gtc}),
        // Fill 1: order 3 (1 left), 1 @ 103, match 4.
        private_event(21, OrderExecuted{.order_id = OrderId{3},
                                        .match_id = MatchId{4},
                                        .price = Price{103},
                                        .quantity = Quantity{1},
                                        .leaves = Quantity{0},
                                        .liquidity = Liquidity::Maker}),
        private_event(22, OrderExecuted{.order_id = OrderId{5},
                                        .match_id = MatchId{4},
                                        .price = Price{103},
                                        .quantity = Quantity{1},
                                        .leaves = Quantity{2},
                                        .liquidity = Liquidity::Taker}),
        public_event(23, PublicOrderExecuted{.order_id = OrderId{3},
                                             .match_id = MatchId{4},
                                             .quantity = Quantity{1}}),
        public_event(24, PublicTrade{.match_id = MatchId{4},
                                     .price = Price{103},
                                     .quantity = Quantity{1},
                                     .aggressor = Side::Buy}),
        // The GTC remainder rests at 103 with its leaves.
        public_event(25, PublicAddOrder{.order_id = OrderId{5},
                                        .side = Side::Buy,
                                        .price = Price{103},
                                        .quantity = Quantity{2}}),
    };
    CHECK(check_events(result.events, seq5) == -1);
    check_audit(venue);

    // Book after seq 5: order 5 only.
    CHECK(venue.live_orders() == 1);
}

TEMPLATE_TEST_CASE("golden: trace 3e, every SubmitLimit reject (continuous)",
                   "[golden]", testing::Oracle, MapEngine) {
    // docs/golden_traces.md, trace 3e (a).
    TestType venue;
    const std::vector<Step> steps{
        accepted("seq 1: rests",
                 submit(CommandSequence{1}, OrderId{1}, Side::Buy, Price{100},
                        Quantity{10}),
                 rests(1, OrderId{1}, Side::Buy, Price{100}, Quantity{10})),
        rejected("seq 1 again: #1",
                 submit(CommandSequence{1}, OrderId{2}, Side::Buy, Price{100},
                        Quantity{10}),
                 order_rejected(3, CommandSequence{1}, OrderId{2},
                                RejectReason::NonMonotonicCommandSequence)),
        rejected("seq 2: #2, the ID of a live order",
                 submit(CommandSequence{2}, OrderId{1}, Side::Sell, Price{200},
                        Quantity{5}),
                 order_rejected(4, CommandSequence{2}, OrderId{1},
                                RejectReason::DuplicateOrderId)),
        rejected("seq 3: #3, below min_price",
                 submit(CommandSequence{3}, OrderId{3}, Side::Buy, Price{0},
                        Quantity{10}),
                 order_rejected(5, CommandSequence{3}, OrderId{3},
                                RejectReason::InvalidPrice)),
        rejected("seq 4: #3, above max_price",
                 submit(CommandSequence{4}, OrderId{3}, Side::Buy, Price{4097},
                        Quantity{10}),
                 order_rejected(6, CommandSequence{4}, OrderId{3},
                                RejectReason::InvalidPrice)),
        rejected("seq 5: #4, quantity 0",
                 submit(CommandSequence{5}, OrderId{3}, Side::Buy, Price{100},
                        Quantity{0}),
                 order_rejected(7, CommandSequence{5}, OrderId{3},
                                RejectReason::InvalidQuantity)),
        rejected("seq 6: #4, above max_order_quantity",
                 submit(CommandSequence{6}, OrderId{3}, Side::Buy, Price{100},
                        Quantity{1'000'000'001}),
                 order_rejected(8, CommandSequence{6}, OrderId{3},
                                RejectReason::InvalidQuantity)),
        rejected("seq 7: fails #3 and #4, #3 wins",
                 submit(CommandSequence{7}, OrderId{3}, Side::Buy, Price{0},
                        Quantity{0}),
                 order_rejected(9, CommandSequence{7}, OrderId{3},
                                RejectReason::InvalidPrice)),
        rejected("seq 7 again: a reject used seq 7",
                 submit(CommandSequence{7}, OrderId{3}, Side::Buy, Price{100},
                        Quantity{10}),
                 order_rejected(10, CommandSequence{7}, OrderId{3},
                                RejectReason::NonMonotonicCommandSequence)),
        accepted("seq 8: min_price; a rejected ID is still fresh",
                 submit(CommandSequence{8}, OrderId{3}, Side::Buy, Price{1},
                        Quantity{1}),
                 rests(11, OrderId{3}, Side::Buy, Price{1}, Quantity{1})),
        accepted("seq 9: max_price and max_order_quantity",
                 submit(CommandSequence{9}, OrderId{4}, Side::Sell, Price{4096},
                        Quantity{1'000'000'000}),
                 rests(13, OrderId{4}, Side::Sell, Price{4096},
                       Quantity{1'000'000'000})),
        accepted(
            "seq 10: IOC fills order 1 completely",
            submit(CommandSequence{10}, OrderId{5}, Side::Sell, Price{100},
                   Quantity{10}, TimeInForce::Ioc),
            {private_event(15, OrderAccepted{.order_id = OrderId{5},
                                             .side = Side::Sell,
                                             .price = Price{100},
                                             .quantity = Quantity{10},
                                             .tif = TimeInForce::Ioc}),
             private_event(16, OrderExecuted{.order_id = OrderId{1},
                                             .match_id = MatchId{1},
                                             .price = Price{100},
                                             .quantity = Quantity{10},
                                             .leaves = Quantity{0},
                                             .liquidity = Liquidity::Maker}),
             private_event(17, OrderExecuted{.order_id = OrderId{5},
                                             .match_id = MatchId{1},
                                             .price = Price{100},
                                             .quantity = Quantity{10},
                                             .leaves = Quantity{0},
                                             .liquidity = Liquidity::Taker}),
             public_event(18, PublicOrderExecuted{.order_id = OrderId{1},
                                                  .match_id = MatchId{1},
                                                  .quantity = Quantity{10}}),
             public_event(19, PublicTrade{.match_id = MatchId{1},
                                          .price = Price{100},
                                          .quantity = Quantity{10},
                                          .aggressor = Side::Sell})}),
        rejected("seq 11: #2, the ID of a filled order",
                 submit(CommandSequence{11}, OrderId{1}, Side::Buy, Price{50},
                        Quantity{1}),
                 order_rejected(20, CommandSequence{11}, OrderId{1},
                                RejectReason::DuplicateOrderId)),
    };
    run_steps(venue, steps);
    CHECK(venue.live_orders() == 2);
}

TEMPLATE_TEST_CASE("golden: trace 3e, every SubmitLimit reject (pre-open)",
                   "[golden]", testing::Oracle, MapEngine) {
    // docs/golden_traces.md, trace 3e (b).
    TestType venue{VenueConfig{.start_in_auction = true}};
    const std::vector<Step> steps{
        rejected("seq 1: #5, IOC in the auction",
                 submit(CommandSequence{1}, OrderId{1}, Side::Buy, Price{100},
                        Quantity{5}, TimeInForce::Ioc),
                 order_rejected(1, CommandSequence{1}, OrderId{1},
                                RejectReason::IocInAuction)),
        rejected("seq 2: fails #4 and #5, #4 wins",
                 submit(CommandSequence{2}, OrderId{1}, Side::Buy, Price{100},
                        Quantity{0}, TimeInForce::Ioc),
                 order_rejected(2, CommandSequence{2}, OrderId{1},
                                RejectReason::InvalidQuantity)),
        accepted("seq 3: GTC rests; ID 1 is still fresh",
                 submit(CommandSequence{3}, OrderId{1}, Side::Buy, Price{100},
                        Quantity{5}),
                 rests(3, OrderId{1}, Side::Buy, Price{100}, Quantity{5})),
    };
    run_steps(venue, steps);
    CHECK(venue.live_orders() == 1);
}

TEMPLATE_TEST_CASE(
    "golden: trace 3e, every SubmitLimit reject (strictly increasing)",
    "[golden]", testing::Oracle, MapEngine) {
    // docs/golden_traces.md, trace 3e (c).
    TestType venue{VenueConfig{.id_policy = IdPolicy::StrictlyIncreasing}};
    const std::vector<Step> steps{
        accepted("seq 1: rests",
                 submit(CommandSequence{1}, OrderId{10}, Side::Buy, Price{100},
                        Quantity{1}),
                 rests(1, OrderId{10}, Side::Buy, Price{100}, Quantity{1})),
        rejected("seq 2: #2, an equal ID",
                 submit(CommandSequence{2}, OrderId{10}, Side::Buy, Price{100},
                        Quantity{1}),
                 order_rejected(3, CommandSequence{2}, OrderId{10},
                                RejectReason::NonIncreasingOrderId)),
        rejected("seq 3: #2, a lower ID",
                 submit(CommandSequence{3}, OrderId{5}, Side::Buy, Price{100},
                        Quantity{1}),
                 order_rejected(4, CommandSequence{3}, OrderId{5},
                                RejectReason::NonIncreasingOrderId)),
        rejected("seq 4: #3; ID 20 is not accepted",
                 submit(CommandSequence{4}, OrderId{20}, Side::Buy, Price{0},
                        Quantity{1}),
                 order_rejected(5, CommandSequence{4}, OrderId{20},
                                RejectReason::InvalidPrice)),
        accepted("seq 5: 11 > 10; the rejected 20 did not move the mark",
                 submit(CommandSequence{5}, OrderId{11}, Side::Buy, Price{100},
                        Quantity{1}),
                 rests(6, OrderId{11}, Side::Buy, Price{100}, Quantity{1})),
    };
    run_steps(venue, steps);
    CHECK(venue.live_orders() == 2);
}
