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

## 3. Text formats, replay and digests (Ph5)

### 3.1 Purpose

Replay proves that the engine is deterministic: the same command log gives the same events and the same state on each run and on each engine. The text of SPEC §8 is the comparison artifact. A digest is a short form of the text, for regression checks.

### 3.2 Interface

| File                    | Member                                        | Contract                                                                                       |
| ----------------------- | --------------------------------------------- | ---------------------------------------------------------------------------------------------- |
| `parser.hpp`            | `parse_command(line)` (`noexcept`)            | SPEC §8.1. Removes one `\r` at the end of the line (D11). Returns the command or the first error. No allocation. |
| `parser.hpp`            | `format_command(out, command)`                | Appends the line of the command, without `\n`. `parse_command` of that line gives the command. |
| `parser.hpp`            | `for_each_line(buf, f)`                       | Calls `f(line)` for each line of `buf`, without `\n`. Delivers a last line that has no `\n`. A `\n` at the end of `buf` does not start a line. If `f` returns false, it stops (D6). Returns the number of lines given to `f`. |
| `canonical.hpp`         | `append_event(out, envelope)`                 | Appends the event line of SPEC §8.2, with `\n`.                                                |
| `canonical.hpp`         | `append_state_header`, `append_level`, `append_order` | Append the lines of SPEC §8.3. The engine and the oracle use the same functions.      |
| `canonical.hpp`         | `fnv1a64(bytes, h)` (`constexpr`, `noexcept`) | Continues the hash `h` over `bytes`. `fnv1a64(a + b) == fnv1a64(b, fnv1a64(a))`.               |
| `engine.hpp`            | `Engine::canonical_state(out) const`          | Appends the state text of SPEC §8.3.                                                           |
| `replay.hpp`            | `replay_log(log, config, texts)`              | Runs the log on `MapEngine`. Returns the counts and the two digests, or the first parse error with its line number (D7). No file I/O. If `texts` is not null, it also gets the two texts (D8). |
| `apps/venue_tools.cpp`  | `venue_tools gen <seed> <count>`              | Writes `<count>` commands of a seeded generator to stdout.                                     |
| `apps/venue_tools.cpp`  | `venue_tools replay <file>`                   | Reads the file and calls `replay_log`. Writes the counts and the two digests.                  |
| `apps/venue_tools.cpp`  | `venue_tools replay <file> --text <e> <s>`    | Also writes the event text to `<e>` and the state text to `<s>`, for a diff (D8).               |

- D6 (a): the callback of `for_each_line` returns `bool`. The stop is part of the contract, and no line runs after an error.
- D7 (a): the replay loop is in the library. The tests call it in the process. Ph10 recovery and the Round 2 benchmark use it again.
- D11 (b): `parse_command` removes the `\r` of a `\r\n` line end. All callers then get the same rule: replay, the fuzz target and the Ph10 journal.
- D8 (a): `replay_log` has an optional sink for the texts. The text in a diff is the text that the digest covers. A second loop in `venue_tools` can drift from the digest.

### 3.3 Data flow

`docs/ARCHITECTURE.md` F5 shows the flow. Replay reads the whole file into one buffer. It does not copy a line: each line is a `std::string_view` into the buffer. For each command, replay appends the event lines to one `std::string`, continues the event digest over it, and then clears it. `clear()` keeps the capacity, so the buffer allocates only while it grows.

### 3.4 Cost

All of it is a cold path: replay and tests. `process()` does not call it.

| Operation                    | Time                                 | Heap                                   |
| ---------------------------- | ------------------------------------ | -------------------------------------- |
| `parse_command`              | O(length of the line)                | none                                   |
| `append_event`               | O(length of the line)                | only when the buffer grows             |
| `fnv1a64`                    | O(bytes); 0.56 GB/s (measured 2026-12-13, one dependency chain) | none        |
| `canonical_state`            | O(levels + orders)                   | only when the buffer grows             |

### 3.5 Failure behavior

- A parse error stops the replay. Replay writes the line number, the column and the error code to stderr, and exits with code 2.
- `parse_command` does not throw and does not allocate. It returns each error as a value.
- The append functions can throw `std::bad_alloc`. On this cold path, the process then stops.

