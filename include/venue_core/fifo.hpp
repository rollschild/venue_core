// The queue of resting orders at one price level (docs/DESIGN.md §1.2).
#ifndef VENUE_CORE_FIFO_HPP
#define VENUE_CORE_FIFO_HPP

#include <list>
#include <venue_core/types.hpp>

namespace venue_core {

// One order in the book. For a live order: total = filled + leaves, and
// leaves > 0. The book also knows the side. The field stays so that the Ph9
// pool node (56 B + two 32-bit links) fills one 64-byte cache line.
struct RestingOrder {
    OrderId id;       // 8 bytes
    Side side{};      // 1 byte, at offset 8, 7 bytes of padding
    Price price;      // 8
    Quantity total;   // the current total; a reduce makes it smaller
    Quantity filled;  // all fills; a replace keeps it
    Quantity leaves;  // the open quantity
    PrioritySequence priority;
};
static_assert(sizeof(RestingOrder) == 56);

// Baseline FIFO: one heap node for each order. The front is the oldest order.
// erase(it) is O(1) and invalidates only it, so the Ph4 locator can keep
// iterators.
using ListFifo = std::list<RestingOrder>;

}  // namespace venue_core

#endif  // VENUE_CORE_FIFO_HPP
