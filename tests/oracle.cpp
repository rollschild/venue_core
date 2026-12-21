#include "oracle.hpp"

#include <algorithm>
#include <cstddef>
#include <iterator>
#include <string>
#include <variant>
#include <vector>
#include <venue_core/canonical.hpp>
#include <venue_core/messages.hpp>
#include <venue_core/types.hpp>

namespace venue_core::testing {

Oracle::Oracle(VenueConfig config)
    : config_{config},
      phase_{config.start_in_auction ? TradingPhase::PreOpen
                                     : TradingPhase::Continuous} {}

ProcessResult Oracle::process(const VenueCommand& command) {
    // The buffer is used again for each command.
    events_.clear();
    // std::visit calls the lambda with the alternative that the command holds.
    // Overload resolution then selects the handle() for that type.
    const Disposition disposition = std::visit(
        [this](const auto& alternative) { return handle(alternative); },
        command);
    return ProcessResult{.disposition = disposition, .events = events_};
}

std::size_t Oracle::live_orders() const noexcept { return live_.size(); }

void Oracle::canonical_state(std::string& out) const {
    append_state_header(
        out,
        StateHeader{.last_command = last_command_sequence_,
                    .next_priority = PrioritySequence{next_priority_},
                    .next_venue_sequence = VenueSequence{next_venue_sequence_},
                    .next_match_id = MatchId{next_match_id_},
                    .phase = phase_});
    for (const Side side : {Side::Buy, Side::Sell}) {
        // The orders of one side: the best price first, then the oldest
        // priority first (SPEC §6.1).
        std::vector<LiveOrder> orders;
        std::ranges::copy_if(
            live_, std::back_inserter(orders),
            [side](const LiveOrder& order) { return order.side == side; });
        std::ranges::sort(orders,
                          [side](const LiveOrder& a, const LiveOrder& b) {
                              if (a.price != b.price) {
                                  return side == Side::Buy ? a.price > b.price
                                                           : a.price < b.price;
                              }
                              return a.priority < b.priority;
                          });
        // One level for each run of equal prices.
        auto first = orders.begin();
        while (first != orders.end()) {
            const Price price = first->price;
            const auto last = std::find_if(first, orders.end(),
                                           [price](const LiveOrder& order) {
                                               return order.price != price;
                                           });
            Quantity total{0};
            for (auto it = first; it != last; ++it) {
                total += it->leaves;
            }
            append_level(out, side, price, total,
                         static_cast<std::size_t>(std::distance(first, last)));
            for (auto it = first; it != last; ++it) {
                append_order(out, *it);
            }
            first = last;
        }
    }
}

Disposition Oracle::handle(const SubmitLimit& command) {
    // SPEC §3 SubmitLimit checks #1 to #5, in order. On the first
    //       failure: one PRV OrderRejected, then return Rejected.
    if (!sequence_in_order(command.command_sequence)) {
        emit(
            EventChannel::PrivateOrder,
            OrderRejected{.command_sequence = command.command_sequence,
                          .order_id = command.order_id,
                          .reason = RejectReason::NonMonotonicCommandSequence});
        return Disposition::Rejected;
    }

    last_command_sequence_ = command.command_sequence;

    if (!id_is_fresh(command.order_id)) {
        const RejectReason reason = config_.id_policy == IdPolicy::SessionUnique
                                        ? RejectReason::DuplicateOrderId
                                        : RejectReason::NonIncreasingOrderId;
        emit(EventChannel::PrivateOrder,
             OrderRejected{.command_sequence = command.command_sequence,
                           .order_id = command.order_id,
                           .reason = reason});
        return Disposition::Rejected;
    }
    if (!price_in_collar(command.limit_price)) {
        emit(EventChannel::PrivateOrder,
             OrderRejected{.command_sequence = command.command_sequence,
                           .order_id = command.order_id,
                           .reason = RejectReason::InvalidPrice});
        return Disposition::Rejected;
    }
    if (!quantity_valid(command.quantity)) {
        emit(EventChannel::PrivateOrder,
             OrderRejected{.command_sequence = command.command_sequence,
                           .order_id = command.order_id,
                           .reason = RejectReason::InvalidQuantity});
        return Disposition::Rejected;
    }
    if (command.tif == TimeInForce::Ioc and phase_ == TradingPhase::PreOpen) {
        emit(EventChannel::PrivateOrder,
             OrderRejected{.command_sequence = command.command_sequence,
                           .order_id = command.order_id,
                           .reason = RejectReason::IocInAuction});
        return Disposition::Rejected;
    }

    // all validation passed
    used_ids_.push_back(command.order_id);
    highest_accepted_id_ = command.order_id;
    emit(EventChannel::PrivateOrder, OrderAccepted{.order_id = command.order_id,
                                                   .side = command.side,
                                                   .price = command.limit_price,
                                                   .quantity = command.quantity,
                                                   .tif = command.tif});
    const LiveOrder taker{.id = command.order_id,
                          .side = command.side,
                          .price = command.limit_price,
                          .total = command.quantity,
                          .filled = Quantity{0},
                          .leaves = command.quantity,
                          .priority = PrioritySequence{0}};
    // SPEC §6.2, pre-open: the order rests and does not match.
    if (phase_ == TradingPhase::PreOpen) {
        rest(taker);
    } else {
        match(taker, command.tif);
    }

    return Disposition::Accepted;
}

Disposition Oracle::handle(const Cancel& command) {
    if (!sequence_in_order(command.command_sequence)) {
        emit(EventChannel::PrivateOrder,
             CancelRejected{
                 .command_sequence = command.command_sequence,
                 .order_id = command.order_id,
                 .reason = RejectReason::NonMonotonicCommandSequence});
        return Disposition::Rejected;
    }

    last_command_sequence_ = command.command_sequence;

    auto it = std::ranges::find_if(live_, [&command](const auto& live_order) {
        return live_order.id == command.order_id;
    });
    if (it == live_.end()) {
        emit(EventChannel::PrivateOrder,
             CancelRejected{.command_sequence = command.command_sequence,
                            .order_id = command.order_id,
                            .reason = RejectReason::UnknownOrTerminalOrderId});
        return Disposition::Rejected;
    }
    emit(EventChannel::PrivateOrder,
         OrderCanceled{.order_id = command.order_id,
                       .canceled_quantity = it->leaves,
                       .reason = CancelReason::User});
    emit(EventChannel::PublicMarket,
         PublicOrderDeleted{.order_id = command.order_id});

    live_.erase(it);
    return Disposition::Accepted;
}

Disposition Oracle::handle(const Reduce& command) {
    // SPEC §3 Reduce checks, then SPEC §6.2 Reduce.
    if (!sequence_in_order(command.command_sequence)) {
        emit(EventChannel::PrivateOrder,
             CancelRejected{
                 .command_sequence = command.command_sequence,
                 .order_id = command.order_id,
                 .reason = RejectReason::NonMonotonicCommandSequence});
        return Disposition::Rejected;
    }

    last_command_sequence_ = command.command_sequence;

    auto it = std::ranges::find_if(live_, [&command](const auto& live_order) {
        return live_order.id == command.order_id;
    });
    if (it == live_.end()) {
        emit(EventChannel::PrivateOrder,
             CancelRejected{.command_sequence = command.command_sequence,
                            .order_id = command.order_id,
                            .reason = RejectReason::UnknownOrTerminalOrderId});
        return Disposition::Rejected;
    }

    if (command.new_total_quantity < it->filled or
        command.new_total_quantity >= it->total) {
        emit(EventChannel::PrivateOrder,
             CancelRejected{.command_sequence = command.command_sequence,
                            .order_id = command.order_id,
                            .reason = RejectReason::InvalidReduction});
        return Disposition::Rejected;
    }

    const auto old_leaves = it->leaves;
    it->leaves = command.new_total_quantity - it->filled;
    it->total = command.new_total_quantity;

    const auto removed_quantity = old_leaves - it->leaves;

    emit(EventChannel::PrivateOrder,
         OrderReduced{.order_id = command.order_id,
                      .new_total_quantity = command.new_total_quantity,
                      .leaves = it->leaves,
                      .removed_quantity = removed_quantity});

    if (it->leaves > Quantity{0}) {
        emit(EventChannel::PublicMarket,
             PublicOrderCanceled{.order_id = command.order_id,
                                 .canceled_quantity = removed_quantity});
    } else {
        live_.erase(it);
        emit(EventChannel::PublicMarket,
             PublicOrderDeleted{.order_id = command.order_id});
    }

    return Disposition::Accepted;
}

Disposition Oracle::handle(const Replace& command) {
    // SPEC §3 Replace checks, then SPEC §6.2
    // Replace.
    if (!sequence_in_order(command.command_sequence)) {
        emit(EventChannel::PrivateOrder,
             ReplaceRejected{
                 .command_sequence = command.command_sequence,
                 .old_order_id = command.old_order_id,
                 .new_order_id = command.new_order_id,
                 .reason = RejectReason::NonMonotonicCommandSequence});
        return Disposition::Rejected;
    }

    last_command_sequence_ = command.command_sequence;

    auto it = std::ranges::find_if(live_, [&command](const auto& live_order) {
        return live_order.id == command.old_order_id;
    });
    if (it == live_.end()) {
        emit(EventChannel::PrivateOrder,
             ReplaceRejected{.command_sequence = command.command_sequence,
                             .old_order_id = command.old_order_id,
                             .new_order_id = command.new_order_id,
                             .reason = RejectReason::UnknownOrTerminalOrderId});
        return Disposition::Rejected;
    }

    if (!id_is_fresh(command.new_order_id)) {
        const RejectReason reason = config_.id_policy == IdPolicy::SessionUnique
                                        ? RejectReason::DuplicateReplacementId
                                        : RejectReason::NonIncreasingOrderId;
        emit(EventChannel::PrivateOrder,
             ReplaceRejected{.command_sequence = command.command_sequence,
                             .old_order_id = command.old_order_id,
                             .new_order_id = command.new_order_id,
                             .reason = reason});
        return Disposition::Rejected;
    }

    if (!price_in_collar(command.new_price)) {
        emit(EventChannel::PrivateOrder,
             ReplaceRejected{.command_sequence = command.command_sequence,
                             .old_order_id = command.old_order_id,
                             .new_order_id = command.new_order_id,
                             .reason = RejectReason::InvalidPrice});
        return Disposition::Rejected;
    }
    if (!quantity_valid(command.new_total_quantity)) {
        emit(EventChannel::PrivateOrder,
             ReplaceRejected{.command_sequence = command.command_sequence,
                             .old_order_id = command.old_order_id,
                             .new_order_id = command.new_order_id,
                             .reason = RejectReason::InvalidQuantity});
        return Disposition::Rejected;
    }
    if (command.new_total_quantity <= it->filled) {
        emit(EventChannel::PrivateOrder,
             ReplaceRejected{
                 .command_sequence = command.command_sequence,
                 .old_order_id = command.old_order_id,
                 .new_order_id = command.new_order_id,
                 .reason = RejectReason::ReplacementBelowFilledQuantity});
        return Disposition::Rejected;
    }
    if (command.tif == TimeInForce::Ioc and phase_ == TradingPhase::PreOpen) {
        emit(EventChannel::PrivateOrder,
             ReplaceRejected{.command_sequence = command.command_sequence,
                             .old_order_id = command.old_order_id,
                             .new_order_id = command.new_order_id,
                             .reason = RejectReason::IocInAuction});
        return Disposition::Rejected;
    }

    used_ids_.push_back(command.new_order_id);
    highest_accepted_id_ = command.new_order_id;
    const auto new_leaves = command.new_total_quantity - it->filled;
    const LiveOrder new_order{.id = command.new_order_id,
                              .side = it->side,
                              .price = command.new_price,
                              .total = command.new_total_quantity,
                              .filled = it->filled,
                              .leaves = new_leaves,
                              .priority = PrioritySequence{0}};
    // Old order leaves the books first, so the new order cannot trade with it.
    // Old ID is terminal.
    live_.erase(it);
    // the replaced ID stays in `used_ids_` so a new command cannot use it again
    emit(EventChannel::PrivateOrder,
         OrderReplaced{.old_order_id = command.old_order_id,
                       .new_order_id = command.new_order_id,
                       .price = command.new_price,
                       .new_total_quantity = command.new_total_quantity,
                       .leaves = new_leaves});

    // SPEC §6.2: step 2 only in continuous trading. In pre-open, step 3.
    if (phase_ == TradingPhase::Continuous and
        (best_maker(new_order.side, new_order.price) != live_.end() or
         command.tif == TimeInForce::Ioc)) {
        emit(EventChannel::PublicMarket,
             PublicOrderDeleted{.order_id = command.old_order_id});

        match(new_order, command.tif);
    } else {
        emit(EventChannel::PublicMarket,
             PublicOrderReplaced{.old_order_id = command.old_order_id,
                                 .new_order_id = command.new_order_id,
                                 .price = command.new_price,
                                 .quantity = new_leaves});

        insert_to_book(new_order);
    }

    return Disposition::Accepted;
}

Disposition Oracle::handle(const Uncross& command) {
    // SPEC §3 Uncross checks #1 to #3 (golden traces 3a, 3c).
    // The accepted path is the auction (Ph8). No trace gets to it yet.
    if (!sequence_in_order(command.command_sequence)) {
        emit(EventChannel::PrivateOrder,
             ControlRejected{
                 .command_sequence = command.command_sequence,
                 .reason = RejectReason::NonMonotonicCommandSequence});
        return Disposition::Rejected;
    }

    last_command_sequence_ = command.command_sequence;

    if (phase_ != TradingPhase::PreOpen) {
        emit(EventChannel::PrivateOrder,
             ControlRejected{.command_sequence = command.command_sequence,
                             .reason = RejectReason::NotInAuction});
        return Disposition::Rejected;
    }
    if (!price_in_collar(command.reference_price)) {
        emit(EventChannel::PrivateOrder,
             ControlRejected{.command_sequence = command.command_sequence,
                             .reason = RejectReason::InvalidPrice});
        return Disposition::Rejected;
    }

    // TODO: PH8, the uncross
    return Disposition::Accepted;
}

bool Oracle::sequence_in_order(CommandSequence sequence) const noexcept {
    // SPEC §1: strictly increasing from one command to the next.
    return sequence > last_command_sequence_;
}

bool Oracle::id_is_fresh(OrderId id) const {
    // SPEC §1, order IDs. The handlers record each accepted ID.
    switch (config_.id_policy) {
        case IdPolicy::SessionUnique:
            return std::ranges::find(used_ids_, id) == used_ids_.end();
        case IdPolicy::StrictlyIncreasing:
            return id > highest_accepted_id_;
    }
    return false;
}

bool Oracle::price_in_collar(Price price) const noexcept {
    // SPEC §1: [min_price, max_price], both ends included.
    return price >= config_.min_price && price <= config_.max_price;
}

bool Oracle::quantity_valid(Quantity quantity) const noexcept {
    // SPEC §1: 1 to max_order_quantity.
    return quantity >= Quantity{1} && quantity <= config_.max_order_quantity;
}

std::vector<Oracle::LiveOrder>::iterator Oracle::best_maker(Side taker_side,
                                                            Price limit) {
    auto best_it = live_.end();
    auto can_trade = [taker_side, limit](const LiveOrder& order) {
        return (taker_side != order.side) and
               ((taker_side == Side::Buy) ? (order.price <= limit)
                                          : (order.price >= limit));
    };
    auto better = [taker_side](const LiveOrder& a, const LiveOrder& b) {
        if (a.price != b.price) {
            return (taker_side == Side::Sell) ? a.price > b.price
                                              : a.price < b.price;
        }
        return a.priority < b.priority;
    };
    for (auto it = live_.begin(); it != live_.end(); ++it) {
        if (!can_trade(*it)) {
            continue;
        }
        if (best_it == live_.end() or better(*it, *best_it)) {
            best_it = it;
        }
    }
    return best_it;
}

/**
 * Trades the incoming order against the book, then disposes of what is left.
 */
void Oracle::match(LiveOrder taker, TimeInForce tif) {
    auto maker_it = live_.end();
    while (taker.leaves > Quantity{0} and
           (maker_it = best_maker(taker.side, taker.price)) != live_.end()) {
        const Quantity q = std::min(taker.leaves, maker_it->leaves);
        const Price p = maker_it->price;
        const MatchId m_id = MatchId{next_match_id_++};
        taker.filled = taker.filled + q;
        taker.leaves = taker.leaves - q;
        maker_it->leaves = maker_it->leaves - q;
        maker_it->filled = maker_it->filled + q;

        // First emit for the maker
        emit(EventChannel::PrivateOrder,
             OrderExecuted{.order_id = maker_it->id,
                           .match_id = m_id,
                           .price = p,
                           .quantity = q,
                           .leaves = maker_it->leaves,
                           .liquidity = Liquidity::Maker});
        emit(EventChannel::PrivateOrder,
             OrderExecuted{.order_id = taker.id,
                           .match_id = m_id,
                           .price = p,
                           .quantity = q,
                           .leaves = taker.leaves,
                           .liquidity = Liquidity::Taker});
        emit(EventChannel::PublicMarket, PublicOrderExecuted{
                                             .order_id = maker_it->id,
                                             .match_id = m_id,
                                             .quantity = q,
                                         });
        emit(EventChannel::PublicMarket, PublicTrade{.match_id = m_id,
                                                     .price = p,
                                                     .quantity = q,
                                                     .aggressor = taker.side});

        if (maker_it->leaves == Quantity{0}) {
            live_.erase(maker_it);
        }
    }

    if (taker.leaves > Quantity{0}) {
        switch (tif) {
            case venue_core::TimeInForce::Gtc:
                rest(taker);
                break;
            case venue_core::TimeInForce::Ioc:
                emit(EventChannel::PrivateOrder,
                     OrderCanceled{.order_id = taker.id,
                                   .canceled_quantity = taker.leaves,
                                   .reason = CancelReason::IocRemainder});
                break;
        }
    }
}

/**
 * The only way into the book:
 *   1. assigns the priority, which is the order's place in the queue at its
 * price;
 *   2. adds the order to live_, so best_maker can find it from now on;
 */
void Oracle::insert_to_book(LiveOrder order) {
    order.priority = PrioritySequence{next_priority_};
    ++next_priority_;
    live_.push_back(order);
}

void Oracle::rest(LiveOrder order) {
    insert_to_book(order);
    // announces it on the public channel with leaves, not total.
    emit(EventChannel::PublicMarket, PublicAddOrder{
                                         .order_id = order.id,
                                         .side = order.side,
                                         .price = order.price,
                                         .quantity = order.leaves,
                                     });
}

void Oracle::emit(EventChannel channel, const VenueEvent& payload) {
    // SPEC §1: the venue sequence starts at 1 and rises by 1 for each
    // event.
    events_.push_back(VenueEventEnvelope{
        .sequence = VenueSequence{next_venue_sequence_},
        .channel = channel,
        .payload = payload,
    });
    ++next_venue_sequence_;
}

}  // namespace venue_core::testing