### 3.6 Properties

The tests check these properties:

1. For each command `c`: `parse_command(format_command(c)) == c`.
2. For each line that `parse_command` accepts: `format_command(parse_command(line))` is the line without its last `\r` (D11). D3 gives one spelling for each integer (SPEC §8.1).
3. The same log gives the same event digest and state digest on each run.
4. After each command of each golden trace, the oracle and `MapEngine` give the same state text.

### 3.7 Ph5 scope

- Ph5: SPEC §8, the parser, the event and state text, the digests, `venue_tools`, then the public-feed rebuild and the event ledger (§4).
- Ph6: `\r\n` line ends (D11), the fuzz target and its corpus (§5).
- Ph10: the snapshot (state text + ID state).
- Ph5 exit: the same log gives the same digests twice; the ledger is clean on the golden traces.

## 4. Contract checkers (Ph5)

### 4.1 Purpose

The oracle and the engine come from the same SPEC. A misreading of the SPEC can go into both, and then the differential test passes. The two checkers read only the event stream and check the contract itself. They are test code in `tests/`, and they share only the message types with the product.

### 4.2 Interface

| File                   | Function                                   | Contract                                                                                      |
| ---------------------- | ------------------------------------------ | --------------------------------------------------------------------------------------------- |
| `ledger.hpp`           | `EventLedger::add(result)`                 | Checks the events of one command. Returns an empty string, or the first fault with its venue sequence. |
| `public_feed_book.hpp` | `PublicFeedBook::apply(events)`            | Applies the public events and skips the private events. Returns an empty string, or the first fault. |
| `public_feed_book.hpp` | `PublicFeedBook::append_book(out)`         | Appends the book as `L` lines and `O <id> <leaves>` lines, front to back.                     |
| `stream_check.hpp`     | `book_view(state_text)`                    | The part of the state text that a public feed can know.                                       |
| `stream_check.hpp`     | `StreamCheck::add(result, state_text)`     | Runs the ledger and the feed book, then compares the feed book with `book_view(state_text)`.  |
| `stream_check.hpp`     | `Watched<Venue>`                           | A venue whose `process()` runs a `StreamCheck` and stops the test at the first fault.         |

- D9 (b): the feed book compares L3, with the queue order, not only L2. SPEC §6.1 fixes the queue rules, so a public client can know each queue position. This is a deviation from the blueprint (L2 only).
- D10 (a): the ledger checks the rules in §4.3 only. It does not check the order of all events of a command (SPEC §6.2). Such a check must match orders, and then it can share a misreading with the oracle.

### 4.3 Rules

The ledger:

- Venue sequences are consecutive from 1 across both channels. Match IDs are consecutive from 1. The type of each event agrees with its channel.
- A rejected command makes one private reject event and no other event. An accepted command makes no reject event.
- `ACCEPT` and `REPLACED` are the first event of their command. An ID is accepted one time only.
- A fill group has 4 events: PRV maker, PRV taker, PUB `EXEC`, PUB `TRADE`. All 4 have the same match ID and quantity. The price is the maker price and inside the limit of the taker. The aggressor is the side of the taker.
- `EXEC` leaves = leaves − fill. `CANCELED` removes all the leaves. `REDUCED`: new leaves = new total − filled, removed = old leaves − new leaves. `REPLACED`: the new order keeps the side and the filled quantity.
- Each public quantity agrees with the private quantity of the same order in the same command.
- After each command, an order with a private event in the command is live if and only if it is in the public book.

The feed book:

- `ADD` puts the order at the back of its queue. `REPLACE` removes the old order and puts the new order at the back. `EXEC` and `CANCEL` keep the place.
- An `EXEC` hits the front order of the best level of its side. This is price-time priority, and a public client can check it.
- A full `EXEC` removes the order. A `CANCEL` of all the quantity is a fault: it must be a `DELETE`.
- An event for an order that is not in the book is a fault. `TRADE` and `CROSS` do not change the book.

The two books need no compare with each other. The ledger rules make the leaves of the feed book equal to the leaves of the ledger after each command.

### 4.4 Where they run

