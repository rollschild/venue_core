// Golden tests that run on the oracle and on each engine
// (docs/golden_traces.md). After each command, the engine must also pass
// audit(). Each test runs twice: with the default locator reserve, and with no
// reserve (golden_config() in golden_support.hpp).
#include <catch2/catch_template_test_macros.hpp>
#include <catch2/catch_test_macros.hpp>
#include <cstdint>
#include <vector>
#include <venue_core/engine.hpp>
#include <venue_core/messages.hpp>
#include <venue_core/types.hpp>

#include "golden_support.hpp"
#include "oracle.hpp"
#include "stream_check.hpp"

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
                   "[golden]", testing::Watched<testing::Oracle>,
                   testing::Watched<MapEngine>) {
    // SubmitLimit{seq 1, id 10, Buy, 100, 5, Gtc} on an empty book.
    // Expect: Accepted; #1 PRV OrderAccepted{10, Buy, 100, 5, Gtc};
    //         #2 PUB PublicAddOrder{10, Buy, 100, 5}; 1 live order.
    TestType venue{golden_config()};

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

TEMPLATE_TEST_CASE("golden: a reject still uses its command sequence",
                   "[golden]", testing::Watched<testing::Oracle>,
                   testing::Watched<MapEngine>) {
    // SPEC §3, readiness Q7.
    // seq 1: SubmitLimit id 3, Buy, 100, 5, Gtc. It rests.
    // seq 7: SubmitLimit id 3 again.
    // seq 7: Cancel id 3 (a gateway bug: the number is used again).
    // seq 8: Cancel id 3.
    // The last command proves that order 3 was still live.
    TestType venue{golden_config()};  // IdPolicy::SessionUnique, the default
    SubmitLimit submit{
        .command_sequence = CommandSequence{1},
        .order_id = OrderId{3},
        .side = Side::Buy,
        .limit_price = Price{100},
        .quantity = Quantity{5},
        .tif = TimeInForce::Gtc,
    };

    // Each process() call ends the life of the last result's events, so
    // one variable holds the current result only.
    ProcessResult result = venue.process(submit);
    REQUIRE(result.disposition == Disposition::Accepted);  // events #1, #2

    // seq 7: in order, but ID 3 is used. The reject moves the last command
    // sequence to 7 (SPEC §3).
    submit.command_sequence = CommandSequence{7};
    result = venue.process(submit);
    CHECK(result.disposition == Disposition::Rejected);
    CHECK(check_events(result.events,
                       std::vector{private_event(
                           3, OrderRejected{
                                  .command_sequence = CommandSequence{7},
                                  .order_id = OrderId{3},
                                  .reason = RejectReason::DuplicateOrderId,
                              })}) == -1);
    check_audit(venue);

    // seq 7 again: 7 <= 7, so check #1 fails before the ID is looked at.
    result = venue.process(
        Cancel{.command_sequence = CommandSequence{7}, .order_id = OrderId{3}});
    CHECK(result.disposition == Disposition::Rejected);
    CHECK(check_events(
              result.events,
              std::vector{private_event(
                  4, CancelRejected{
                         .command_sequence = CommandSequence{7},
                         .order_id = OrderId{3},
                         .reason = RejectReason::NonMonotonicCommandSequence,
                     })}) == -1);
    check_audit(venue);
    CHECK(venue.live_orders() == 1);  // a reject changes no book state

    // seq 8: order 3 is still live, with leaves 5.
    result = venue.process(
        Cancel{.command_sequence = CommandSequence{8}, .order_id = OrderId{3}});
    const std::vector expected{
        private_event(5, OrderCanceled{.order_id = OrderId{3},
                                       .canceled_quantity = Quantity{5},
                                       .reason = CancelReason::User}),
        public_event(6, PublicOrderDeleted{.order_id = OrderId{3}}),
    };
    CHECK(result.disposition == Disposition::Accepted);
    CHECK(check_events(result.events, expected) == -1);
    check_audit(venue);
    CHECK(venue.live_orders() == 0);

    // seq 8 again: the accepted Cancel moved the last command sequence to 8.
    submit.command_sequence = CommandSequence{8};
    submit.order_id = OrderId{4};
    result = venue.process(submit);
    CHECK(result.disposition == Disposition::Rejected);
    CHECK(check_events(
              result.events,
              std::vector{private_event(
                  7, OrderRejected{
                         .command_sequence = CommandSequence{8},
                         .order_id = OrderId{4},
                         .reason = RejectReason::NonMonotonicCommandSequence,
                     })}) == -1);
    check_audit(venue);
    CHECK(venue.live_orders() == 0);
}

TEMPLATE_TEST_CASE("golden: trace 1, a sweep at maker prices", "[golden]",
                   testing::Watched<testing::Oracle>,
                   testing::Watched<MapEngine>) {
    TestType venue{golden_config()};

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
    // Orders 1, 2 and 3 rested with priorities 1 to 3. Order 4 filled
    // completely and never rested, so order 5 gets priority 4.
    check_state(venue,
                "venue_core.state v1\n"
                "seq cmd=5 prio=5 event=26 match=5 phase=C\n"
                "L B 103 2 1\n"
                "O 5 2 1 3 4\n");
}

TEMPLATE_TEST_CASE("golden: trace 2, reduce keeps priority, replace loses it",
                   "[golden]", testing::Watched<testing::Oracle>,
                   testing::Watched<MapEngine>) {
    // docs/golden_traces.md, trace 2. Copy each list from the document.
    TestType venue{golden_config()};

    // seq 1: Sell 5 @ 101 GTC. Events #1, #2.
    ProcessResult result = venue.process(submit(
        CommandSequence{1}, OrderId{1}, Side::Sell, Price{101}, Quantity{5}));
    CHECK(result.disposition == Disposition::Accepted);
    const std::vector seq1{
        private_event(1, OrderAccepted{.order_id = OrderId{1},
                                       .side = Side::Sell,
                                       .price = Price{101},
                                       .quantity = Quantity{5},
                                       .tif = TimeInForce::Gtc}),
        public_event(2, PublicAddOrder{.order_id = OrderId{1},
                                       .side = Side::Sell,
                                       .price = Price{101},
                                       .quantity = Quantity{5}}),
    };
    CHECK(check_events(result.events, seq1) == -1);
    check_audit(venue);

    // seq 2: Sell 5 @ 101 GTC. Events #3, #4.
    result = venue.process(submit(CommandSequence{2}, OrderId{2}, Side::Sell,
                                  Price{101}, Quantity{5}));
    CHECK(result.disposition == Disposition::Accepted);
    const std::vector seq2{
        private_event(3, OrderAccepted{.order_id = OrderId{2},
                                       .side = Side::Sell,
                                       .price = Price{101},
                                       .quantity = Quantity{5},
                                       .tif = TimeInForce::Gtc}),
        public_event(4, PublicAddOrder{.order_id = OrderId{2},
                                       .side = Side::Sell,
                                       .price = Price{101},
                                       .quantity = Quantity{5}}),
    };
    CHECK(check_events(result.events, seq2) == -1);
    check_audit(venue);

    // seq 3: Sell 5 @ 101 GTC. Events #5, #6.
    result = venue.process(submit(CommandSequence{3}, OrderId{3}, Side::Sell,
                                  Price{101}, Quantity{5}));
    CHECK(result.disposition == Disposition::Accepted);
    const std::vector seq3{
        private_event(5, OrderAccepted{.order_id = OrderId{3},
                                       .side = Side::Sell,
                                       .price = Price{101},
                                       .quantity = Quantity{5},
                                       .tif = TimeInForce::Gtc}),
        public_event(6, PublicAddOrder{.order_id = OrderId{3},
                                       .side = Side::Sell,
                                       .price = Price{101},
                                       .quantity = Quantity{5}}),
    };
    CHECK(check_events(result.events, seq3) == -1);
    check_audit(venue);

    // seq 4: Reduce order 1 to a total of 2. Events #7, #8.
    result = venue.process(reduce(CommandSequence{4}, OrderId{1}, Quantity{2}));
    CHECK(result.disposition == Disposition::Accepted);
    const std::vector seq4{
        private_event(7, OrderReduced{.order_id = OrderId{1},
                                      .new_total_quantity = Quantity{2},
                                      .leaves = Quantity{2},
                                      .removed_quantity = Quantity{3}}),
        // New leaves > 0: OrderCanceled, not OrderDeleted.
        public_event(8, PublicOrderCanceled{.order_id = OrderId{1},
                                            .canceled_quantity = Quantity{3}}),
    };
    CHECK(check_events(result.events, seq4) == -1);
    check_audit(venue);

    // seq 5: Replace order 2 with order 4, 101, total 5, GTC. Events #9, #10.
    result = venue.process(replace(CommandSequence{5}, OrderId{2}, OrderId{4},
                                   Price{101}, Quantity{5}));
    CHECK(result.disposition == Disposition::Accepted);
    const std::vector seq5{
        private_event(9, OrderReplaced{.old_order_id = OrderId{2},
                                       .new_order_id = OrderId{4},
                                       .price = Price{101},
                                       .new_total_quantity = Quantity{5},
                                       .leaves = Quantity{5}}),
        // No bid in the book, GTC: SPEC §6.2 Replace step 3.
        public_event(10, PublicOrderReplaced{.old_order_id = OrderId{2},
                                             .new_order_id = OrderId{4},
                                             .price = Price{101},
                                             .quantity = Quantity{5}}),
    };
    CHECK(check_events(result.events, seq5) == -1);
    check_audit(venue);

    // After seq 5: the reduce kept priority 1. The replace gave order 4 the
    // new priority 4, behind order 3.
    check_state(venue,
                "venue_core.state v1\n"
                "seq cmd=5 prio=5 event=11 match=1 phase=C\n"
                "L A 101 12 3\n"
                "O 1 2 0 2 1\n"
                "O 3 5 0 5 3\n"
                "O 4 5 0 5 4\n");

    // seq 6: Buy 14 @ 102 IOC. Events #11 to #24.
    result = venue.process(submit(CommandSequence{6}, OrderId{5}, Side::Buy,
                                  Price{102}, Quantity{14}, TimeInForce::Ioc));
    CHECK(result.disposition == Disposition::Accepted);
    const std::vector seq6{
        private_event(11, OrderAccepted{.order_id = OrderId{5},
                                        .side = Side::Buy,
                                        .price = Price{102},
                                        .quantity = Quantity{14},
                                        .tif = TimeInForce::Ioc}),
        // Fill 1: order 1 first (the reduce kept its place), 2 @ 101.
        private_event(12, OrderExecuted{.order_id = OrderId{1},
                                        .match_id = MatchId{1},
                                        .price = Price{101},
                                        .quantity = Quantity{2},
                                        .leaves = Quantity{0},
                                        .liquidity = Liquidity::Maker}),
        private_event(13, OrderExecuted{.order_id = OrderId{5},
                                        .match_id = MatchId{1},
                                        .price = Price{101},
                                        .quantity = Quantity{2},
                                        .leaves = Quantity{12},
                                        .liquidity = Liquidity::Taker}),
        public_event(14, PublicOrderExecuted{.order_id = OrderId{1},
                                             .match_id = MatchId{1},
                                             .quantity = Quantity{2}}),
        public_event(15, PublicTrade{.match_id = MatchId{1},
                                     .price = Price{101},
                                     .quantity = Quantity{2},
                                     .aggressor = Side::Buy}),
        // Fill 2: order 3, before order 4 (the replace lost its place).
        private_event(16, OrderExecuted{.order_id = OrderId{3},
                                        .match_id = MatchId{2},
                                        .price = Price{101},
                                        .quantity = Quantity{5},
                                        .leaves = Quantity{0},
                                        .liquidity = Liquidity::Maker}),
        private_event(17, OrderExecuted{.order_id = OrderId{5},
                                        .match_id = MatchId{2},
                                        .price = Price{101},
                                        .quantity = Quantity{5},
                                        .leaves = Quantity{7},
                                        .liquidity = Liquidity::Taker}),
        public_event(18, PublicOrderExecuted{.order_id = OrderId{3},
                                             .match_id = MatchId{2},
                                             .quantity = Quantity{5}}),
        public_event(19, PublicTrade{.match_id = MatchId{2},
                                     .price = Price{101},
                                     .quantity = Quantity{5},
                                     .aggressor = Side::Buy}),
        // Fill 3: order 4, 5 @ 101.
        private_event(20, OrderExecuted{.order_id = OrderId{4},
                                        .match_id = MatchId{3},
                                        .price = Price{101},
                                        .quantity = Quantity{5},
                                        .leaves = Quantity{0},
                                        .liquidity = Liquidity::Maker}),
        private_event(21, OrderExecuted{.order_id = OrderId{5},
                                        .match_id = MatchId{3},
                                        .price = Price{101},
                                        .quantity = Quantity{5},
                                        .leaves = Quantity{2},
                                        .liquidity = Liquidity::Taker}),
        public_event(22, PublicOrderExecuted{.order_id = OrderId{4},
                                             .match_id = MatchId{3},
                                             .quantity = Quantity{5}}),
        public_event(23, PublicTrade{.match_id = MatchId{3},
                                     .price = Price{101},
                                     .quantity = Quantity{5},
                                     .aggressor = Side::Buy}),
        // IOC remainder: private only; order 5 never rests (D2).
        private_event(24, OrderCanceled{.order_id = OrderId{5},
                                        .canceled_quantity = Quantity{2},
                                        .reason = CancelReason::IocRemainder}),
    };
    CHECK(check_events(result.events, seq6) == -1);
    check_audit(venue);

    // Book after seq 6: empty.
    CHECK(venue.live_orders() == 0);
    // The IOC order 5 never rested: it took no priority.
    check_state(venue,
                "venue_core.state v1\n"
                "seq cmd=6 prio=5 event=25 match=4 phase=C\n");
}

TEMPLATE_TEST_CASE(
    "golden: trace 2b, reduce and cancel on a partly filled order", "[golden]",
    testing::Watched<testing::Oracle>, testing::Watched<MapEngine>) {
    // docs/golden_traces.md, trace 2b. The default VenueConfig.
    TestType venue{golden_config()};
    const std::vector<Step> steps{
        accepted("seq 1",
                 submit(CommandSequence{1}, OrderId{1}, Side::Sell, Price{101},
                        Quantity{10}),
                 {private_event(1, OrderAccepted{.order_id = OrderId{1},
                                                 .side = Side::Sell,
                                                 .price = Price{101},
                                                 .quantity = Quantity{10},
                                                 .tif = TimeInForce::Gtc}),
                  public_event(2, PublicAddOrder{.order_id = OrderId{1},
                                                 .side = Side::Sell,
                                                 .price = Price{101},
                                                 .quantity = Quantity{10}})}),
        accepted(
            "seq 2: order 1 is filled 4 of 10",
            submit(CommandSequence{2}, OrderId{2}, Side::Buy, Price{101},
                   Quantity{4}),
            {private_event(3, OrderAccepted{.order_id = OrderId{2},
                                            .side = Side::Buy,
                                            .price = Price{101},
                                            .quantity = Quantity{4},
                                            .tif = TimeInForce::Gtc}),
             private_event(4, OrderExecuted{.order_id = OrderId{1},
                                            .match_id = MatchId{1},
                                            .price = Price{101},
                                            .quantity = Quantity{4},
                                            .leaves = Quantity{6},
                                            .liquidity = Liquidity::Maker}),
             private_event(5, OrderExecuted{.order_id = OrderId{2},
                                            .match_id = MatchId{1},
                                            .price = Price{101},
                                            .quantity = Quantity{4},
                                            .leaves = Quantity{0},
                                            .liquidity = Liquidity::Taker}),
             public_event(6, PublicOrderExecuted{.order_id = OrderId{1},
                                                 .match_id = MatchId{1},
                                                 .quantity = Quantity{4}}),
             public_event(7, PublicTrade{.match_id = MatchId{1},
                                         .price = Price{101},
                                         .quantity = Quantity{4},
                                         .aggressor = Side::Buy})}),
        accepted(
            "seq 3: new leaves = 7 - filled 4",
            reduce(CommandSequence{3}, OrderId{1}, Quantity{7}),
            {private_event(8, OrderReduced{.order_id = OrderId{1},
                                           .new_total_quantity = Quantity{7},
                                           .leaves = Quantity{3},
                                           .removed_quantity = Quantity{3}}),
             public_event(
                 9, PublicOrderCanceled{.order_id = OrderId{1},
                                        .canceled_quantity = Quantity{3}})}),
        accepted(
            "seq 4: reduce to the filled quantity",
            reduce(CommandSequence{4}, OrderId{1}, Quantity{4}),
            {private_event(10, OrderReduced{.order_id = OrderId{1},
                                            .new_total_quantity = Quantity{4},
                                            .leaves = Quantity{0},
                                            .removed_quantity = Quantity{3}}),
             public_event(11, PublicOrderDeleted{.order_id = OrderId{1}})}),
        rejected("seq 5: order 1 is gone",
                 cancel(CommandSequence{5}, OrderId{1}),
                 cancel_rejected(12, CommandSequence{5}, OrderId{1},
                                 RejectReason::UnknownOrTerminalOrderId)),
        accepted("seq 6",
                 submit(CommandSequence{6}, OrderId{3}, Side::Buy, Price{99},
                        Quantity{5}),
                 {private_event(13, OrderAccepted{.order_id = OrderId{3},
                                                  .side = Side::Buy,
                                                  .price = Price{99},
                                                  .quantity = Quantity{5},
                                                  .tif = TimeInForce::Gtc}),
                  public_event(14, PublicAddOrder{.order_id = OrderId{3},
                                                  .side = Side::Buy,
                                                  .price = Price{99},
                                                  .quantity = Quantity{5}})}),
        accepted(
            "seq 7: order 3 is filled 2 of 5",
            submit(CommandSequence{7}, OrderId{4}, Side::Sell, Price{99},
                   Quantity{2}),
            {private_event(15, OrderAccepted{.order_id = OrderId{4},
                                             .side = Side::Sell,
                                             .price = Price{99},
                                             .quantity = Quantity{2},
                                             .tif = TimeInForce::Gtc}),
             private_event(16, OrderExecuted{.order_id = OrderId{3},
                                             .match_id = MatchId{2},
                                             .price = Price{99},
                                             .quantity = Quantity{2},
                                             .leaves = Quantity{3},
                                             .liquidity = Liquidity::Maker}),
             private_event(17, OrderExecuted{.order_id = OrderId{4},
                                             .match_id = MatchId{2},
                                             .price = Price{99},
                                             .quantity = Quantity{2},
                                             .leaves = Quantity{0},
                                             .liquidity = Liquidity::Taker}),
             public_event(18, PublicOrderExecuted{.order_id = OrderId{3},
                                                  .match_id = MatchId{2},
                                                  .quantity = Quantity{2}}),
             public_event(19, PublicTrade{.match_id = MatchId{2},
                                          .price = Price{99},
                                          .quantity = Quantity{2},
                                          .aggressor = Side::Sell})}),
        accepted(
            "seq 8: the canceled quantity is the leaves",
            cancel(CommandSequence{8}, OrderId{3}),
            {private_event(20, OrderCanceled{.order_id = OrderId{3},
                                             .canceled_quantity = Quantity{3},
                                             .reason = CancelReason::User}),
             public_event(21, PublicOrderDeleted{.order_id = OrderId{3}})}),
        accepted("seq 9",
                 submit(CommandSequence{9}, OrderId{5}, Side::Buy, Price{98},
                        Quantity{6}),
                 {private_event(22, OrderAccepted{.order_id = OrderId{5},
                                                  .side = Side::Buy,
                                                  .price = Price{98},
                                                  .quantity = Quantity{6},
                                                  .tif = TimeInForce::Gtc}),
                  public_event(23, PublicAddOrder{.order_id = OrderId{5},
                                                  .side = Side::Buy,
                                                  .price = Price{98},
                                                  .quantity = Quantity{6}})}),
        accepted(
            "seq 10: order 5 is filled 1 of 6",
            submit(CommandSequence{10}, OrderId{6}, Side::Sell, Price{98},
                   Quantity{1}),
            {private_event(24, OrderAccepted{.order_id = OrderId{6},
                                             .side = Side::Sell,
                                             .price = Price{98},
                                             .quantity = Quantity{1},
                                             .tif = TimeInForce::Gtc}),
             private_event(25, OrderExecuted{.order_id = OrderId{5},
                                             .match_id = MatchId{3},
                                             .price = Price{98},
                                             .quantity = Quantity{1},
                                             .leaves = Quantity{5},
                                             .liquidity = Liquidity::Maker}),
             private_event(26, OrderExecuted{.order_id = OrderId{6},
                                             .match_id = MatchId{3},
                                             .price = Price{98},
                                             .quantity = Quantity{1},
                                             .leaves = Quantity{0},
                                             .liquidity = Liquidity::Taker}),
             public_event(27, PublicOrderExecuted{.order_id = OrderId{5},
                                                  .match_id = MatchId{3},
                                                  .quantity = Quantity{1}}),
             public_event(28, PublicTrade{.match_id = MatchId{3},
                                          .price = Price{98},
                                          .quantity = Quantity{1},
                                          .aggressor = Side::Sell})}),
        accepted(
            "seq 11: PUB OrderReplaced carries the leaves, not the total",
            replace(CommandSequence{11}, OrderId{5}, OrderId{7}, Price{97},
                    Quantity{4}),
            {private_event(29, OrderReplaced{.old_order_id = OrderId{5},
                                             .new_order_id = OrderId{7},
                                             .price = Price{97},
                                             .new_total_quantity = Quantity{4},
                                             .leaves = Quantity{3}}),
             public_event(30, PublicOrderReplaced{.old_order_id = OrderId{5},
                                                  .new_order_id = OrderId{7},
                                                  .price = Price{97},
                                                  .quantity = Quantity{3}})}),
    };
    run_steps(venue, steps,
              {{"seq 2: order 1 is filled 4 of 10",
                "venue_core.state v1\n"
                "seq cmd=2 prio=2 event=8 match=2 phase=C\n"
                "L A 101 6 1\n"
                "O 1 6 4 10 1\n"},
               // Priorities: order 1 is 1, order 3 is 2, order 5 is 3,
               // order 7 is 4. Orders 2, 4 and 6 never rested.
               {"seq 11: PUB OrderReplaced carries the leaves, not the total",
                "venue_core.state v1\n"
                "seq cmd=11 prio=5 event=31 match=4 phase=C\n"
                "L B 97 3 1\n"
                "O 7 3 1 4 4\n"}});

    // Book after seq 11: bids 97: order 7 (total 4, filled 1, leaves 3).
    CHECK(venue.live_orders() == 1);
}

TEMPLATE_TEST_CASE("golden: trace 3a, every reject in continuous trading",
                   "[golden]", testing::Watched<testing::Oracle>,
                   testing::Watched<MapEngine>) {
    // docs/golden_traces.md, trace 3a. The default VenueConfig.
    TestType venue{golden_config()};
    const std::vector<Step> steps{
        // Part A: the book.
        accepted("seq 1",
                 submit(CommandSequence{1}, OrderId{1}, Side::Sell, Price{100},
                        Quantity{10}),
                 {private_event(1, OrderAccepted{.order_id = OrderId{1},
                                                 .side = Side::Sell,
                                                 .price = Price{100},
                                                 .quantity = Quantity{10},
                                                 .tif = TimeInForce::Gtc}),
                  public_event(2, PublicAddOrder{.order_id = OrderId{1},
                                                 .side = Side::Sell,
                                                 .price = Price{100},
                                                 .quantity = Quantity{10}})}),
        accepted(
            "seq 2",
            submit(CommandSequence{2}, OrderId{2}, Side::Buy, Price{100},
                   Quantity{4}),
            {private_event(3, OrderAccepted{.order_id = OrderId{2},
                                            .side = Side::Buy,
                                            .price = Price{100},
                                            .quantity = Quantity{4},
                                            .tif = TimeInForce::Gtc}),
             private_event(4, OrderExecuted{.order_id = OrderId{1},
                                            .match_id = MatchId{1},
                                            .price = Price{100},
                                            .quantity = Quantity{4},
                                            .leaves = Quantity{6},
                                            .liquidity = Liquidity::Maker}),
             private_event(5, OrderExecuted{.order_id = OrderId{2},
                                            .match_id = MatchId{1},
                                            .price = Price{100},
                                            .quantity = Quantity{4},
                                            .leaves = Quantity{0},
                                            .liquidity = Liquidity::Taker}),
             public_event(6, PublicOrderExecuted{.order_id = OrderId{1},
                                                 .match_id = MatchId{1},
                                                 .quantity = Quantity{4}}),
             public_event(7, PublicTrade{.match_id = MatchId{1},
                                         .price = Price{100},
                                         .quantity = Quantity{4},
                                         .aggressor = Side::Buy})}),
        accepted("seq 3",
                 submit(CommandSequence{3}, OrderId{3}, Side::Sell, Price{101},
                        Quantity{5}),
                 {private_event(8, OrderAccepted{.order_id = OrderId{3},
                                                 .side = Side::Sell,
                                                 .price = Price{101},
                                                 .quantity = Quantity{5},
                                                 .tif = TimeInForce::Gtc}),
                  public_event(9, PublicAddOrder{.order_id = OrderId{3},
                                                 .side = Side::Sell,
                                                 .price = Price{101},
                                                 .quantity = Quantity{5}})}),
        accepted(
            "seq 4", cancel(CommandSequence{4}, OrderId{3}),
            {private_event(10, OrderCanceled{.order_id = OrderId{3},
                                             .canceled_quantity = Quantity{5},
                                             .reason = CancelReason::User}),
             public_event(11, PublicOrderDeleted{.order_id = OrderId{3}})}),
        accepted("seq 5",
                 submit(CommandSequence{5}, OrderId{4}, Side::Sell, Price{100},
                        Quantity{3}),
                 {private_event(12, OrderAccepted{.order_id = OrderId{4},
                                                  .side = Side::Sell,
                                                  .price = Price{100},
                                                  .quantity = Quantity{3},
                                                  .tif = TimeInForce::Gtc}),
                  public_event(13, PublicAddOrder{.order_id = OrderId{4},
                                                  .side = Side::Sell,
                                                  .price = Price{100},
                                                  .quantity = Quantity{3}})}),
        accepted(
            "seq 6: order 4 is replaced, its ID is terminal",
            replace(CommandSequence{6}, OrderId{4}, OrderId{5}, Price{100},
                    Quantity{3}),
            {private_event(14, OrderReplaced{.old_order_id = OrderId{4},
                                             .new_order_id = OrderId{5},
                                             .price = Price{100},
                                             .new_total_quantity = Quantity{3},
                                             .leaves = Quantity{3}}),
             public_event(15, PublicOrderReplaced{.old_order_id = OrderId{4},
                                                  .new_order_id = OrderId{5},
                                                  .price = Price{100},
                                                  .quantity = Quantity{3}})}),
        accepted(
            "seq 7: min_price and max_order_quantity are valid",
            submit(CommandSequence{7}, OrderId{6}, Side::Buy, Price{1},
                   Quantity{1'000'000'000}),
            {private_event(16,
                           OrderAccepted{.order_id = OrderId{6},
                                         .side = Side::Buy,
                                         .price = Price{1},
                                         .quantity = Quantity{1'000'000'000},
                                         .tif = TimeInForce::Gtc}),
             public_event(
                 17, PublicAddOrder{.order_id = OrderId{6},
                                    .side = Side::Buy,
                                    .price = Price{1},
                                    .quantity = Quantity{1'000'000'000}})}),

        // Part B: SubmitLimit.
        rejected("seq 7 again: fails #1 to #4",
                 submit(CommandSequence{7}, OrderId{1}, Side::Buy, Price{0},
                        Quantity{0}, TimeInForce::Ioc),
                 order_rejected(18, CommandSequence{7}, OrderId{1},
                                RejectReason::NonMonotonicCommandSequence)),
        rejected("seq 8: fails #2 to #4, the ID of a filled order",
                 submit(CommandSequence{8}, OrderId{2}, Side::Buy, Price{0},
                        Quantity{0}),
                 order_rejected(19, CommandSequence{8}, OrderId{2},
                                RejectReason::DuplicateOrderId)),
        rejected("seq 9: the ID of a live order",
                 submit(CommandSequence{9}, OrderId{1}, Side::Buy, Price{100},
                        Quantity{1}),
                 order_rejected(20, CommandSequence{9}, OrderId{1},
                                RejectReason::DuplicateOrderId)),
        rejected("seq 10: the ID of a canceled order",
                 submit(CommandSequence{10}, OrderId{3}, Side::Sell, Price{101},
                        Quantity{5}),
                 order_rejected(21, CommandSequence{10}, OrderId{3},
                                RejectReason::DuplicateOrderId)),
        rejected("seq 11: the ID of a replaced order",
                 submit(CommandSequence{11}, OrderId{4}, Side::Sell, Price{100},
                        Quantity{3}),
                 order_rejected(22, CommandSequence{11}, OrderId{4},
                                RejectReason::DuplicateOrderId)),
        rejected("seq 12: fails #3 and #4",
                 submit(CommandSequence{12}, OrderId{7}, Side::Buy, Price{4097},
                        Quantity{0}),
                 order_rejected(23, CommandSequence{12}, OrderId{7},
                                RejectReason::InvalidPrice)),
        rejected("seq 13: below min_price",
                 submit(CommandSequence{13}, OrderId{7}, Side::Sell, Price{0},
                        Quantity{1}),
                 order_rejected(24, CommandSequence{13}, OrderId{7},
                                RejectReason::InvalidPrice)),
        rejected("seq 14: max_price is valid, the quantity is not",
                 submit(CommandSequence{14}, OrderId{7}, Side::Buy, Price{4096},
                        Quantity{1'000'000'001}),
                 order_rejected(25, CommandSequence{14}, OrderId{7},
                                RejectReason::InvalidQuantity)),
        rejected("seq 15: quantity 0",
                 submit(CommandSequence{15}, OrderId{7}, Side::Sell, Price{1},
                        Quantity{0}),
                 order_rejected(26, CommandSequence{15}, OrderId{7},
                                RejectReason::InvalidQuantity)),

        // Part C: Cancel.
        rejected("seq 2 (lower): fails #1 and #2",
                 cancel(CommandSequence{2}, OrderId{99}),
                 cancel_rejected(27, CommandSequence{2}, OrderId{99},
                                 RejectReason::NonMonotonicCommandSequence)),
        rejected("seq 16: an unknown ID",
                 cancel(CommandSequence{16}, OrderId{99}),
                 cancel_rejected(28, CommandSequence{16}, OrderId{99},
                                 RejectReason::UnknownOrTerminalOrderId)),
        rejected("seq 17: a filled order",
                 cancel(CommandSequence{17}, OrderId{2}),
                 cancel_rejected(29, CommandSequence{17}, OrderId{2},
                                 RejectReason::UnknownOrTerminalOrderId)),
        rejected("seq 18: a canceled order",
                 cancel(CommandSequence{18}, OrderId{3}),
                 cancel_rejected(30, CommandSequence{18}, OrderId{3},
                                 RejectReason::UnknownOrTerminalOrderId)),
        rejected("seq 19: a replaced order",
                 cancel(CommandSequence{19}, OrderId{4}),
                 cancel_rejected(31, CommandSequence{19}, OrderId{4},
                                 RejectReason::UnknownOrTerminalOrderId)),
        rejected("seq 19 again: a valid cancel",
                 cancel(CommandSequence{19}, OrderId{1}),
                 cancel_rejected(32, CommandSequence{19}, OrderId{1},
                                 RejectReason::NonMonotonicCommandSequence)),

        // Part D: Reduce. Order 1: total 10, filled 4, leaves 6.
        rejected("seq 19 again: fails #1 to #3",
                 reduce(CommandSequence{19}, OrderId{2}, Quantity{20}),
                 cancel_rejected(33, CommandSequence{19}, OrderId{2},
                                 RejectReason::NonMonotonicCommandSequence)),
        rejected("seq 20: fails #2 and #3, a filled order",
                 reduce(CommandSequence{20}, OrderId{2}, Quantity{20}),
                 cancel_rejected(34, CommandSequence{20}, OrderId{2},
                                 RejectReason::UnknownOrTerminalOrderId)),
        rejected("seq 21: up",
                 reduce(CommandSequence{21}, OrderId{1}, Quantity{11}),
                 cancel_rejected(35, CommandSequence{21}, OrderId{1},
                                 RejectReason::InvalidReduction)),
        rejected("seq 22: the same total",
                 reduce(CommandSequence{22}, OrderId{1}, Quantity{10}),
                 cancel_rejected(36, CommandSequence{22}, OrderId{1},
                                 RejectReason::InvalidReduction)),
        rejected("seq 23: below the filled quantity",
                 reduce(CommandSequence{23}, OrderId{1}, Quantity{3}),
                 cancel_rejected(37, CommandSequence{23}, OrderId{1},
                                 RejectReason::InvalidReduction)),
        rejected("seq 23 again: a valid reduce",
                 reduce(CommandSequence{23}, OrderId{1}, Quantity{8}),
                 cancel_rejected(38, CommandSequence{23}, OrderId{1},
                                 RejectReason::NonMonotonicCommandSequence)),

        // Part E: Replace. Old order 1: Sell @ 100, total 10, filled 4.
        rejected(
            "seq 23 again: fails #1 to #5",
            replace(CommandSequence{23}, OrderId{3}, OrderId{1}, Price{0},
                    Quantity{0}),
            replace_rejected(39, CommandSequence{23}, OrderId{3}, OrderId{1},
                             RejectReason::NonMonotonicCommandSequence)),
        rejected(
            "seq 24: fails #2 to #5, a canceled order",
            replace(CommandSequence{24}, OrderId{3}, OrderId{1}, Price{0},
                    Quantity{0}),
            replace_rejected(40, CommandSequence{24}, OrderId{3}, OrderId{1},
                             RejectReason::UnknownOrTerminalOrderId)),
        rejected(
            "seq 25: a replaced order",
            replace(CommandSequence{25}, OrderId{4}, OrderId{7}, Price{100},
                    Quantity{3}),
            replace_rejected(41, CommandSequence{25}, OrderId{4}, OrderId{7},
                             RejectReason::UnknownOrTerminalOrderId)),
        rejected(
            "seq 26: fails #3 to #6, the ID of a filled order",
            replace(CommandSequence{26}, OrderId{1}, OrderId{2}, Price{0},
                    Quantity{0}),
            replace_rejected(42, CommandSequence{26}, OrderId{1}, OrderId{2},
                             RejectReason::DuplicateReplacementId)),
        rejected(
            "seq 27: the new ID is the old ID",
            replace(CommandSequence{27}, OrderId{1}, OrderId{1}, Price{100},
                    Quantity{10}),
            replace_rejected(43, CommandSequence{27}, OrderId{1}, OrderId{1},
                             RejectReason::DuplicateReplacementId)),
        rejected("seq 28: fails #4 to #6",
                 replace(CommandSequence{28}, OrderId{1}, OrderId{7},
                         Price{4097}, Quantity{0}),
                 replace_rejected(44, CommandSequence{28}, OrderId{1},
                                  OrderId{7}, RejectReason::InvalidPrice)),
        rejected("seq 29: below min_price",
                 replace(CommandSequence{29}, OrderId{1}, OrderId{7}, Price{0},
                         Quantity{10}),
                 replace_rejected(45, CommandSequence{29}, OrderId{1},
                                  OrderId{7}, RejectReason::InvalidPrice)),
        rejected("seq 30: fails #5 and #6",
                 replace(CommandSequence{30}, OrderId{1}, OrderId{7},
                         Price{100}, Quantity{0}),
                 replace_rejected(46, CommandSequence{30}, OrderId{1},
                                  OrderId{7}, RejectReason::InvalidQuantity)),
        rejected("seq 31: above max_order_quantity",
                 replace(CommandSequence{31}, OrderId{1}, OrderId{7},
                         Price{100}, Quantity{1'000'000'001}),
                 replace_rejected(47, CommandSequence{31}, OrderId{1},
                                  OrderId{7}, RejectReason::InvalidQuantity)),
        rejected(
            "seq 32: the total equals the filled quantity",
            replace(CommandSequence{32}, OrderId{1}, OrderId{7}, Price{100},
                    Quantity{4}),
            replace_rejected(48, CommandSequence{32}, OrderId{1}, OrderId{7},
                             RejectReason::ReplacementBelowFilledQuantity)),
        rejected(
            "seq 33: the total is below the filled quantity",
            replace(CommandSequence{33}, OrderId{1}, OrderId{7}, Price{100},
                    Quantity{3}),
            replace_rejected(49, CommandSequence{33}, OrderId{1}, OrderId{7},
                             RejectReason::ReplacementBelowFilledQuantity)),
        rejected(
            "seq 33 again: a valid replace",
            replace(CommandSequence{33}, OrderId{1}, OrderId{7}, Price{100},
                    Quantity{10}),
            replace_rejected(50, CommandSequence{33}, OrderId{1}, OrderId{7},
                             RejectReason::NonMonotonicCommandSequence)),

        // Part F: Uncross.
        rejected("seq 33 again: fails #1 to #3",
                 uncross(CommandSequence{33}, Price{0}),
                 control_rejected(51, CommandSequence{33},
                                  RejectReason::NonMonotonicCommandSequence)),
        rejected("seq 34: fails #2 and #3",
                 uncross(CommandSequence{34}, Price{0}),
                 control_rejected(52, CommandSequence{34},
                                  RejectReason::NotInAuction)),

        // Part G: the proof that no reject changed the book.
        accepted(
            "seq 35: ID 7 is free, order 1 keeps leaves 6 and its place",
            submit(CommandSequence{35}, OrderId{7}, Side::Buy, Price{4096},
                   Quantity{9}),
            {private_event(53, OrderAccepted{.order_id = OrderId{7},
                                             .side = Side::Buy,
                                             .price = Price{4096},
                                             .quantity = Quantity{9},
                                             .tif = TimeInForce::Gtc}),
             private_event(54, OrderExecuted{.order_id = OrderId{1},
                                             .match_id = MatchId{2},
                                             .price = Price{100},
                                             .quantity = Quantity{6},
                                             .leaves = Quantity{0},
                                             .liquidity = Liquidity::Maker}),
             private_event(55, OrderExecuted{.order_id = OrderId{7},
                                             .match_id = MatchId{2},
                                             .price = Price{100},
                                             .quantity = Quantity{6},
                                             .leaves = Quantity{3},
                                             .liquidity = Liquidity::Taker}),
             public_event(56, PublicOrderExecuted{.order_id = OrderId{1},
                                                  .match_id = MatchId{2},
                                                  .quantity = Quantity{6}}),
             public_event(57, PublicTrade{.match_id = MatchId{2},
                                          .price = Price{100},
                                          .quantity = Quantity{6},
                                          .aggressor = Side::Buy}),
             private_event(58, OrderExecuted{.order_id = OrderId{5},
                                             .match_id = MatchId{3},
                                             .price = Price{100},
                                             .quantity = Quantity{3},
                                             .leaves = Quantity{0},
                                             .liquidity = Liquidity::Maker}),
             private_event(59, OrderExecuted{.order_id = OrderId{7},
                                             .match_id = MatchId{3},
                                             .price = Price{100},
                                             .quantity = Quantity{3},
                                             .leaves = Quantity{0},
                                             .liquidity = Liquidity::Taker}),
             public_event(60, PublicOrderExecuted{.order_id = OrderId{5},
                                                  .match_id = MatchId{3},
                                                  .quantity = Quantity{3}}),
             public_event(61, PublicTrade{.match_id = MatchId{3},
                                          .price = Price{100},
                                          .quantity = Quantity{3},
                                          .aggressor = Side::Buy})}),
    };
    run_steps(venue, steps);

    // Book after seq 35: bids 1: order 6. No ask.
    CHECK(venue.live_orders() == 1);
}

TEMPLATE_TEST_CASE("golden: trace 3b, rejects under strictly increasing IDs",
                   "[golden]", testing::Watched<testing::Oracle>,
                   testing::Watched<MapEngine>) {
    // docs/golden_traces.md, trace 3b.
    TestType venue{
        golden_config(VenueConfig{.id_policy = IdPolicy::StrictlyIncreasing})};
    const std::vector<Step> steps{
        accepted("seq 1",
                 submit(CommandSequence{1}, OrderId{10}, Side::Sell, Price{100},
                        Quantity{5}),
                 {private_event(1, OrderAccepted{.order_id = OrderId{10},
                                                 .side = Side::Sell,
                                                 .price = Price{100},
                                                 .quantity = Quantity{5},
                                                 .tif = TimeInForce::Gtc}),
                  public_event(2, PublicAddOrder{.order_id = OrderId{10},
                                                 .side = Side::Sell,
                                                 .price = Price{100},
                                                 .quantity = Quantity{5}})}),
        rejected("seq 2: equal to the highest ID",
                 submit(CommandSequence{2}, OrderId{10}, Side::Sell, Price{100},
                        Quantity{5}),
                 order_rejected(3, CommandSequence{2}, OrderId{10},
                                RejectReason::NonIncreasingOrderId)),
        rejected("seq 3: fails #2 to #4, an ID never used but lower",
                 submit(CommandSequence{3}, OrderId{7}, Side::Buy, Price{0},
                        Quantity{0}),
                 order_rejected(4, CommandSequence{3}, OrderId{7},
                                RejectReason::NonIncreasingOrderId)),
        rejected(
            "seq 4: the new ID is the old ID",
            replace(CommandSequence{4}, OrderId{10}, OrderId{10}, Price{100},
                    Quantity{5}),
            replace_rejected(5, CommandSequence{4}, OrderId{10}, OrderId{10},
                             RejectReason::NonIncreasingOrderId)),
        rejected(
            "seq 5: fails #3 to #6",
            replace(CommandSequence{5}, OrderId{10}, OrderId{8}, Price{0},
                    Quantity{0}),
            replace_rejected(6, CommandSequence{5}, OrderId{10}, OrderId{8},
                             RejectReason::NonIncreasingOrderId)),
        rejected("seq 6: ID 12 passes, the price does not",
                 replace(CommandSequence{6}, OrderId{10}, OrderId{12},
                         Price{4097}, Quantity{5}),
                 replace_rejected(7, CommandSequence{6}, OrderId{10},
                                  OrderId{12}, RejectReason::InvalidPrice)),
        accepted("seq 7: the rejected replace did not move the highest ID",
                 submit(CommandSequence{7}, OrderId{11}, Side::Sell, Price{101},
                        Quantity{1}),
                 {private_event(8, OrderAccepted{.order_id = OrderId{11},
                                                 .side = Side::Sell,
                                                 .price = Price{101},
                                                 .quantity = Quantity{1},
                                                 .tif = TimeInForce::Gtc}),
                  public_event(9, PublicAddOrder{.order_id = OrderId{11},
                                                 .side = Side::Sell,
                                                 .price = Price{101},
                                                 .quantity = Quantity{1}})}),
        accepted(
            "seq 8",
            replace(CommandSequence{8}, OrderId{10}, OrderId{12}, Price{100},
                    Quantity{5}),
            {private_event(10, OrderReplaced{.old_order_id = OrderId{10},
                                             .new_order_id = OrderId{12},
                                             .price = Price{100},
                                             .new_total_quantity = Quantity{5},
                                             .leaves = Quantity{5}}),
             public_event(11, PublicOrderReplaced{.old_order_id = OrderId{10},
                                                  .new_order_id = OrderId{12},
                                                  .price = Price{100},
                                                  .quantity = Quantity{5}})}),
        rejected("seq 9: the new ID of a replace is an accepted ID",
                 submit(CommandSequence{9}, OrderId{12}, Side::Sell, Price{102},
                        Quantity{1}),
                 order_rejected(12, CommandSequence{9}, OrderId{12},
                                RejectReason::NonIncreasingOrderId)),
        rejected("seq 10: the replaced ID is terminal",
                 submit(CommandSequence{10}, OrderId{10}, Side::Sell,
                        Price{102}, Quantity{1}),
                 order_rejected(13, CommandSequence{10}, OrderId{10},
                                RejectReason::NonIncreasingOrderId)),
    };
    run_steps(venue, steps);

    // Book after seq 10: asks 100: order 12 (5); 101: order 11 (1).
    CHECK(venue.live_orders() == 2);
}

TEMPLATE_TEST_CASE("golden: trace 3c, rejects in the pre-open auction",
                   "[golden]", testing::Watched<testing::Oracle>,
                   testing::Watched<MapEngine>) {
    // docs/golden_traces.md, trace 3c.
    TestType venue{golden_config(VenueConfig{.start_in_auction = true})};
    const std::vector<Step> steps{
        rejected("seq 1: fails #4 and #5",
                 submit(CommandSequence{1}, OrderId{1}, Side::Buy, Price{100},
                        Quantity{0}, TimeInForce::Ioc),
                 order_rejected(1, CommandSequence{1}, OrderId{1},
                                RejectReason::InvalidQuantity)),
        rejected("seq 2: IOC in the auction",
                 submit(CommandSequence{2}, OrderId{1}, Side::Buy, Price{100},
                        Quantity{5}, TimeInForce::Ioc),
                 order_rejected(2, CommandSequence{2}, OrderId{1},
                                RejectReason::IocInAuction)),
        accepted("seq 3: GTC is valid in the auction",
                 submit(CommandSequence{3}, OrderId{1}, Side::Buy, Price{100},
                        Quantity{5}),
                 {private_event(3, OrderAccepted{.order_id = OrderId{1},
                                                 .side = Side::Buy,
                                                 .price = Price{100},
                                                 .quantity = Quantity{5},
                                                 .tif = TimeInForce::Gtc}),
                  public_event(4, PublicAddOrder{.order_id = OrderId{1},
                                                 .side = Side::Buy,
                                                 .price = Price{100},
                                                 .quantity = Quantity{5}})}),
        rejected("seq 4: fails #5 to #7",
                 replace(CommandSequence{4}, OrderId{1}, OrderId{2}, Price{100},
                         Quantity{0}, TimeInForce::Ioc),
                 replace_rejected(5, CommandSequence{4}, OrderId{1}, OrderId{2},
                                  RejectReason::InvalidQuantity)),
        rejected("seq 5: IOC in the auction",
                 replace(CommandSequence{5}, OrderId{1}, OrderId{2}, Price{100},
                         Quantity{5}, TimeInForce::Ioc),
                 replace_rejected(6, CommandSequence{5}, OrderId{1}, OrderId{2},
                                  RejectReason::IocInAuction)),
        rejected("seq 6: below min_price",
                 uncross(CommandSequence{6}, Price{0}),
                 control_rejected(7, CommandSequence{6},
                                  RejectReason::InvalidPrice)),
        rejected("seq 7: above max_price",
                 uncross(CommandSequence{7}, Price{4097}),
                 control_rejected(8, CommandSequence{7},
                                  RejectReason::InvalidPrice)),
        rejected("seq 7 again: a valid uncross",
                 uncross(CommandSequence{7}, Price{100}),
                 control_rejected(9, CommandSequence{7},
                                  RejectReason::NonMonotonicCommandSequence)),
        rejected("seq 8: still in the auction",
                 submit(CommandSequence{8}, OrderId{2}, Side::Sell, Price{100},
                        Quantity{5}, TimeInForce::Ioc),
                 order_rejected(10, CommandSequence{8}, OrderId{2},
                                RejectReason::IocInAuction)),
    };
    run_steps(venue, steps,
              {{"seq 8: still in the auction",
                "venue_core.state v1\n"
                "seq cmd=8 prio=2 event=11 match=1 phase=P\n"
                "L B 100 5 1\n"
                "O 1 5 0 5 1\n"}});

    // Book after seq 8: bids 100: order 1 (5).
    CHECK(venue.live_orders() == 1);
}

TEMPLATE_TEST_CASE("golden: trace 3d, the pre-open auction does not match",
                   "[golden]", testing::Watched<testing::Oracle>,
                   testing::Watched<MapEngine>) {
    // docs/golden_traces.md, trace 3d.
    TestType venue{golden_config(VenueConfig{.start_in_auction = true})};
    const std::vector<Step> steps{
        accepted("seq 1: rests",
                 submit(CommandSequence{1}, OrderId{1}, Side::Sell, Price{100},
                        Quantity{10}),
                 {private_event(1, OrderAccepted{.order_id = OrderId{1},
                                                 .side = Side::Sell,
                                                 .price = Price{100},
                                                 .quantity = Quantity{10},
                                                 .tif = TimeInForce::Gtc}),
                  public_event(2, PublicAddOrder{.order_id = OrderId{1},
                                                 .side = Side::Sell,
                                                 .price = Price{100},
                                                 .quantity = Quantity{10}})}),
        accepted("seq 2: crosses the ask but does not match",
                 submit(CommandSequence{2}, OrderId{2}, Side::Buy, Price{101},
                        Quantity{10}),
                 {private_event(3, OrderAccepted{.order_id = OrderId{2},
                                                 .side = Side::Buy,
                                                 .price = Price{101},
                                                 .quantity = Quantity{10},
                                                 .tif = TimeInForce::Gtc}),
                  public_event(4, PublicAddOrder{.order_id = OrderId{2},
                                                 .side = Side::Buy,
                                                 .price = Price{101},
                                                 .quantity = Quantity{10}})}),
        accepted(
            "seq 3: replace inside the bid uses step 3",
            replace(CommandSequence{3}, OrderId{1}, OrderId{3}, Price{99},
                    Quantity{10}),
            {private_event(5, OrderReplaced{.old_order_id = OrderId{1},
                                            .new_order_id = OrderId{3},
                                            .price = Price{99},
                                            .new_total_quantity = Quantity{10},
                                            .leaves = Quantity{10}}),
             public_event(6, PublicOrderReplaced{.old_order_id = OrderId{1},
                                                 .new_order_id = OrderId{3},
                                                 .price = Price{99},
                                                 .quantity = Quantity{10}})}),
    };
    run_steps(venue, steps,
              {{"seq 3: replace inside the bid uses step 3",
                // In pre-open the book can cross: bid 101 > ask 99.
                "venue_core.state v1\n"
                "seq cmd=3 prio=4 event=7 match=1 phase=P\n"
                "L B 101 10 1\n"
                "O 2 10 0 10 2\n"
                "L A 99 10 1\n"
                "O 3 10 0 10 3\n"}});
    CHECK(venue.live_orders() == 2);
}

TEMPLATE_TEST_CASE("golden: trace 3e, every SubmitLimit reject (continuous)",
                   "[golden]", testing::Watched<testing::Oracle>,
                   testing::Watched<MapEngine>) {
    // docs/golden_traces.md, trace 3e (a).
    TestType venue{golden_config()};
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
    run_steps(venue, steps,
              {{"seq 11: #2, the ID of a filled order",
                // The two collar limits and the maximum quantity.
                "venue_core.state v1\n"
                "seq cmd=11 prio=4 event=21 match=2 phase=C\n"
                "L B 1 1 1\n"
                "O 3 1 0 1 2\n"
                "L A 4096 1000000000 1\n"
                "O 4 1000000000 0 1000000000 3\n"}});
    CHECK(venue.live_orders() == 2);
}

TEMPLATE_TEST_CASE("golden: trace 3e, every SubmitLimit reject (pre-open)",
                   "[golden]", testing::Watched<testing::Oracle>,
                   testing::Watched<MapEngine>) {
    // docs/golden_traces.md, trace 3e (b).
    TestType venue{golden_config(VenueConfig{.start_in_auction = true})};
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
    run_steps(venue, steps,
              {{"seq 3: GTC rests; ID 1 is still fresh",
                "venue_core.state v1\n"
                "seq cmd=3 prio=2 event=5 match=1 phase=P\n"
                "L B 100 5 1\n"
                "O 1 5 0 5 1\n"}});
    CHECK(venue.live_orders() == 1);
}

TEMPLATE_TEST_CASE(
    "golden: trace 3e, every SubmitLimit reject (strictly increasing)",
    "[golden]", testing::Watched<testing::Oracle>,
    testing::Watched<MapEngine>) {
    // docs/golden_traces.md, trace 3e (c).
    TestType venue{
        golden_config(VenueConfig{.id_policy = IdPolicy::StrictlyIncreasing})};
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
    run_steps(venue, steps,
              {{"seq 5: 11 > 10; the rejected 20 did not move the mark",
                "venue_core.state v1\n"
                "seq cmd=5 prio=3 event=8 match=1 phase=C\n"
                "L B 100 2 2\n"
                "O 10 1 0 1 1\n"
                "O 11 1 0 1 2\n"}});
    CHECK(venue.live_orders() == 2);
}

TEMPLATE_TEST_CASE("golden: trace 4, a replace that can trade", "[golden]",
                   testing::Watched<testing::Oracle>,
                   testing::Watched<MapEngine>) {
    // docs/golden_traces.md, trace 4. The default VenueConfig.
    TestType venue{golden_config()};
    const std::vector<Step> steps{
        accepted("seq 1",
                 submit(CommandSequence{1}, OrderId{1}, Side::Sell, Price{102},
                        Quantity{4}),
                 {private_event(1, OrderAccepted{.order_id = OrderId{1},
                                                 .side = Side::Sell,
                                                 .price = Price{102},
                                                 .quantity = Quantity{4},
                                                 .tif = TimeInForce::Gtc}),
                  public_event(2, PublicAddOrder{.order_id = OrderId{1},
                                                 .side = Side::Sell,
                                                 .price = Price{102},
                                                 .quantity = Quantity{4}})}),
        accepted("seq 2",
                 submit(CommandSequence{2}, OrderId{2}, Side::Sell, Price{103},
                        Quantity{3}),
                 {private_event(3, OrderAccepted{.order_id = OrderId{2},
                                                 .side = Side::Sell,
                                                 .price = Price{103},
                                                 .quantity = Quantity{3},
                                                 .tif = TimeInForce::Gtc}),
                  public_event(4, PublicAddOrder{.order_id = OrderId{2},
                                                 .side = Side::Sell,
                                                 .price = Price{103},
                                                 .quantity = Quantity{3}})}),
        accepted("seq 3",
                 submit(CommandSequence{3}, OrderId{3}, Side::Buy, Price{100},
                        Quantity{6}),
                 {private_event(5, OrderAccepted{.order_id = OrderId{3},
                                                 .side = Side::Buy,
                                                 .price = Price{100},
                                                 .quantity = Quantity{6},
                                                 .tif = TimeInForce::Gtc}),
                  public_event(6, PublicAddOrder{.order_id = OrderId{3},
                                                 .side = Side::Buy,
                                                 .price = Price{100},
                                                 .quantity = Quantity{6}})}),
        accepted(
            "seq 4: order 3 is filled 2 of 6",
            submit(CommandSequence{4}, OrderId{4}, Side::Sell, Price{100},
                   Quantity{2}),
            {private_event(7, OrderAccepted{.order_id = OrderId{4},
                                            .side = Side::Sell,
                                            .price = Price{100},
                                            .quantity = Quantity{2},
                                            .tif = TimeInForce::Gtc}),
             private_event(8, OrderExecuted{.order_id = OrderId{3},
                                            .match_id = MatchId{1},
                                            .price = Price{100},
                                            .quantity = Quantity{2},
                                            .leaves = Quantity{4},
                                            .liquidity = Liquidity::Maker}),
             private_event(9, OrderExecuted{.order_id = OrderId{4},
                                            .match_id = MatchId{1},
                                            .price = Price{100},
                                            .quantity = Quantity{2},
                                            .leaves = Quantity{0},
                                            .liquidity = Liquidity::Taker}),
             public_event(10, PublicOrderExecuted{.order_id = OrderId{3},
                                                  .match_id = MatchId{1},
                                                  .quantity = Quantity{2}}),
             public_event(11, PublicTrade{.match_id = MatchId{1},
                                          .price = Price{100},
                                          .quantity = Quantity{2},
                                          .aggressor = Side::Sell})}),
        accepted(
            "seq 5: GTC replace sweeps two asks, the remainder rests",
            replace(CommandSequence{5}, OrderId{3}, OrderId{5}, Price{103},
                    Quantity{10}),
            {private_event(12, OrderReplaced{.old_order_id = OrderId{3},
                                             .new_order_id = OrderId{5},
                                             .price = Price{103},
                                             .new_total_quantity = Quantity{10},
                                             .leaves = Quantity{8}}),
             public_event(13, PublicOrderDeleted{.order_id = OrderId{3}}),
             private_event(14, OrderExecuted{.order_id = OrderId{1},
                                             .match_id = MatchId{2},
                                             .price = Price{102},
                                             .quantity = Quantity{4},
                                             .leaves = Quantity{0},
                                             .liquidity = Liquidity::Maker}),
             private_event(15, OrderExecuted{.order_id = OrderId{5},
                                             .match_id = MatchId{2},
                                             .price = Price{102},
                                             .quantity = Quantity{4},
                                             .leaves = Quantity{4},
                                             .liquidity = Liquidity::Taker}),
             public_event(16, PublicOrderExecuted{.order_id = OrderId{1},
                                                  .match_id = MatchId{2},
                                                  .quantity = Quantity{4}}),
             public_event(17, PublicTrade{.match_id = MatchId{2},
                                          .price = Price{102},
                                          .quantity = Quantity{4},
                                          .aggressor = Side::Buy}),
             private_event(18, OrderExecuted{.order_id = OrderId{2},
                                             .match_id = MatchId{3},
                                             .price = Price{103},
                                             .quantity = Quantity{3},
                                             .leaves = Quantity{0},
                                             .liquidity = Liquidity::Maker}),
             private_event(19, OrderExecuted{.order_id = OrderId{5},
                                             .match_id = MatchId{3},
                                             .price = Price{103},
                                             .quantity = Quantity{3},
                                             .leaves = Quantity{1},
                                             .liquidity = Liquidity::Taker}),
             public_event(20, PublicOrderExecuted{.order_id = OrderId{2},
                                                  .match_id = MatchId{3},
                                                  .quantity = Quantity{3}}),
             public_event(21, PublicTrade{.match_id = MatchId{3},
                                          .price = Price{103},
                                          .quantity = Quantity{3},
                                          .aggressor = Side::Buy}),
             public_event(22, PublicAddOrder{.order_id = OrderId{5},
                                             .side = Side::Buy,
                                             .price = Price{103},
                                             .quantity = Quantity{1}})}),
        accepted(
            "seq 6: IOC replace that cannot trade",
            replace(CommandSequence{6}, OrderId{5}, OrderId{6}, Price{101},
                    Quantity{12}, TimeInForce::Ioc),
            {private_event(23, OrderReplaced{.old_order_id = OrderId{5},
                                             .new_order_id = OrderId{6},
                                             .price = Price{101},
                                             .new_total_quantity = Quantity{12},
                                             .leaves = Quantity{3}}),
             public_event(24, PublicOrderDeleted{.order_id = OrderId{5}}),
             private_event(
                 25, OrderCanceled{.order_id = OrderId{6},
                                   .canceled_quantity = Quantity{3},
                                   .reason = CancelReason::IocRemainder})}),
        accepted("seq 7",
                 submit(CommandSequence{7}, OrderId{7}, Side::Buy, Price{98},
                        Quantity{5}),
                 {private_event(26, OrderAccepted{.order_id = OrderId{7},
                                                  .side = Side::Buy,
                                                  .price = Price{98},
                                                  .quantity = Quantity{5},
                                                  .tif = TimeInForce::Gtc}),
                  public_event(27, PublicAddOrder{.order_id = OrderId{7},
                                                  .side = Side::Buy,
                                                  .price = Price{98},
                                                  .quantity = Quantity{5}})}),
        accepted("seq 8",
                 submit(CommandSequence{8}, OrderId{8}, Side::Sell, Price{99},
                        Quantity{2}),
                 {private_event(28, OrderAccepted{.order_id = OrderId{8},
                                                  .side = Side::Sell,
                                                  .price = Price{99},
                                                  .quantity = Quantity{2},
                                                  .tif = TimeInForce::Gtc}),
                  public_event(29, PublicAddOrder{.order_id = OrderId{8},
                                                  .side = Side::Sell,
                                                  .price = Price{99},
                                                  .quantity = Quantity{2}})}),
        accepted("seq 9",
                 submit(CommandSequence{9}, OrderId{9}, Side::Buy, Price{97},
                        Quantity{3}),
                 {private_event(30, OrderAccepted{.order_id = OrderId{9},
                                                  .side = Side::Buy,
                                                  .price = Price{97},
                                                  .quantity = Quantity{3},
                                                  .tif = TimeInForce::Gtc}),
                  public_event(31, PublicAddOrder{.order_id = OrderId{9},
                                                  .side = Side::Buy,
                                                  .price = Price{97},
                                                  .quantity = Quantity{3}})}),
        accepted(
            "seq 10: GTC replace fills completely, never public",
            replace(CommandSequence{10}, OrderId{8}, OrderId{10}, Price{98},
                    Quantity{3}),
            {private_event(32, OrderReplaced{.old_order_id = OrderId{8},
                                             .new_order_id = OrderId{10},
                                             .price = Price{98},
                                             .new_total_quantity = Quantity{3},
                                             .leaves = Quantity{3}}),
             public_event(33, PublicOrderDeleted{.order_id = OrderId{8}}),
             private_event(34, OrderExecuted{.order_id = OrderId{7},
                                             .match_id = MatchId{4},
                                             .price = Price{98},
                                             .quantity = Quantity{3},
                                             .leaves = Quantity{2},
                                             .liquidity = Liquidity::Maker}),
             private_event(35, OrderExecuted{.order_id = OrderId{10},
                                             .match_id = MatchId{4},
                                             .price = Price{98},
                                             .quantity = Quantity{3},
                                             .leaves = Quantity{0},
                                             .liquidity = Liquidity::Taker}),
             public_event(36, PublicOrderExecuted{.order_id = OrderId{7},
                                                  .match_id = MatchId{4},
                                                  .quantity = Quantity{3}}),
             public_event(37, PublicTrade{.match_id = MatchId{4},
                                          .price = Price{98},
                                          .quantity = Quantity{3},
                                          .aggressor = Side::Sell})}),
        accepted("seq 11",
                 submit(CommandSequence{11}, OrderId{11}, Side::Sell,
                        Price{101}, Quantity{1}),
                 {private_event(38, OrderAccepted{.order_id = OrderId{11},
                                                  .side = Side::Sell,
                                                  .price = Price{101},
                                                  .quantity = Quantity{1},
                                                  .tif = TimeInForce::Gtc}),
                  public_event(39, PublicAddOrder{.order_id = OrderId{11},
                                                  .side = Side::Sell,
                                                  .price = Price{101},
                                                  .quantity = Quantity{1}})}),
        accepted(
            "seq 12: IOC replace sweeps two bids, the remainder is canceled",
            replace(CommandSequence{12}, OrderId{11}, OrderId{12}, Price{97},
                    Quantity{7}, TimeInForce::Ioc),
            {private_event(40, OrderReplaced{.old_order_id = OrderId{11},
                                             .new_order_id = OrderId{12},
                                             .price = Price{97},
                                             .new_total_quantity = Quantity{7},
                                             .leaves = Quantity{7}}),
             public_event(41, PublicOrderDeleted{.order_id = OrderId{11}}),
             private_event(42, OrderExecuted{.order_id = OrderId{7},
                                             .match_id = MatchId{5},
                                             .price = Price{98},
                                             .quantity = Quantity{2},
                                             .leaves = Quantity{0},
                                             .liquidity = Liquidity::Maker}),
             private_event(43, OrderExecuted{.order_id = OrderId{12},
                                             .match_id = MatchId{5},
                                             .price = Price{98},
                                             .quantity = Quantity{2},
                                             .leaves = Quantity{5},
                                             .liquidity = Liquidity::Taker}),
             public_event(44, PublicOrderExecuted{.order_id = OrderId{7},
                                                  .match_id = MatchId{5},
                                                  .quantity = Quantity{2}}),
             public_event(45, PublicTrade{.match_id = MatchId{5},
                                          .price = Price{98},
                                          .quantity = Quantity{2},
                                          .aggressor = Side::Sell}),
             private_event(46, OrderExecuted{.order_id = OrderId{9},
                                             .match_id = MatchId{6},
                                             .price = Price{97},
                                             .quantity = Quantity{3},
                                             .leaves = Quantity{0},
                                             .liquidity = Liquidity::Maker}),
             private_event(47, OrderExecuted{.order_id = OrderId{12},
                                             .match_id = MatchId{6},
                                             .price = Price{97},
                                             .quantity = Quantity{3},
                                             .leaves = Quantity{2},
                                             .liquidity = Liquidity::Taker}),
             public_event(48, PublicOrderExecuted{.order_id = OrderId{9},
                                                  .match_id = MatchId{6},
                                                  .quantity = Quantity{3}}),
             public_event(49, PublicTrade{.match_id = MatchId{6},
                                          .price = Price{97},
                                          .quantity = Quantity{3},
                                          .aggressor = Side::Sell}),
             private_event(
                 50, OrderCanceled{.order_id = OrderId{12},
                                   .canceled_quantity = Quantity{2},
                                   .reason = CancelReason::IocRemainder})}),
    };
    run_steps(
        venue, steps,
        {{"seq 5: GTC replace sweeps two asks, the remainder rests",
          // Order 5 keeps filled 2 of order 3 and gets 7 more.
          "venue_core.state v1\n"
          "seq cmd=5 prio=5 event=23 match=4 phase=C\n"
          "L B 103 1 1\n"
          "O 5 1 9 10 4\n"},
         {"seq 10: GTC replace fills completely, never public",
          "venue_core.state v1\n"
          "seq cmd=10 prio=8 event=38 match=5 phase=C\n"
          "L B 98 2 1\n"
          "O 7 2 3 5 5\n"
          "L B 97 3 1\n"
          "O 9 3 0 3 7\n"},
         // Priorities 1 to 8 went to orders 1, 2, 3, 5, 7, 8, 9
         // and 11. Orders 4, 6, 10 and 12 never rested.
         {"seq 12: IOC replace sweeps two bids, the remainder is canceled",
          "venue_core.state v1\n"
          "seq cmd=12 prio=9 event=51 match=7 phase=C\n"}});

    // Book after seq 12: empty.
    CHECK(venue.live_orders() == 0);
}
