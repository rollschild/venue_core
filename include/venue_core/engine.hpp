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
#include <string>
#include <type_traits>
#include <unordered_set>
#include <variant>
#include <vector>
#include <venue_core/canonical.hpp>
#include <venue_core/fifo.hpp>
#include <venue_core/id_maps.hpp>
#include <venue_core/messages.hpp>
#include <venue_core/side_books.hpp>
#include <venue_core/types.hpp>

namespace venue_core {

// BookT is a side-book template (side_books.hpp). BookT<Side::Buy> holds the
// bids and BookT<Side::Sell> holds the asks. IdMapT is the map from an order
// ID to its locator (id_maps.hpp). Ph9 adds more types of each.
template <template <Side> class BookT, template <class> class IdMapT = StdIdMap>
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
        locator_.reserve(config_.expected_live_orders);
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
        return locator_.size();
    }

    [[nodiscard]] TradingPhase phase() const noexcept { return phase_; }

    // Check the invariants of DESIGN.md §1.4. Return an empty string if they
    // all hold. Else return one line for each fault.
    [[nodiscard]] std::string audit() const {
        std::string res{};
        std::size_t bid_count{0};
        std::size_t ask_count{0};
        const Price best_bid = audit_side<Side::Buy>(res, bid_count);
        const Price best_ask = audit_side<Side::Sell>(res, ask_count);

        if (phase_ == TradingPhase::Continuous and !bids_.empty() and
            !asks_.empty() and best_bid >= best_ask) {
            res += "in Continuous phase best bid and best ask crossed.\n";
        }
        if (locator_.size() != (bid_count + ask_count)) {
            res +=
                "number of orders in locator is not equal to total "
                "live orders.\n";
        }

        return res;
    }

    // Append the state text of SPEC §8.3 to out: the header, the bid levels,
    // then the ask levels. The text has no ID state (SPEC §8.3).
    void canonical_state(std::string& out) const {
        append_state_header(
            out, StateHeader{
                     .last_command = last_command_sequence_,
                     .next_priority = PrioritySequence{next_priority_},
                     .next_venue_sequence = VenueSequence{next_venue_sequence_},
                     .next_match_id = MatchId{next_match_id_},
                     .phase = phase_});
        /*
        // bids
        bids_.for_each_level([&out](const auto& level) {
            // each level, from best to worst
            append_level(out, Side::Buy, level.price, level.total,
                         level.fifo.size());
            for (const auto& order : level.fifo) {
                append_order(out, order);
            }
        });

        // asks
        asks_.for_each_level([&out](const auto& level) {
            // each level, from best to worst
            append_level(out, Side::Sell, level.price, level.total,
                         level.fifo.size());
            for (const auto& order : level.fifo) {
                append_order(out, order);
            }
        });
        */

        const auto append_book = [&out]<Side S>(const BookT<S>& book) {
            book.for_each_level([&out](const auto& level) {
                // each level, from best to worst
                append_level(out, S, level.price, level.total,
                             level.fifo.size());
                for (const auto& order : level.fifo) {
                    append_order(out, order);
                }
            });
        };

        append_book(bids_);
        append_book(asks_);
    }

   private:
    /**
     * Convention of ordering:
     * Within each section: types and aliases → constants → constructors →
     * member functions → data members.
     */

    // Where a live order is (docs/DESIGN.md §2). One entry for each order in a
    // FIFO, and no other entries. The variant alternative is the side.
    struct BidLoc {
        typename BookT<Side::Buy>::Handle level_handle;
        typename BookT<Side::Buy>::Fifo::iterator fifo_it;
    };  // 16 bytes
    struct AskLoc {
        typename BookT<Side::Sell>::Handle level_handle;
        typename BookT<Side::Sell>::Fifo::iterator fifo_it;
    };
    using Locator =
        std::variant<BidLoc, AskLoc>;  // 24 bytes: index byte plus padding
    template <Side S>
    using LocOfSide = std::conditional_t<S == Side::Buy, BidLoc, AskLoc>;

    // Assumption, not measured: a command seldom makes more than 256 events.
    static constexpr std::size_t initial_event_capacity = 256;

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
    void audit_order(const typename BookT<S>::Level& level,
                     const typename BookT<S>::Fifo::const_iterator& it,
                     std::string& res) const {
        if ((it->leaves <= Quantity{0} or
             it->total != (it->filled + it->leaves) or it->side != S or
             it->price != level.price)) {
            res += std::format("invalid {} order {} in FIFO of price {}.\n",
                               it->side == Side::Buy ? "buy" : "sell",
                               it->id.value, level.price.value);
        }
        if (it != level.fifo.cbegin() and
            (it->priority <= std::prev(it)->priority)) {
            res += std::format(
                "invalid priority sequence for {} order {} in FIFO of "
                "price {}.\n",
                it->side == Side::Buy ? "buy" : "sell", it->id.value,
                level.price.value);
        }

        // check locator
        const auto locator_it = locator_.find(it->id);
        if (locator_it == locator_.end()) {
            res +=
                std::format("order {} is not in the locator.\n", it->id.value);
        } else if (auto* entry = std::get_if<LocOfSide<S>>(&locator_it->second);
                   entry == nullptr) {
            // Why using `std::get_if`, not `std::get`?
            // `std::get<BidLoc>(v)` returns a reference if v is BidLoc,
            // otherwise throws `std::bad_variant_access`
            // Under a `noexcept` function the throw call `std::terminate`
            res += std::format("order {} in the locator has the wrong side.\n",
                               it->id.value);
        } else {
            if (&(*entry->fifo_it) != &(*it)) {
                res += std::format("wrong order {} is in the locator.\n",
                                   entry->fifo_it->id.value);
            }
        }
    }

    template <Side S>
    [[nodiscard]] Price audit_side(std::string& res, std::size_t& count) const {
        auto first_level{true};
        Price best_price{0};
        const auto check = [this, &res, &count, &first_level,
                            &best_price](const auto& level) {
            if (level.fifo.empty()) {
                res += "level is empty.\n";
            }
            if (first_level) {
                best_price = level.price;
                first_level = false;
            }

            Quantity running_total{0};
            // bool order_checked{false};
            // bool priority_checked{false};
            for (auto it = level.fifo.cbegin(); it != level.fifo.cend(); ++it) {
                ++count;
                // `this->template` is needed here.
                // Because `this` depends on the template paramters, the
                // compiler has to be told that `audit_order` is a template;
                // otherwise it parses the `<` as "less than"
                this->template audit_order<S>(level, it, res);
                running_total += it->leaves;
            }

            if (level.total != running_total) {
                res += std::format(
                    "total of price level {} is not equal to the sum of the "
                    "leaves in its FIFO.\n",
                    level.price.value);
            }
        };

        book<S>().for_each_level(check);
        res += book<S>().self_check();

        return best_price;
    }

    constexpr Side get_side_of_loc(const Locator& loc) const {
        return std::is_same_v<std::remove_cvref_t<decltype(loc)>, BidLoc>
                   ? Side::Buy
                   : Side::Sell;
    }

    // SPEC §3 Cancel checks #1-#2, then §6.2 Cancel.
    // Remove the order through the locator.
    // The single place where an order leaves the book.
    Disposition apply(const Cancel& command) {
        if (!sequence_in_order(command.command_sequence)) {
            emit(EventChannel::PrivateOrder,
                 CancelRejected{
                     .command_sequence = command.command_sequence,
                     .order_id = command.order_id,
                     .reason = RejectReason::NonMonotonicCommandSequence});
            return Disposition::Rejected;
        }

        last_command_sequence_ = command.command_sequence;

        auto it = locator_.find(command.order_id);
        if (it == locator_.end()) {
            emit(EventChannel::PrivateOrder,
                 CancelRejected{
                     .command_sequence = command.command_sequence,
                     .order_id = command.order_id,
                     .reason = RejectReason::UnknownOrTerminalOrderId});
            return Disposition::Rejected;
        }

        const Quantity leaves = std::visit(
            // generic lambda
            // `auto` in a parameter makes it a template
            // so two lambdas are generated by compiler
            // `loc` is passed by value
            [this, it](const auto loc) {
                // decltype: the type `loc` was decalred with.
                // `decay_t` strips the extras: `const`/`volatile`, etc.
                // `remove_cvref_t` only removes `const`, `volatile`, and the
                // reference `&`.
                // `is_same_v`: compile-time bool, `true` only if A and B are
                // exactly same type
                constexpr Side S =
                    /* std::is_same_v<std::decay_t<decltype(loc)>, BidLoc> */
                    std::is_same_v<std::remove_cvref_t<decltype(loc)>, BidLoc>
                        ? Side::Buy
                        : Side::Sell;
                return this->template remove_order<S>(it, loc);
            },
            it->second);

        emit(EventChannel::PrivateOrder,
             OrderCanceled{.order_id = command.order_id,
                           .canceled_quantity = leaves,
                           .reason = CancelReason::User});
        emit(EventChannel::PublicMarket,
             PublicOrderDeleted{.order_id = command.order_id});

        return Disposition::Accepted;
    }

    // Erase the entry from locator_ and removes the order from book
    template <Side S>
    Quantity remove_order(IdMapT<Locator>::iterator it,
                          const LocOfSide<S>& loc) {
        locator_.erase(it);

        auto& level = book<S>().level(loc.level_handle);
        const Quantity leaves = loc.fifo_it->leaves;
        level.fifo.erase(loc.fifo_it);
        level.total -= leaves;
        if (level.fifo.empty()) {
            book<S>().erase_level(loc.level_handle);
        }
        return leaves;
    }

    // SPEC §3 Reduce checks #1-#3, then §6.2 Reduce. The order keeps its
    // priority. New leaves 0: the order leaves the book.
    Disposition apply(const Reduce& command) {
        if (!sequence_in_order(command.command_sequence)) {
            emit(EventChannel::PrivateOrder,
                 CancelRejected{
                     .command_sequence = command.command_sequence,
                     .order_id = command.order_id,
                     .reason = RejectReason::NonMonotonicCommandSequence});
            return Disposition::Rejected;
        }

        last_command_sequence_ = command.command_sequence;

        auto it = locator_.find(command.order_id);
        if (it == locator_.end()) {
            emit(EventChannel::PrivateOrder,
                 CancelRejected{
                     .command_sequence = command.command_sequence,
                     .order_id = command.order_id,
                     .reason = RejectReason::UnknownOrTerminalOrderId});
            return Disposition::Rejected;
        }

        return std::visit(
            [this, &command](const auto loc) {
                constexpr Side S =
                    std::is_same_v<std::remove_cvref_t<decltype(loc)>, BidLoc>
                        ? Side::Buy
                        : Side::Sell;

                return this->template handle_reduce<S>(command, loc);
            },
            it->second);
    }

    template <Side S>
    Disposition handle_reduce(const Reduce& command, const LocOfSide<S>& loc) {
        const auto& order_it = loc.fifo_it;
        if (command.new_total_quantity < order_it->filled or
            command.new_total_quantity >= order_it->total) {
            emit(EventChannel::PrivateOrder,
                 CancelRejected{.command_sequence = command.command_sequence,
                                .order_id = command.order_id,
                                .reason = RejectReason::InvalidReduction});
            return Disposition::Rejected;
        }

        const auto old_leaves = order_it->leaves;
        const auto new_leaves = command.new_total_quantity - order_it->filled;
        const auto removed = old_leaves - new_leaves;

        emit(EventChannel::PrivateOrder,
             OrderReduced{.order_id = command.order_id,
                          .new_total_quantity = command.new_total_quantity,
                          .leaves = new_leaves,
                          .removed_quantity = removed});

        if (new_leaves > Quantity{0}) {
            // change order in place
            order_it->leaves = new_leaves;
            order_it->total = command.new_total_quantity;
            book<S>().level(loc.level_handle).total -= removed;
            emit(EventChannel::PublicMarket,
                 PublicOrderCanceled{.order_id = command.order_id,
                                     .canceled_quantity = removed});
        } else {
            // order leaves book
            auto it = locator_.find(order_it->id);
            this->template remove_order<S>(it, loc);
            emit(EventChannel::PublicMarket,
                 PublicOrderDeleted{.order_id = command.order_id});
        }

        return Disposition::Accepted;
    }

    // SPEC §3 Replace checks #1-#7, then §6.2 Replace. The old order leaves
    // the book first. The new order gets a new priority.
    Disposition apply(const Replace& command) {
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

        auto it = locator_.find(command.old_order_id);
        if (it == locator_.end()) {
            emit(EventChannel::PrivateOrder,
                 ReplaceRejected{
                     .command_sequence = command.command_sequence,
                     .old_order_id = command.old_order_id,
                     .new_order_id = command.new_order_id,
                     .reason = RejectReason::UnknownOrTerminalOrderId});
            return Disposition::Rejected;
        }

        if (!id_is_fresh(command.new_order_id)) {
            const RejectReason reason =
                config_.id_policy == IdPolicy::SessionUnique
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

        return std::visit(
            [this, &command, it](const auto loc) {
                constexpr Side S =
                    std::is_same_v<std::remove_cvref_t<decltype(loc)>, BidLoc>
                        ? Side::Buy
                        : Side::Sell;

                return this->template handle_replace<S>(command, loc, it);
            },
            it->second);
    }

    template <Side S>
    Disposition handle_replace(const Replace& command, const LocOfSide<S>& loc,
                               IdMapT<Locator>::iterator locator_it) {
        const auto old_order_it = loc.fifo_it;
        if (command.new_total_quantity <= old_order_it->filled) {
            emit(EventChannel::PrivateOrder,
                 ReplaceRejected{
                     .command_sequence = command.command_sequence,
                     .old_order_id = command.old_order_id,
                     .new_order_id = command.new_order_id,
                     .reason = RejectReason::ReplacementBelowFilledQuantity});
            return Disposition::Rejected;
        }
        if (command.tif == TimeInForce::Ioc and
            phase_ == TradingPhase::PreOpen) {
            emit(EventChannel::PrivateOrder,
                 ReplaceRejected{.command_sequence = command.command_sequence,
                                 .old_order_id = command.old_order_id,
                                 .new_order_id = command.new_order_id,
                                 .reason = RejectReason::IocInAuction});
            return Disposition::Rejected;
        }

        accept_id(command.new_order_id);

        const auto new_order = RestingOrder{
            .id = command.new_order_id,
            .side = old_order_it->side,
            .price = command.new_price,
            .total = command.new_total_quantity,
            .filled = old_order_it->filled,
            .leaves = command.new_total_quantity - old_order_it->filled,
            .priority = PrioritySequence{0}};
        remove_order<S>(locator_it, loc);

        emit(EventChannel::PrivateOrder,
             OrderReplaced{.old_order_id = command.old_order_id,
                           .new_order_id = command.new_order_id,
                           .price = command.new_price,
                           .new_total_quantity = command.new_total_quantity,
                           .leaves = new_order.leaves});

        // SPEC §6.2: step 2 only in continuous trading. In pre-open, step 3.
        auto& maker_book = book<opposite(S)>();
        if (phase_ == TradingPhase::Continuous and
            ((!maker_book.empty() and
              crosses<S>(new_order.price,
                         maker_book.level(maker_book.best_handle()).price)) or
             command.tif == TimeInForce::Ioc)) {
            emit(EventChannel::PublicMarket,
                 PublicOrderDeleted{.order_id = command.old_order_id});

            match_and_rest<S>(new_order, command.tif);
        } else {
            emit(EventChannel::PublicMarket,
                 PublicOrderReplaced{.old_order_id = command.old_order_id,
                                     .new_order_id = command.new_order_id,
                                     .price = command.new_price,
                                     .quantity = new_order.leaves});

            insert_to_book<S>(new_order);
        }

        return Disposition::Accepted;
    }

    // SPEC §3 Uncross checks #1-#3. A reject is a PRV ControlRejected.
    // The accepted path is the auction (Ph8).
    Disposition apply(const Uncross& command) {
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

        std::abort();
    }

    // SPEC §6.1 and §6.2 SubmitLimit steps 2-3. The taker is on side S and is
    // not in the book. The caller emitted OrderAccepted. Fill groups first,
    // then the remainder: GTC rests (PUB AddOrder), IOC is canceled.
    template <Side S>
    void match_and_rest(RestingOrder taker, TimeInForce tif) {
        auto& maker_book = book<opposite(S)>();
        while (taker.leaves > Quantity{0} and !maker_book.empty()) {
            const auto maker_it = maker_book.best_handle();
            auto& level = maker_book.level(maker_it);
            if (!crosses<S>(taker.price, level.price)) {
                break;
            }
            const auto price = level.price;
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
                    // order is fully filled
                    if (auto locator_it = locator_.find(it->id);
                        locator_it != locator_.end()) {
                        locator_.erase(locator_it);
                    }
                    // now it is the next order
                    it = orders.erase(it);
                }
                if (taker.leaves == Quantity{0}) {
                    break;
                }
            }
            if (orders.empty()) {
                // this price/level leaving the book
                maker_book.erase_level(maker_it);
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

        locator_.emplace(
            order.id,
            LocOfSide<S>{.level_handle = h,
                         .fifo_it = std::prev(b.level(h).fifo.end())});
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

    static_assert(sizeof(Locator) == 24);
    IdMapT<Locator> locator_;
};

using MapEngine = Engine<MapSideBook>;

}  // namespace venue_core

#endif  // VENUE_CORE_ENGINE_HPP