| Test                                  | Checkers                                                          |
| ------------------------------------- | ----------------------------------------------------------------- |
| S3, 4 configurations × 30 seeds × 500 | `StreamCheck` after each command of the engine                    |
| The 13 golden traces                  | `Watched<Oracle>` and `Watched<MapEngine>`, after each command    |
| `test_contract.cpp` (C1 to C5)        | One planted fault for each rule. Each fault must name its rule.   |

## 5. Fuzz target (Ph6)

### 5.1 Purpose

The fuzzer makes inputs that the command generator does not make. The oracle and the contract checkers decide if the output is correct. Thus the fuzzer finds wrong results, not only crashes.

### 5.2 Input and properties

Byte 0 of an input selects the configuration. Bit 0 starts the venue in the auction, bit 1 selects `strictly_increasing` IDs, bit 2 selects the price collar [95, 105], and bit 3 selects a maximum quantity of 20. Small ranges put each limit near the values that the fuzzer makes. The fuzz configuration reserves space for 64 live orders, so that each input starts fast. The other bytes are a command log for `for_each_line`.

The target sends at most 256 lines of one input to the venues. A line that does not parse goes to no venue. Until Ph8, an `Uncross` goes to no venue that starts in the auction: there the engine stops at an accepted `Uncross` (fail-stop).

| Property | Check                                                                                               |
| -------- | --------------------------------------------------------------------------------------------------- |
| P1       | For each line, `parse_command` and the model parser give the same command or the same error.        |
| P2       | For each line that parses: `format_command` gives the line again, without its last `\r`.            |
| P3       | After each command, the oracle and `MapEngine` give the same events and the same state text.         |
| P4       | After each command, `StreamCheck` (§4) shows no fault for `MapEngine`.                               |
| P5       | After the last line, `MapEngine::audit()` is empty.                                                  |

A failed property writes the property and the line to stderr, and then calls `abort()`. libFuzzer then keeps the input as a crash file. ASan and UBSan stop the run at each memory error and each undefined operation.

### 5.3 Files and runs

| File or target                                     | Purpose                                                                                         |
| -------------------------------------------------- | ----------------------------------------------------------------------------------------------- |
| `fuzz/fuzz_venue.cpp`                              | The target. It keeps no state from one input to the next.                                       |
| `fuzz/venue.dict`                                  | The tokens of SPEC §8.1 and the integer limits, so that the fuzzer makes valid lines fast.       |
| `tools/make_corpus.py`                             | Writes the seed corpus byte for byte: 129 files. The build runs it into `build/<preset>/fuzz/seed`. The seeds are not in git. |
| `corpus/venue/regress`                             | Each crash file that the fuzzer finds. Put it here after the fix.                                |
| `fuzz` preset, target `fuzz-run`                   | Clang with libFuzzer, ASan and UBSan. `fuzz-run` runs the fuzzer for 60 s: the Ph6 exit check.   |
| ctest "fuzz: corpus replay"                        | Runs each seed and regress file one time through the same target, in each build.                 |

libFuzzer writes new inputs into the first directory. Thus `fuzz-run` gives it a work directory in the build tree first, and the seed and regress directories do not change. The script is the only source of the seeds: when the script or `venue_tools` changes, the build writes the seeds again.

### 5.4 Negative controls (2026-12-29)

A fuzzer that finds nothing proves nothing. Thus each control plants one bug, and the fuzzer must find it.

| Planted bug                                         | Seeds alone | `fuzz_venue`                        |
| --------------------------------------------------- | ----------- | ----------------------------------- |
| F38: a bare `\r` keeps its `\r`                      | found (P1)  | found in 0.05 s (P1)                |
| The collar rejects `max_price`                      | not found   | found in 0.6 s and 1.1 s (P3)       |
| The quantity check rejects `max_order_quantity`     | not found   | not found in 300 s (default limit); found in 11.6 s with bit 3 (P3) |

The third row is the reason for bit 3. A limit of 1,000,000,000 is far from the values that the fuzzer makes.

### 5.5 Cost

The fuzz build runs about 235 inputs each second (60 s run, 2026-12-29). The same inputs take 0.18 ms each without sanitizers. Under ASan at `-O1`, the state texts after each command take 42% of the time, and `StreamCheck` takes 34%.
