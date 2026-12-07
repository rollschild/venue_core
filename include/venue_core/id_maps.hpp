// OrderId -> locator maps (docs/DESIGN.md §2). The engine is a template on the
// map type, so Ph9 can add an open-addressing map with the same interface.
//
// Interface (each map type):
//   reserve(n); find(id) -> iterator; end(); emplace(id, value);
//   erase(iterator); size(); rehashes()
// Rule for the engine: do not keep an iterator after an emplace or an erase.
// An open-addressing map moves its entries on both.
#ifndef VENUE_CORE_ID_MAPS_HPP
#define VENUE_CORE_ID_MAPS_HPP

#include <cassert>
#include <cstddef>
#include <cstdint>
#include <unordered_map>
#include <utility>
#include <venue_core/types.hpp>

namespace venue_core {

// std::unordered_map, and a count of its rehashes. A rehash after startup is a
// latency spike: the reservation was too small.
template <class V>
class StdIdMap {
    using Map = std::unordered_map<OrderId, V, OrderIdHash>;

   public:
    using iterator = typename Map::iterator;
    using const_iterator = typename Map::const_iterator;

    void reserve(std::size_t n) { map_.reserve(n); }
    [[nodiscard]] iterator find(OrderId id) { return map_.find(id); }
    [[nodiscard]] const_iterator find(OrderId id) const {
        return map_.find(id);
    }
    [[nodiscard]] iterator end() noexcept { return map_.end(); }
    [[nodiscard]] const_iterator end() const noexcept { return map_.end(); }
    void erase(iterator it) { map_.erase(it); }
    [[nodiscard]] std::size_t size() const noexcept { return map_.size(); }
    [[nodiscard]] std::uint64_t rehashes() const noexcept { return rehashes_; }

    // Add a new entry. Precondition: id is not in the map.
    void emplace(OrderId id, V value) {
        const auto cap = map_.bucket_count();
        const bool inserted = map_.try_emplace(id, std::move(value)).second;
        assert(inserted && "precondition: the ID is not in the map.");
        if (map_.bucket_count() != cap) {
            ++rehashes_;
        }
    }

   private:
    Map map_;
    std::uint64_t rehashes_{0};
};

}  // namespace venue_core

#endif  // VENUE_CORE_ID_MAPS_HPP
