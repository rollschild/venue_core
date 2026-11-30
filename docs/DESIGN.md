# `venue_core` design

`SPEC.md` gives the behavior. This file gives the design of the product code. The engine and the oracle must make the same events for each command.

## 1. Engine

### 1.1 Interface

`Engine<BookT>` is in `include/venue_core/engine.hpp`. `BookT` is a side-book template. `BookT<Side::Buy>` holds the bids. `BookT<Side::Sell>` holds the asks. Ph9 adds more side-book types. The engine code does not change.

| Member                          | Contract                                                                                                  |
| ------------------------------- | --------------------------------------------------------------------------------------------------------- |
| `Engine(VenueConfig)`           | Precondition: `config.valid()`. The phase is `PreOpen` if `start_in_auction` is true, else `Continuous`. |
| `process(command)` (`noexcept`) | Applies one command. Returns the disposition and a span of the events. The span is valid until the next call. |
| `live_orders()`                 | The number of orders in the book.                                                                         |
| `phase()`                       | The trading phase.                                                                                        |
| `audit()`                       | Checks §1.4. Returns an empty string if all invariants hold. Else returns one line for each fault.        |

Each side-book type has this interface. L is the number of price levels on the side.

| Member                   | Contract                                                                   | Cost (map) |
| ------------------------ | -------------------------------------------------------------------------- | ---------- |
| `best_handle()`          | The best level. Precondition: the side is not empty.                       | O(1)       |
| `level(h)`               | The level of handle `h`.                                                   | O(1)       |
| `find_or_create(price)`  | The level at `price`. Creates an empty level if necessary. The caller then appends an order. | O(log L)   |
| `erase_level(h)`         | Removes the level. Precondition: the level is empty.                       | O(1) amortized |
| `for_each_level(f)`      | Calls `f(level)` for each level, from the best to the worst.               | O(L)       |
| `self_check()`           | Faults in the structure of the type. An empty string means no fault.      | type-specific |

### 1.2 Data layout

Sizes are measured with GCC 16.2 and glibc on 2026-11-29.

- `MapSideBook<S>` is `std::map<Price, Level, Cmp>`. `Cmp` calls `better<S>`. A higher price is better for a buy. A lower price is better for a sell. Thus `begin()` is the best level on the two sides.
- `Level` (40 B): `price`, `total` (the sum of the leaves), and the FIFO.
- The FIFO is `std::list<RestingOrder>`. The front is the oldest order.
- `RestingOrder` (56 B): `id`, `side`, `price`, `total`, `filled`, `leaves`, `priority`.
- A map node is 80 B (a 96-B malloc chunk). A list node is 72 B (an 80-B malloc chunk).
- The handle of a level is its map iterator. Insert and erase do not move other nodes. Thus a handle stays valid until its level is erased.

### 1.3 Cost of each operation

K is the number of fills. The cache-line counts are estimates for a cold cache. Round 2 measures them.

| Operation                    | Time                | Cache lines        | Heap                         |
| ---------------------------- | ------------------- | ------------------ | ---------------------------- |
| Best price                   | O(1)                | 1–2                | none                         |
| One fill at the best level   | O(1)                | 2–4                | frees a node if one empties  |
| K fills across L levels      | O(K + L) amortized  | 2–4 for each fill  | frees only                   |
| Rest at a price with a level | O(log L)            | about log₂ L + 1   | 1 list node                  |
| Rest at a new price          | O(log L)            | about log₂ L + 1   | 1 map node and 1 list node   |

### 1.4 Invariants

`audit()` checks these after each command. SPEC §6.3 also applies.

1. No level is empty. The key of each level is equal to its `price`.
2. The `total` of each level is equal to the sum of the leaves in its FIFO.
3. For each order: leaves > 0, total = filled + leaves, the side of its book, and the price of its level.
4. In each FIFO, the priority increases strictly from the front to the back.
5. In `Continuous`, if the two sides have orders, the best bid is less than the best ask.

### 1.5 Failure behavior

- The engine runs all SPEC §3 checks before it changes the state. A reject changes no book state.
- `process()` is `noexcept`. If an allocation fails, `std::terminate` stops the process. Nobody sees a command that is half applied.
- Recovery is a replay of the journal (Ph10).
- The engine has one thread. It uses no clock and no lock.

### 1.6 Ph3 scope

- Ph3: `SubmitLimit` in the two phases, with its five rejects. In `PreOpen`, a GTC order rests and does not match.
- Ph4: `Cancel`, `Reduce`, `Replace`, the `Uncross` rejects, and the order locator. Until Ph4, these commands stop the process.
- Ph8: the uncross.
- Ph3 exit: test 1 and golden trace 1 pass on `Engine<MapSideBook>`. The `SubmitLimit` rejects are correct. `audit()` is empty after each command.
