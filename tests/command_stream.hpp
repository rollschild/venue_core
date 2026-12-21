// A seeded stream of venue commands (the state tests; later venue_tools gen).
// A new order gets a new, higher ID. Cancel, Reduce and Replace use one of the
// recent IDs. The prices come from a narrow band. Thus most commands rest,
// trade, or find a live order, under each ID policy.
#ifndef VENUE_CORE_TESTS_COMMAND_STREAM_HPP
#define VENUE_CORE_TESTS_COMMAND_STREAM_HPP

#include <cstdint>
#include <venue_core/messages.hpp>
#include <venue_core/types.hpp>

#include "line_gen.hpp"

namespace venue_core::testing {

struct StreamShape {
    std::uint64_t recent_ids{32};    // the IDs that Cancel and Reduce use
    std::int64_t low_price{95};      // prices low_price to
    std::uint64_t price_band{11};    //   low_price + price_band - 1
    std::uint64_t max_quantity{20};  // quantities 1 to max_quantity
};

class CommandStream {
   public:
    explicit CommandStream(std::uint64_t seed, StreamShape shape = {})
        : rng_{seed}, shape_{shape} {}

    // Of 20 commands: 12 SubmitLimit, 3 Cancel, 2 Reduce, 2 Replace and
    // 1 Uncross. Uncross has price 0: Ph8 does not have the auction yet, and
    // a valid Uncross in pre-open stops the engine.
    VenueCommand next() {
        const CommandSequence seq = sequence();
        switch (below(rng_, 20)) {
            case 0:
            case 1:
            case 2:
                return Cancel{.command_sequence = seq, .order_id = recent_id()};
            case 3:
            case 4:
                return Reduce{.command_sequence = seq,
                              .order_id = recent_id(),
                              .new_total_quantity = Quantity{
                                  below(rng_, shape_.max_quantity + 1)}};
            case 5:
            case 6:
                return Replace{.command_sequence = seq,
                               .old_order_id = recent_id(),
                               .new_order_id = new_id(),
                               .new_price = price(),
                               .new_total_quantity = quantity(),
                               .tif = tif()};
            case 7:
                return Uncross{.command_sequence = seq,
                               .reference_price = Price{0}};
            default:
                return SubmitLimit{
                    .command_sequence = seq,
                    .order_id = new_id(),
                    .side = below(rng_, 2) == 0 ? Side::Buy : Side::Sell,
                    .limit_price = price(),
                    .quantity = quantity(),
                    .tif = tif()};
        }
    }

   private:
    // Usually the next sequence. 1 in 50 repeats the last one (a reject),
    // and 1 in 50 leaves a gap (valid).
    CommandSequence sequence() {
        switch (below(rng_, 50)) {
            case 0:
                return CommandSequence{last_};
            case 1:
                last_ += 2;
                return CommandSequence{last_};
            default:
                ++last_;
                return CommandSequence{last_};
        }
    }
    // Usually the next ID. 1 in 20 is a recent ID: a duplicate, or an ID
    // that is not higher (a reject under strictly_increasing).
    OrderId new_id() {
        if (last_id_ > 0 and below(rng_, 20) == 0) {
            return recent_id();
        }
        ++last_id_;
        return OrderId{last_id_};
    }
    // One of the last `recent_ids` IDs. Some are live, some are terminal.
    OrderId recent_id() {
        const std::uint64_t span =
            last_id_ < shape_.recent_ids ? last_id_ : shape_.recent_ids;
        return OrderId{last_id_ - (span == 0 ? 0 : below(rng_, span))};
    }
    Price price() {
        return Price{shape_.low_price +
                     static_cast<std::int64_t>(below(rng_, shape_.price_band))};
    }
    Quantity quantity() {
        return Quantity{1 + below(rng_, shape_.max_quantity)};
    }
    TimeInForce tif() {
        return below(rng_, 5) == 0 ? TimeInForce::Ioc : TimeInForce::Gtc;
    }

    Rng rng_;
    StreamShape shape_;
    std::uint64_t last_{0};
    std::uint64_t last_id_{0};
};

}  // namespace venue_core::testing

#endif  // VENUE_CORE_TESTS_COMMAND_STREAM_HPP
