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

## 2. Order locator (Ph4)

### 2.1 Interface

The engine finds a live order by its ID through the locator. `Cancel`, `Reduce` and `Replace` use it. The client sets the order IDs, so the venue uses a hash map.

`Engine<BookT, IdMapT>` uses `IdMapT<Locator>`. `IdMapT` defaults to `StdIdMap` (`include/venue_core/id_maps.hpp`).

| Member              | Contract                                                                  | Cost (`StdIdMap`)     |
| ------------------- | ------------------------------------------------------------------------- | --------------------- |
| `reserve(n)`        | Makes space for `n` entries. The engine calls it once, at startup.        | O(n)                  |
| `find(id)`          | The entry of `id`, or `end()`.                                            | O(1) average          |
| `emplace(id, loc)`  | Adds an entry. Precondition: `id` is not in the map. Counts each rehash. | O(1) average          |
| `erase(it)`         | Removes the entry.                                                        | O(1) average          |
| `size()`            | The number of entries.                                                    | O(1)                  |
| `rehashes()`        | The number of rehashes since startup. After startup, it must stay at 0.   | O(1)                  |

Do not keep a map iterator after an `emplace` or an `erase`. An open-addressing map (Ph9) moves its entries on both operations.

### 2.2 Data layout

- `Locator` is `std::variant<BidLoc, AskLoc>`. The alternative is the side of the order.
- `BidLoc` and `AskLoc` hold the level handle and the FIFO iterator of the order.
- The two sides have different handle types. Thus one struct cannot hold both sides.
- `StdIdMap` is `std::unordered_map`: one heap node for each entry, and a bucket array.

### 2.3 Cost of each operation

| Operation              | Time                     | Heap                              |
| ---------------------- | ------------------------ | --------------------------------- |
| Cancel                 | O(1) average             | frees 1 list node and 1 map node; frees a level node if the level is empty |
| Reduce, leaves > 0     | O(1) average             | none                              |
| Reduce, leaves = 0     | as a cancel              | as a cancel                       |
| Replace                | a cancel, then a submit  | a cancel, then a submit           |

### 2.4 Invariant

`audit()` also checks this invariant:

6. The locator has one entry for each order in a FIFO, and no other entries. Each entry points to an order with the same ID.

Each path that adds or removes an order keeps this invariant:

| Path                              | Locator change                                         |
| --------------------------------- | ------------------------------------------------------ |
| `insert_to_book`                  | Add the entry of the new order.                        |
| `match_and_rest`, maker leaves 0  | Erase the entry of the maker.                          |
| `Cancel`                          | Erase the entry.                                       |
| `Reduce`, new leaves > 0          | No change. The order keeps its place.                  |
| `Reduce`, new leaves = 0          | Erase the entry.                                       |
| `Replace`                         | Erase the old entry. The new order goes through `SubmitLimit` steps 2–3. |

### 2.5 Ph4 scope

- Ph4: the locator, `Cancel`, `Reduce`, `Replace`, and the `Uncross` checks #1–#3.
- Ph8: the uncross. Until Ph8, an `Uncross` that passes its checks stops the process.
- Ph4 exit: each golden trace and the reject-sequence test pass on `Engine<MapSideBook>`. `audit()` is empty after each command.
