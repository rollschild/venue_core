#include "public_feed_book.hpp"

#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <type_traits>
#include <variant>
#include <venue_core/messages.hpp>
#include <venue_core/types.hpp>

namespace venue_core::testing {

namespace {

std::string id_text(OrderId id) { return std::to_string(id.value); }

template <class Map>
void append_side(std::string& out, char side, const Map& levels,
                 const auto& orders) {
    for (const auto& [price, queue] : levels) {
        std::uint64_t total = 0;
        for (const OrderId id : queue) {
            total += orders.at(id).quantity.value;
        }
        out += "L ";
        out += side;
        out += ' ' + std::to_string(price.value) + ' ' + std::to_string(total) +
               ' ' + std::to_string(queue.size()) + '\n';
        for (const OrderId id : queue) {
            out += "O " + id_text(id) + ' ' +
                   std::to_string(orders.at(id).quantity.value) + '\n';
        }
    }
}

}  // namespace

std::string PublicFeedBook::apply(std::span<const VenueEventEnvelope> events) {
    for (const VenueEventEnvelope& e : events) {
        if (e.channel != EventChannel::PublicMarket) {
            continue;
        }
        const std::string fault = on(e.payload);
        if (!fault.empty()) {
            return "#" + std::to_string(e.sequence.value) + ": " + fault;
        }
    }
    return {};
}

std::string PublicFeedBook::add(OrderId id, Side side, Price price,
                                Quantity quantity) {
    if (orders_.contains(id)) {
        return "order " + id_text(id) + " is already in the book";
    }
    if (quantity.value == 0) {
        return "order " + id_text(id) + " rests with quantity 0";
    }
    orders_.emplace(
        id, Resting{.side = side, .price = price, .quantity = quantity});
    if (side == Side::Buy) {
        bids_[price].push_back(id);
    } else {
        asks_[price].push_back(id);
    }
    return {};
}

void PublicFeedBook::remove(Orders::iterator it) {
    const OrderId id = it->first;
    const Resting& order = it->second;
    const auto erase_from = [&](auto& levels) {
        const auto level = levels.find(order.price);
        std::erase(level->second, id);
        if (level->second.empty()) {
            levels.erase(level);
        }
    };
    if (order.side == Side::Buy) {
        erase_from(bids_);
    } else {
        erase_from(asks_);
    }
    orders_.erase(it);
}

std::string PublicFeedBook::on(const VenueEvent& payload) {
    return std::visit(
        [this](const auto& event) -> std::string {
            using Event = std::decay_t<decltype(event)>;
            if constexpr (std::is_same_v<Event, PublicAddOrder>) {
                return add(event.order_id, event.side, event.price,
                           event.quantity);
            } else if constexpr (std::is_same_v<Event, PublicOrderExecuted>) {
                return take(event.order_id, event.quantity.value, true);
            } else if constexpr (std::is_same_v<Event, PublicOrderCanceled>) {
                return take(event.order_id, event.canceled_quantity.value,
                            false);
            } else if constexpr (std::is_same_v<Event, PublicOrderDeleted>) {
                return erase(event.order_id);
            } else if constexpr (std::is_same_v<Event, PublicOrderReplaced>) {
                return replace(event);
            } else if constexpr (std::is_same_v<Event, PublicTrade> ||
                                 std::is_same_v<Event, PublicCross>) {
                return {};  // a print: the book does not change
            } else {
                return "a private event on the public channel";
            }
        },
        payload);
}

std::string PublicFeedBook::take(OrderId id, std::uint64_t removed, bool fill) {
    const auto it = orders_.find(id);
    if (it == orders_.end()) {
        return "order " + id_text(id) + " is not in the book";
    }
    // SPEC §6.1: a taker trades with the best price first, and at one price
    // with the front of the queue first.
    if (fill && !at_front(id, it->second.side)) {
        return "order " + id_text(id) +
               ": EXEC is not on the front order of the best level";
    }
    std::uint64_t& quantity = it->second.quantity.value;
    if (removed == 0 || removed > quantity) {
        return "order " + id_text(id) + ": removes " + std::to_string(removed) +
               " of " + std::to_string(quantity);
    }
    quantity -= removed;
    if (quantity > 0) {
        return {};
    }
    // A full fill removes the order (SPEC §4, K7). A cancel of all the
    // quantity must be a DELETE.
    if (!fill) {
        return "order " + id_text(id) + ": CANCEL removes all, expected DELETE";
    }
    remove(it);
    return {};
}

std::string PublicFeedBook::erase(OrderId id) {
    const auto it = orders_.find(id);
    if (it == orders_.end()) {
        return "order " + id_text(id) + " is not in the book";
    }
    remove(it);
    return {};
}

std::string PublicFeedBook::replace(const PublicOrderReplaced& e) {
    const auto it = orders_.find(e.old_order_id);
    if (it == orders_.end()) {
        return "order " + id_text(e.old_order_id) + " is not in the book";
    }
    const Side side = it->second.side;
    remove(it);
    return add(e.new_order_id, side, e.price, e.quantity);
}

bool PublicFeedBook::at_front(OrderId id, Side side) const {
    const auto front_is_id = [id](const auto& levels) {
        return !levels.empty() && levels.begin()->second.front() == id;
    };
    return side == Side::Buy ? front_is_id(bids_) : front_is_id(asks_);
}

void PublicFeedBook::append_book(std::string& out) const {
    append_side(out, 'B', bids_, orders_);
    append_side(out, 'A', asks_, orders_);
}

std::optional<Quantity> PublicFeedBook::leaves(OrderId id) const {
    const auto it = orders_.find(id);
    if (it == orders_.end()) {
        return std::nullopt;
    }
    return it->second.quantity;
}

}  // namespace venue_core::testing
