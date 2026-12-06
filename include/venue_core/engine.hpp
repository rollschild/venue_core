// The matching engine: one instrument, price-time priority, one thread
// (docs/DESIGN.md §1). It must make the same events as the oracle (SPEC.md).
#ifndef VENUE_CORE_ENGINE_HPP
#define VENUE_CORE_ENGINE_HPP

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <format>
#include <iterator>
#include <numeric>
#include <string>
#include <unordered_set>
#include <variant>
#include <vector>
#include <venue_core/fifo.hpp>
#include <venue_core/messages.hpp>
#include <venue_core/side_books.hpp>
#include <venue_core/types.hpp>

namespace venue_core {

// BookT is a side-book template (side_books.hpp). BookT<Side::Buy> holds the
// bids and BookT<Side::Sell> holds the asks. Ph9 adds more side-book types.
template <template <Side> class BookT>
class Engine {
   public:
    using BidBook = BookT<Side::Buy>;
    using AskBook = BookT<Side::Sell>;

    // Precondition: config.valid().
    explicit Engine(VenueConfig config = {})
        : config_{config},
          phase_{config.start_in_auction ? TradingPhase::PreOpen
                                         : TradingPhase::Continuous},
          bids_{config},
          asks_{config} {
        events_.reserve(initial_event_capacity);
        if (config_.id_policy == IdPolicy::SessionUnique) {
            used_ids_.reserve(config_.expected_live_orders);
        }
    }

    // Process one command. The events stay valid until the next call.
    // If an allocation fails, the process stops (fail-stop, DESIGN.md §1.5).
    // NOLINTNEXTLINE(bugprone-exception-escape): fail-stop is the design.
    [[nodiscard]] ProcessResult process(const VenueCommand& command) noexcept {
        events_.clear();
        const Disposition disposition = std::visit(
            [this](const auto& alternative) {
                return this->apply(alternative);
            },
            command);
        return ProcessResult{.disposition = disposition, .events = events_};
    }

    // Ph3: the sum of the FIFO sizes. Ph4: the size of the locator.
    [[nodiscard]] std::size_t live_orders() const noexcept {
        std::size_t count = 0;
        const auto add = [&count](const auto& level) {
            count += level.fifo.size();
        };
        bids_.for_each_level(add);
        asks_.for_each_level(add);
        return count;
    }

    [[nodiscard]] TradingPhase phase() const noexcept { return phase_; }

    // Check the invariants of DESIGN.md §1.4. Return an empty string if they
    // all hold. Else return one line for each fault.
    [[nodiscard]] std::string audit() const {
        std::string res{};
        const Price best_bid = audit_side<Side::Buy>(res);
        const Price best_ask = audit_side<Side::Sell>(res);

        if (phase_ == TradingPhase::Continuous and !bids_.empty() and
            !asks_.empty() and best_bid >= best_ask) {
            res += "in Continuous phase best bid and best ask crossed.\n";
        }

        return res;
    }

   private:
    template <Side S>
    [[nodiscard]] auto& book() noexcept {
        if constexpr (S == Side::Buy) {
            return bids_;
        } else {
            return asks_;
        }
    }
    template <Side S>
    [[nodiscard]] const auto& book() const noexcept {
        if constexpr (S == Side::Buy) {
            return bids_;
        } else {
            return asks_;
        }
    }

    // SPEC §6.1. Return true if a taker on side S with this limit can trade
    // with a maker at maker_price. Use better<>, so one rule defines "better".
    template <Side S>
    [[nodiscard]] static constexpr bool crosses(Price limit,
                                                Price maker_price) noexcept {
        return limit == maker_price or better<S>(limit, maker_price);
    }

    // Validation (SPEC §3). A check reads the state and changes nothing.
    [[nodiscard]] bool sequence_in_order(
        CommandSequence sequence) const noexcept {
        return sequence > last_command_sequence_;
    }
    [[nodiscard]] bool id_is_fresh(OrderId id) const noexcept {
        switch (config_.id_policy) {
            case venue_core::IdPolicy::SessionUnique:
                return !used_ids_.contains(id);
            case venue_core::IdPolicy::StrictlyIncreasing:
                return id > highest_accepted_id_;
        }
        return false;
    }
    [[nodiscard]] bool price_in_collar(Price price) const noexcept {
        return price >= config_.min_price and price <= config_.max_price;
    }
    [[nodiscard]] bool quantity_valid(Quantity quantity) const noexcept {
        return quantity >= Quantity{1} and
               quantity <= config_.max_order_quantity;
    }
    // Record an accepted ID under the ID policy. Call it only after all checks
    // pass.
    void accept_id(OrderId id) {
        switch (config_.id_policy) {
            case venue_core::IdPolicy::SessionUnique:
                used_ids_.insert(id);
                break;
            case venue_core::IdPolicy::StrictlyIncreasing:
                highest_accepted_id_ = id;
                break;
        }
    }

