// One side of the book: the price levels of the bids or of the asks
// (docs/DESIGN.md §1.1, §1.2).
//
// Each side-book type has the same interface, so the engine can use each one:
//   Fifo, Level, Handle; empty(); level_count();
//   best_handle()             the best level; precondition: not empty
//   level(h)                  the level of handle h
//   find_or_create(price)     the level at price; the caller appends at once
//   erase_level(h)            precondition: the level is empty
//   for_each_level(f)         calls f(level) from the best to the worst
//   self_check()              faults in the structure; empty means none
#ifndef VENUE_CORE_SIDE_BOOKS_HPP
#define VENUE_CORE_SIDE_BOOKS_HPP

#include <cstddef>
#include <format>
#include <map>
#include <string>
#include <venue_core/fifo.hpp>
#include <venue_core/types.hpp>

namespace venue_core {

// SPEC §6.1 price priority. Return true if price a is better than price b
// for a resting order on side S.
template <Side S>
[[nodiscard]] constexpr bool better(Price a, Price b) noexcept {
    if constexpr (S == Side::Buy) {
        return a > b;
    } else {
        static_assert(S == Side::Sell, "decide the order for a new side");
        return a < b;
    }
}

template <class FifoT>
struct LevelT {
    Price price;
    Quantity total;  // the sum of the leaves in fifo
    FifoT fifo;
};
using Level = LevelT<ListFifo>;

// std::map ordered by better<S>, so begin() is the best level on each side.
// A level handle is a map iterator. Insert and erase do not move other nodes,
// so a handle stays valid until its own level is erased.
template <Side S>
class MapSideBook {
    struct Cmp {
        [[nodiscard]] constexpr bool operator()(Price a,
                                                Price b) const noexcept {
            return better<S>(a, b);
        }
    };
    using Map = std::map<Price, LevelT<ListFifo>, Cmp>;

   public:
    using Fifo = ListFifo;
    using Level = LevelT<Fifo>;
    using Handle = typename Map::iterator;

    // Each side-book type gets the config. The Ph9 ladder uses the collar.
    explicit MapSideBook(const VenueConfig& /*config*/) {}

    [[nodiscard]] bool empty() const noexcept { return levels_.empty(); }
    [[nodiscard]] std::size_t level_count() const noexcept {
        return levels_.size();
    }
    [[nodiscard]] Level& level(Handle h) noexcept { return h->second; }
    void erase_level(Handle h) noexcept { levels_.erase(h); }

    [[nodiscard]] Handle best_handle() noexcept { return levels_.begin(); }

    Handle find_or_create(Price price) {
        return levels_
            .try_emplace(
                price,
                Level{.price = price, .total = Quantity{0}, .fifo = Fifo{}})
            .first;
    }

    template <class F>
    void for_each_level(F f) const {
        for (const auto& [price, level] : levels_) {
            f(level);
        }
    }

    // Check that each map key is equal to the price of its level. Return one
    // line for each fault.
    [[nodiscard]] std::string self_check() const {
        std::string res{};
        for (const auto& [key, level] : levels_) {
            if (key != level.price) {
                res += std::format("{}: map key {} != level price {}.\n",
                                   S == Side::Buy ? "buy" : "sell", key.value,
                                   level.price.value);
            }
        }
        return res;
    }

   private:
    Map levels_;
};

}  // namespace venue_core

#endif  // VENUE_CORE_SIDE_BOOKS_HPP
