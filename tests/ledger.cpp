#include "ledger.hpp"

#include <cstddef>
#include <cstdint>
#include <string>
#include <type_traits>
#include <variant>
#include <venue_core/messages.hpp>
#include <venue_core/types.hpp>

namespace venue_core::testing {

namespace {

std::string order_text(OrderId id) {
    return "order " + std::to_string(id.value);
}

std::string num(std::uint64_t value) { return std::to_string(value); }

// SPEC §4: the public types come after the private types in VenueEvent.
constexpr std::size_t first_public_type = 9;
static_assert(
    std::is_same_v<std::variant_alternative_t<first_public_type, VenueEvent>,
                   PublicAddOrder>);

bool is_public(const VenueEvent& payload) {
    return payload.index() >= first_public_type;
}

bool is_reject(const VenueEvent& payload) {
    return std::holds_alternative<OrderRejected>(payload) ||
           std::holds_alternative<CancelRejected>(payload) ||
           std::holds_alternative<ReplaceRejected>(payload) ||
           std::holds_alternative<ControlRejected>(payload);
}

// A fill is inside the limit if a buy pays no more and a sell gets no less.
bool inside_limit(Side side, Price fill, Price limit) {
    return side == Side::Buy ? fill <= limit : fill >= limit;
}

}  // namespace

std::string EventLedger::add(const ProcessResult& result) {
    command_ = Command{};
    if (result.disposition == Disposition::Rejected) {
        // SPEC §6.2: a reject makes one private reject event, and no other.
        if (result.events.size() != 1) {
            return "a rejected command makes " + num(result.events.size()) +
                   " events, expected 1";
        }
        const VenueEventEnvelope& e = result.events.front();
        if (!is_reject(e.payload)) {
            return "#" + num(e.sequence.value) +
                   ": a rejected command makes no reject event";
        }
        return on_event(e, 0);
    }
    if (result.events.empty()) {
        return "an accepted command makes no event";
    }
    for (std::size_t i = 0; i < result.events.size(); ++i) {
        const VenueEventEnvelope& e = result.events[i];
        if (is_reject(e.payload)) {
            return "#" + num(e.sequence.value) +
                   ": an accepted command makes a reject event";
        }
        std::string fault = on_event(e, i);
        if (!fault.empty()) {
            return fault;
        }
    }
    return end_of_command();
}

std::string EventLedger::on_event(const VenueEventEnvelope& e,
                                  std::size_t index) {
    const std::string at = "#" + num(e.sequence.value) + ": ";
    // SPEC §6.3: venue sequences are consecutive across both channels.
    if (e.sequence.value != next_sequence_) {
        return at + "venue sequence, expected " + num(next_sequence_);
    }
    ++next_sequence_;
    if (is_public(e.payload) != (e.channel == EventChannel::PublicMarket)) {
        return at + "the event type and the channel do not agree";
    }
    std::string fault;
    if (command_.group) {
        fault = on_fill_step(*command_.group, e.payload);
        if (command_.group->step == 4) {
            command_.group.reset();
        }
    } else {
        fault = std::visit(
            [this, index](const auto& event) -> std::string {
                using Event = std::decay_t<decltype(event)>;
                if constexpr (std::is_same_v<Event, PublicOrderExecuted> ||
                              std::is_same_v<Event, PublicTrade>) {
                    return "a fill event outside a fill group";
                } else if constexpr (std::is_same_v<Event, PublicCross>) {
                    return "a cross before the auction (Ph8)";
                } else if constexpr (std::is_same_v<Event, OrderRejected> ||
                                     std::is_same_v<Event, CancelRejected> ||
                                     std::is_same_v<Event, ReplaceRejected> ||
                                     std::is_same_v<Event, ControlRejected>) {
                    return {};
                } else {
                    return on(event, index);
                }
            },
            e.payload);
    }
    return fault.empty() ? fault : at + fault;
}

// ---- Private events.

std::string EventLedger::on(const OrderAccepted& e, std::size_t index) {
    if (index != 0) {
        return "ACCEPT is not the first event of its command";
    }
    if (orders_.contains(e.order_id)) {
        return order_text(e.order_id) + " is accepted again";
    }
    if (e.quantity.value == 0) {
        return order_text(e.order_id) + " is accepted with quantity 0";
    }
    orders_.emplace(e.order_id, Order{.side = e.side,
                                      .limit = e.price,
                                      .total = e.quantity.value,
                                      .filled = 0,
                                      .leaves = e.quantity.value,
                                      .live = true,
                                      .rested = false});
    ++live_;
    command_.taker = e.order_id;
    touch(e.order_id);
    return {};
}

std::string EventLedger::on(const OrderReplaced& e, std::size_t index) {
    if (index != 0) {
        return "REPLACED is not the first event of its command";
    }
    Order* old_order = live_order(e.old_order_id);
    if (old_order == nullptr) {
        return order_text(e.old_order_id) + " is replaced but is not live";
    }
    if (orders_.contains(e.new_order_id)) {
        return order_text(e.new_order_id) + " is used again by a replace";
    }
    const std::uint64_t filled = old_order->filled;
    const std::uint64_t total = e.new_total_quantity.value;
    // SPEC §6.2 Replace: the new order keeps the side and the filled
    // quantity. Its leaves = the new total - filled, and they are not 0.
    if (total <= filled || e.leaves.value != total - filled) {
        return "REPLACED leaves " + num(e.leaves.value) + ", expected " +
               num(total) + " - " + num(filled) + " and not 0";
    }
    const Side side = old_order->side;
    finish(*old_order);  // the old ID is terminal
    orders_.emplace(e.new_order_id, Order{.side = side,
                                          .limit = e.price,
                                          .total = total,
                                          .filled = filled,
                                          .leaves = e.leaves.value,
                                          .live = true,
                                          .rested = false});
    ++live_;
    command_.taker = e.new_order_id;
    command_.replaced = e.old_order_id;
    touch(e.old_order_id);
    touch(e.new_order_id);
    return {};
}

std::string EventLedger::on(const OrderExecuted& e, std::size_t /*index*/) {
    if (e.liquidity == Liquidity::Auction) {
        return "an auction fill before the auction (Ph8)";
    }
    if (e.liquidity != Liquidity::Maker) {
        return "a fill group starts with the taker fill, expected the maker";
    }
    // SPEC §6.3: match_id values are consecutive.
    if (e.match_id.value != next_match_) {
        return "match_id " + num(e.match_id.value) + ", expected " +
               num(next_match_);
    }
    ++next_match_;
    if (!command_.taker) {
        return "a fill in a command with no taker";
    }
    if (e.order_id == *command_.taker) {
        return order_text(e.order_id) + " is the maker and the taker";
    }
    Order* maker = live_order(e.order_id);
    if (maker == nullptr || !maker->rested) {
        return "maker " + order_text(e.order_id) + " is not in the book";
    }
    // SPEC §6.1: a fill executes at the maker's price.
    if (e.price != maker->limit) {
        return "the fill price is not the price of maker " +
               order_text(e.order_id);
    }
    std::string fault = fill(e.order_id, *maker, e.quantity, e.leaves);
    if (!fault.empty()) {
        return fault;
    }
    command_.group = FillGroup{.match = e.match_id,
                               .maker = e.order_id,
                               .taker = *command_.taker,
                               .price = e.price,
                               .quantity = e.quantity,
                               .step = 1};
    touch(e.order_id);
    return {};
}

std::string EventLedger::on(const OrderCanceled& e, std::size_t /*index*/) {
    Order* order = live_order(e.order_id);
    if (order == nullptr) {
        return order_text(e.order_id) + " is canceled but is not live";
    }
    // SPEC §6.2: a cancel removes all the leaves, for a user cancel and for
    // an IOC remainder.
    if (e.canceled_quantity.value != order->leaves) {
        return "CANCELED qty " + num(e.canceled_quantity.value) +
               " != leaves " + num(order->leaves);
    }
    if (e.reason == CancelReason::IocRemainder) {
        if (command_.taker != e.order_id) {
            return "the IOC remainder of " + order_text(e.order_id) +
                   ", which is not the taker";
        }
    } else if (!order->rested) {
        return "a user cancel of " + order_text(e.order_id) +
               ", which is not in the book";
    }
    finish(*order);
    touch(e.order_id);
    return {};
}

std::string EventLedger::on(const OrderReduced& e, std::size_t /*index*/) {
    Order* order = live_order(e.order_id);
    if (order == nullptr) {
        return order_text(e.order_id) + " is reduced but is not live";
    }
    const std::uint64_t total = e.new_total_quantity.value;
    // SPEC §6.2 Reduce: new leaves = new total - filled, removed = old
    // leaves - new leaves. The total goes down.
    if (total >= order->total || total < order->filled ||
        e.leaves.value != total - order->filled ||
        e.removed_quantity.value != order->leaves - e.leaves.value) {
        return "REDUCED total " + num(total) + " leaves " +
               num(e.leaves.value) + " removed " +
               num(e.removed_quantity.value) + " does not agree with total " +
               num(order->total) + " filled " + num(order->filled) +
               " leaves " + num(order->leaves);
    }
    order->total = total;
    order->leaves = e.leaves.value;
    command_.reduced = e.order_id;
    command_.reduced_by = e.removed_quantity.value;
    if (order->leaves == 0) {
        finish(*order);
    }
    touch(e.order_id);
    return {};
}

// ---- The fill group: PRV maker (above), PRV taker, PUB EXEC, PUB TRADE.

std::string EventLedger::on_fill_step(FillGroup& group,
                                      const VenueEvent& payload) {
    const std::string where = "fill group " + num(group.match.value) + ": ";
    std::string fault;
    if (group.step == 1 && std::holds_alternative<OrderExecuted>(payload)) {
        fault = taker_fill(group, std::get<OrderExecuted>(payload));
    } else if (group.step == 2 &&
               std::holds_alternative<PublicOrderExecuted>(payload)) {
        fault = public_fill(group, std::get<PublicOrderExecuted>(payload));
    } else if (group.step == 3 &&
               std::holds_alternative<PublicTrade>(payload)) {
        fault = trade(group, std::get<PublicTrade>(payload));
    } else {
        fault = "event " + num(static_cast<std::uint64_t>(group.step) + 1) +
                " of 4 is missing";
    }
    return fault.empty() ? fault : where + fault;
}

std::string EventLedger::taker_fill(FillGroup& group, const OrderExecuted& e) {
    if (e.liquidity != Liquidity::Taker || e.order_id != group.taker) {
        return "the second event is not the taker fill of " +
               order_text(group.taker);
    }
    if (e.match_id != group.match || e.price != group.price ||
        e.quantity != group.quantity) {
        return "the taker fill does not agree with the maker fill";
    }
    Order* taker = live_order(e.order_id);
    if (taker == nullptr) {
        return "taker " + order_text(e.order_id) + " is not live";
    }
    if (taker->side == orders_.at(group.maker).side) {
        return "the maker and the taker are on the same side";
    }
    if (!inside_limit(taker->side, e.price, taker->limit)) {
        return "the fill price is outside the limit of the taker";
    }
    std::string fault = fill(e.order_id, *taker, e.quantity, e.leaves);
    group.step = 2;
    return fault;
}

std::string EventLedger::public_fill(FillGroup& group,
                                     const PublicOrderExecuted& e) {
    if (e.order_id != group.maker || e.match_id != group.match ||
        e.quantity != group.quantity) {
        return "PUB EXEC does not agree with the maker fill";
    }
    // SPEC §4, K7: a full fill removes the maker from the public book.
    Order& maker = orders_.at(group.maker);
    if (maker.leaves == 0) {
        maker.rested = false;
    }
    group.step = 3;
    return {};
}

std::string EventLedger::trade(FillGroup& group, const PublicTrade& e) {
    if (e.match_id != group.match || e.price != group.price ||
        e.quantity != group.quantity) {
        return "TRADE does not agree with the maker fill";
    }
    if (e.aggressor != orders_.at(group.taker).side) {
        return "TRADE aggressor is not the side of the taker";
    }
    group.step = 4;
    return {};
}

std::string EventLedger::fill(OrderId id, Order& order, Quantity q,
                              Quantity leaves) {
    if (q.value == 0 || q.value > order.leaves) {
        return "a fill of " + num(q.value) + " on " + order_text(id) +
               " with leaves " + num(order.leaves);
    }
    if (leaves.value != order.leaves - q.value) {
        return "EXEC leaves " + num(leaves.value) + " for " + order_text(id) +
               ", expected " + num(order.leaves - q.value);
    }
    order.leaves -= q.value;
    order.filled += q.value;
    if (order.leaves == 0) {
        finish(order);
    }
    return {};
}

// ---- Public events outside a fill group.

std::string EventLedger::on(const PublicAddOrder& e, std::size_t /*index*/) {
    if (command_.taker != e.order_id) {
        return "PUB ADD of " + order_text(e.order_id) +
               ", which is not the order of this command";
    }
    Order* order = live_order(e.order_id);
    if (order == nullptr || order->rested) {
        return "PUB ADD of " + order_text(e.order_id) +
               ", which is not live or is in the book";
    }
    if (e.side != order->side || e.price != order->limit ||
        e.quantity.value != order->leaves) {
        return "PUB ADD of " + order_text(e.order_id) +
               " does not agree with its side, limit or leaves";
    }
    order->rested = true;
    return {};
}

std::string EventLedger::on(const PublicOrderReplaced& e,
                            std::size_t /*index*/) {
    if (command_.replaced != e.old_order_id ||
        command_.taker != e.new_order_id) {
        return "PUB REPLACE does not agree with the REPLACED of this command";
    }
    Order* order = live_order(e.new_order_id);
    if (order == nullptr || e.price != order->limit ||
        e.quantity.value != order->leaves) {
        return "PUB REPLACE does not agree with the price or leaves of " +
               order_text(e.new_order_id);
    }
    orders_.at(e.old_order_id).rested = false;
    order->rested = true;
    return {};
}

std::string EventLedger::on(const PublicOrderCanceled& e,
                            std::size_t /*index*/) const {
    if (command_.reduced != e.order_id) {
        return "PUB CANCEL of " + order_text(e.order_id) +
               " with no reduce of it in this command";
    }
    if (e.canceled_quantity.value != command_.reduced_by) {
        return "PUB CANCEL qty " + num(e.canceled_quantity.value) +
               " != removed " + num(command_.reduced_by);
    }
    return {};
}

std::string EventLedger::on(const PublicOrderDeleted& e,
                            std::size_t /*index*/) {
    const auto it = orders_.find(e.order_id);
    if (it == orders_.end() || !it->second.rested) {
        return "PUB DELETE of " + order_text(e.order_id) +
               ", which is not in the book";
    }
    if (it->second.live) {
        return "PUB DELETE of live " + order_text(e.order_id);
    }
    it->second.rested = false;
    return {};
}

// ---- After the last event of a command.

std::string EventLedger::end_of_command() {
    if (command_.group) {
        return "fill group " + num(command_.group->match.value) +
               " is not complete at the end of the command";
    }
    // An order that is live after its command rests in the book. An order
    // that is done is not in the book (SPEC §4, D2).
    for (const OrderId id : command_.touched) {
        const Order& order = orders_.at(id);
        if (order.live && !order.rested) {
            return order_text(id) + " is live but not in the public book";
        }
        if (!order.live && order.rested) {
            return order_text(id) + " is done but still in the public book";
        }
    }
    return {};
}

EventLedger::Order* EventLedger::live_order(OrderId id) {
    const auto it = orders_.find(id);
    return it == orders_.end() || !it->second.live ? nullptr : &it->second;
}

void EventLedger::touch(OrderId id) { command_.touched.push_back(id); }

void EventLedger::finish(Order& order) {
    order.live = false;
    order.leaves = 0;
    --live_;
}

}  // namespace venue_core::testing