    // SPEC §3 checks #1-#5, then §6.2. PreOpen: a GTC order rests and does
    // not match. Continuous: match_and_rest<side>().
    Disposition apply(const SubmitLimit& command) {
        if (!sequence_in_order(command.command_sequence)) {
            emit(EventChannel::PrivateOrder,
                 OrderRejected{
                     .command_sequence = command.command_sequence,
                     .order_id = command.order_id,
                     .reason = RejectReason::NonMonotonicCommandSequence});
            return Disposition::Rejected;
        }

        last_command_sequence_ = command.command_sequence;

        if (!id_is_fresh(command.order_id)) {
            const RejectReason reason =
                config_.id_policy == IdPolicy::SessionUnique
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
        if (command.tif == TimeInForce::Ioc and
            phase_ == TradingPhase::PreOpen) {
            emit(EventChannel::PrivateOrder,
                 OrderRejected{.command_sequence = command.command_sequence,
                               .order_id = command.order_id,
                               .reason = RejectReason::IocInAuction});
            return Disposition::Rejected;
        }

        // all validation passed
        accept_id(command.order_id);
        emit(EventChannel::PrivateOrder,
             OrderAccepted{.order_id = command.order_id,
                           .side = command.side,
                           .price = command.limit_price,
                           .quantity = command.quantity,
                           .tif = command.tif});

        if (command.side == Side::Buy) {
            place_order<Side::Buy>(command);
        } else {
            place_order<Side::Sell>(command);
        }

        return Disposition::Accepted;
    }

    template <Side S>
    void place_order(const SubmitLimit& command) {
        const RestingOrder taker{.id = command.order_id,
                                 .side = command.side,
                                 .price = command.limit_price,
                                 .total = command.quantity,
                                 .filled = Quantity{0},
                                 .leaves = command.quantity,
                                 .priority = PrioritySequence{0}};

        if (phase_ == TradingPhase::PreOpen and
            command.tif == TimeInForce::Gtc) {
            insert_to_book<S>(taker);

            emit(EventChannel::PublicMarket, PublicAddOrder{
                                                 .order_id = taker.id,
                                                 .side = taker.side,
                                                 .price = taker.price,
                                                 .quantity = taker.leaves,
                                             });
        } else if (phase_ == TradingPhase::Continuous) {
            match_and_rest<S>(taker, command.tif);
        }
    }

    template <Side S>
    [[nodiscard]] Price audit_side(std::string& res) const {
        auto first_level{true};
        Price best_price{0};
        const auto check = [&res, &first_level,
                            &best_price](const auto& level) {
            if (level.fifo.empty()) {
                res += "level is empty.\n";
            }
            if (first_level) {
                best_price = level.price;
                first_level = false;
            }

            Quantity running_total{0};
            bool order_checked{false};
            bool priority_checked{false};
            for (auto it = level.fifo.cbegin(); it != level.fifo.cend(); ++it) {
                if (!order_checked and
                    (it->leaves <= Quantity{0} or
                     it->total != (it->filled + it->leaves) or it->side != S or
                     it->price != level.price)) {
                    res += std::format("invalid order in FIFO of price {}.\n",
                                       level.price.value);
                    order_checked = true;
                }
                if (!priority_checked and it != level.fifo.cbegin() and
                    (it->priority <= std::prev(it)->priority)) {
                    priority_checked = true;
                    res += std::format(
                        "invalid priority sequence in FIFO of price {}.\n",
                        level.price.value);
                }
                running_total += it->leaves;
            }

            if (level.total != running_total) {
                res +=
                    "total of each level is not equal to the sum of the leaves "
                    "in its FIFO.\n";
            }
        };

        book<S>().for_each_level(check);
        res += book<S>().self_check();

        return best_price;
    }

    // TODO(Ph4): Cancel, Reduce, Replace and the Uncross rejects need the
    // order locator. Until Ph4 they stop the process. A stop is safer than a
    // wrong result that looks correct.
    Disposition apply(const Cancel& /*command*/) { std::abort(); }
    Disposition apply(const Reduce& /*command*/) { std::abort(); }
    Disposition apply(const Replace& /*command*/) { std::abort(); }
    Disposition apply(const Uncross& /*command*/) { std::abort(); }

    // SPEC §6.1 and §6.2 SubmitLimit steps 2-3. The taker is on side S and is
    // not in the book. The caller emitted OrderAccepted. Fill groups first,
    // then the remainder: GTC rests (PUB AddOrder), IOC is canceled.
    template <Side S>
    void match_and_rest(RestingOrder taker, TimeInForce tif) {
        auto& maker_book = book<opposite(S)>();
        auto maker_it = maker_book.best_handle();
        while (taker.leaves > Quantity{0} and !maker_book.empty() and
               crosses<S>(taker.price, maker_book.level(maker_it).price)) {
            auto& level = maker_book.level(maker_it);
            auto price = level.price;
            auto& orders = level.fifo;
            for (auto it = orders.begin(); it != orders.end();) {
                const auto q = std::min(it->leaves, taker.leaves);
                const MatchId m_id = MatchId{next_match_id_++};
                it->leaves -= q;
                it->filled += q;
                taker.leaves -= q;
                taker.filled += q;
                level.total -= q;
                // emit
                emit(EventChannel::PrivateOrder,
                     OrderExecuted{.order_id = it->id,
                                   .match_id = m_id,
                                   .price = price,
                                   .quantity = q,
                                   .leaves = it->leaves,
                                   .liquidity = Liquidity::Maker});
                emit(EventChannel::PrivateOrder,
                     OrderExecuted{.order_id = taker.id,
                                   .match_id = m_id,
                                   .price = price,
                                   .quantity = q,
                                   .leaves = taker.leaves,
                                   .liquidity = Liquidity::Taker});
                emit(EventChannel::PublicMarket, PublicOrderExecuted{
                                                     .order_id = it->id,
                                                     .match_id = m_id,
                                                     .quantity = q,
                                                 });
                emit(EventChannel::PublicMarket,
                     PublicTrade{.match_id = m_id,
                                 .price = price,
                                 .quantity = q,
                                 .aggressor = taker.side});
                // update level and book
                if (it->leaves == Quantity{0}) {
                    it = orders.erase(it);
                }
                if (taker.leaves == Quantity{0}) {
                    break;
                }
            }
            if (orders.empty()) {
                // this price/level leaving the book
                maker_book.erase_level(maker_it);
                maker_it = maker_book.best_handle();
            }
        }

        if (taker.leaves > Quantity{0}) {
            switch (tif) {
                case venue_core::TimeInForce::Gtc:
                    insert_to_book<S>(taker);
                    emit(EventChannel::PublicMarket,
                         PublicAddOrder{
                             .order_id = taker.id,
                             .side = taker.side,
                             .price = taker.price,
                             .quantity = taker.leaves,
                         });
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

    // The only way into the book: give the next priority, append the order
    // at the back of its level, add its leaves to the level total. No event.
    template <Side S>
    void insert_to_book(RestingOrder order) {
        order.priority = PrioritySequence{next_priority_};
        ++next_priority_;
        auto& b = book<S>();
        auto h = b.find_or_create(order.price);
        b.level(h).fifo.push_back(order);
        b.level(h).total += order.leaves;
    }

    // Append one event with the next venue sequence.
    void emit(EventChannel channel, const VenueEvent& payload) {
        events_.push_back(VenueEventEnvelope{
            .sequence = VenueSequence{next_venue_sequence_},
            .channel = channel,
            .payload = payload,
        });
        ++next_venue_sequence_;
    }

    // Assumption, not measured: a command seldom makes more than 256 events.
    static constexpr std::size_t initial_event_capacity = 256;

    VenueConfig config_;
    TradingPhase phase_{};
    CommandSequence last_command_sequence_;
    std::uint64_t next_venue_sequence_{1};
    std::uint64_t next_match_id_{1};
    std::uint64_t next_priority_{1};
    std::unordered_set<OrderId, OrderIdHash> used_ids_;  // SessionUnique
    OrderId highest_accepted_id_;                        // StrictlyIncreasing
    BidBook bids_;
    AskBook asks_;
    std::vector<VenueEventEnvelope> events_;
};

using MapEngine = Engine<MapSideBook>;

}  // namespace venue_core

#endif  // VENUE_CORE_ENGINE_HPP
