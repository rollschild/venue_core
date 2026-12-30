# `venue_core` architecture diagrams

This file holds only diagrams. `SPEC.md` gives the behavior. `DESIGN.md` gives the contracts, the costs and the reasons.

## Legend

```text
┌──────┐  built                                ┌┄┄┄┄┄┄┐  not built yet; the phase is in brackets: [Ph5]
══════→  hot path: one command, one thread     ──────→  other data flow
◆──────  owns                                  ○──────  points to (does not own)
╔══════╗ one thread, no locks, no clock        56 B     a measured size (GCC 16.2, glibc, 2026-11-29)
```

## Whiteboard order

| Slot | Draw these |
|---|---|
| 5-minute pitch | L0, L1, F1 |
| 20-minute deep dive | L0, L1, L1.1, L2.1, L3.1, L3.3, F1, F2, F4 |
| 45-minute system design | L0 to L3.5 in order, then F1 to F5 (F4.1 to F4.5 with F4, F5.1 to F5.4 with F5) |

## L0. Context

The venue in its world. Commands come in on one path. Events go out on two channels.

```text
  UPSTREAM                         THIS PROJECT                         DOWNSTREAM
 ┌─────────────────────┐                                              ┌─────────────────────┐
 │ order gateway (P2)  │──┐                                       ┌──→│ order owners        │
 │ or a command log    │  │                                       │   │ PRV: acks, fills    │
 └─────────────────────┘  │  ┌┄┄┄┄┄┄┄┄┄┄┄┄┄┄┐   ╔══════════════╗   │   └─────────────────────┘
                          ├═→┆ journal      ┆══→║ venue_core   ║═══┤
 ┌─────────────────────┐  │  ┆ [Ph10]       ┆   ║ engine       ║   │   ┌─────────────────────┐
 │ operator: Uncross   │──┘  └┄┄┄┄┄┄┬┄┄┄┄┄┄┄┘   ╚══════════════╝   └──→│ market data         │
 │ at the open [Ph8]   │            │                                  │ PUB: book, trades   │
 └─────────────────────┘            │ same commands                    │ → ITCH feed (P2)    │
                                    ↓                                  └─────────────────────┘
                           ┌┄┄┄┄┄┄┄┄┄┄┄┄┄┄┄┄┄┄┄┄┐
                           ┆ standby engine     ┆
                           ┆ digests compared   ┆
                           ┆ [Ph10]             ┆
                           └┄┄┄┄┄┄┄┄┄┄┄┄┄┄┄┄┄┄┄┄┘
```

## L1. The product

A command goes down the hot path in one thread. Ph5 adds the text paths around the engine.

```text
 ┌──────────────────────────────────────────────────────────────────────────────────────────┐
 │ apps/venue_tools         gen: write a seeded command log   replay: log ─→ digests        │
 └──────────────────────────────────────────────────────────────────────────────────────────┘
   text log ──→ ┌──────────────────────────────────────────┐
                │ parser.hpp                               │
                │ for_each_line ─→ parse_command           │
                └────────────────────┬─────────────────────┘
                                     │ VenueCommand (messages.hpp: 5 commands)
                                     ↓
 ╔═════════════════════════════════════════════════════════════════════════════════════════╗
 ║ Engine<BookT, IdMapT>   engine.hpp                                                      ║
 ║   process() ══→ apply(command) ══→ place_order<S> / handle_*<S> ══→ match_and_rest<S>   ║
 ║                                                                                         ║
 ║   ◆ bids_  BookT<Buy>    ◆ asks_  BookT<Sell>    ◆ locator_  IdMapT<Locator>            ║
 ║   ◆ used_ids_            ◆ phase_                ◆ events_  (reused buffer)             ║
 ╚═════════════════════════════════════════╤═══════════════════════════════════════════════╝
                                           │ ProcessResult{disposition, span<events_>}
                                           ↓
                ┌─────────────────────────────────┐     ┌────────────────────────┐
                │ canonical.hpp                   │────→│ fnv1a64                │──→ digests
                │ append_event, canonical_state   │     │ event and state digest │
                └─────────────────────────────────┘     └────────────────────────┘
```

## L1.1. Where commands come from

Each source and its path into the engine. Only tools, tests and recovery use text. The engine takes a `VenueCommand`, never text.

```text
 ┌──────────────────────────────────┐
 │ command log file                 │──── venue_tools replay reads it ──────────┐
 └──────────────────────────────────┘                                           │
 ┌──────────────────────────────────┐                                           │
 │ parser tests                     │──── text lines in the test ───────────────┤
 └──────────────────────────────────┘                                           │
 ┌──────────────────────────────────┐                                           │
 │ libFuzzer: fuzz_venue            │──── random bytes as a line ───────────────┤
 └──────────────────────────────────┘                                           │
 ┌┄┄┄┄┄┄┄┄┄┄┄┄┄┄┄┄┄┄┄┄┄┄┄┄┄┄┄┄┄┄┄┄┄┄┐                                           │
 ┆ journal recovery [Ph10]          ┆──── record: length, CRC-32C, line ────────┤
 └┄┄┄┄┄┄┄┄┄┄┄┄┄┄┄┄┄┄┄┄┄┄┄┄┄┄┄┄┄┄┄┄┄┄┘                                           ↓
                                                             ┌─────────────────────────────────────┐
                                                             │ for_each_line → parse_command       │
                                                             └──────────────────┬──────────────────┘
                                                                                │ VenueCommand
                                                                                ↓
 ┌──────────────────────────────────┐                                 ╔══════════════════════╗
 │ golden tests (C++ helpers)       │──── VenueCommand built in C++ ─→║ Engine::process()    ║
 └──────────────────────────────────┘                                 ║ takes a VenueCommand ║
 ┌┄┄┄┄┄┄┄┄┄┄┄┄┄┄┄┄┄┄┄┄┄┄┄┄┄┄┄┄┄┄┄┄┄┄┐                                 ║ never text           ║
 ┆ order gateway (P2 project)       ┆════ OUCH over TCP, binary decode ═→║                      ║
 └┄┄┄┄┄┄┄┄┄┄┄┄┄┄┄┄┄┄┄┄┄┄┄┄┄┄┄┄┄┄┄┄┄┄┘                                 ╚══════════════════════╝
                                     the hot path: binary in, no text, no parse
```

## L1.2. Ph5 components: who calls whom

Replay is the hub. The parser, the engine, the text functions and the hash do not call each other.

```text
 ┌───────────────────────────────────────────────────────────────────────────────────────────────┐
 │ apps/venue_tools: the process edge. Only this box does I/O: argv, files, stdout, exit codes   │
 │   gen <seed> <count>                                    replay <file>                         │
 └─────────┬────────────────────────────────────────────────────────┬────────────────────────────┘
           │ next()                                                 │ replay_log(bytes) returns expected<ReplayResult, ReplayError>
           ↓                                                        ↓
 ┌────────────────────────┐                    ┌──────────────────────────────────────────────┐
 │ CommandStream (tests/) │                    │ replay: replay.hpp, replay.cpp               │
 │ seeded VenueCommands   │                    │ the only box that calls all the boxes below  │
 └───────────┬────────────┘                    └───┬─────────────┬─────────────┬──────────┬───┘
             │ VenueCommand                        │ 1           │ 2           │ 3        │ 4
             ↓                                     ↓             ↓             ↓          ↓
 ┌────────────────────────┐   ┌─────────────────────────┐ ┌─────────────┐ ┌───────────┐ ┌─────────┐
 │ format_command         │   │ parser                  │ │ Engine      │ │ canonical │ │ fnv1a64 │
 │ (in parser) → text     │   │ for_each_line           │ │ process     │ │ append_   │ │         │
 │ "N,1,1,S,96,19,IOC\n"  │   │ parse_command           │ │ canonical_  │ │ event     │ │         │
 └────────────────────────┘   └─────────────────────────┘ │ state       │ │           │ │         │
                                                          └──────┬──────┘ └─────┬─────┘ └─────────┘
                                                                 │ append_level │
                                                                 └─────────────→┘
 1 split the bytes into lines, parse each line      2 run each command, then dump the state
 3 write each event as a line                       4 hash the event lines and the state text
```

One replay, in time order. Each arrow is a call or a return.

```text
 venue_tools   replay_log    for_each_line   parse_command   Engine    canonical   fnv1a64   message
      │             │              │               │            │          │          │
      │────────────→│              │               │            │          │          │      replay_log(bytes)
      │             │─────────────→│               │            │          │          │      for_each_line(log, f)
      │             │              │               │            │          │          │        memchr finds the next '\n'; line = a view into bytes
      │             │←─────────────│               │            │          │          │      f(line)
      │             │─────────────────────────────→│            │          │          │      parse_command(line)
      │             │←─────────────────────────────│            │          │          │      VenueCommand, or ParseError: f returns false, the loop stops
      │             │──────────────────────────────────────────→│          │          │      engine.process(command)
      │             │←──────────────────────────────────────────│          │          │      span<const VenueEventEnvelope>: valid until the next process
      │             │─────────────────────────────────────────────────────→│          │      append_event(text, e), for each event
      │             │────────────────────────────────────────────────────────────────→│      h = fnv1a64(text, h), then text.clear()
      │             │─────────────→│               │            │          │          │      f returns true: the next line
      │             │              │               │            │          │          │        ... the same for each line ...
      │             │←─────────────│               │            │          │          │      the number of lines given to f
      │             │──────────────────────────────────────────→│          │          │      engine.canonical_state(state)
      │             │              │               │            │─────────→│          │      append_state_header, append_level, append_order
      │             │────────────────────────────────────────────────────────────────→│      state digest = fnv1a64(state)
      │←────────────│              │               │            │          │          │      ReplayResult, or ReplayError{line_number, ParseError}
```

Who owns each buffer. A view (○) must not outlive its owner (◆).

```text
 ┌──────────────────────────────────────┐
 │ venue_tools::replay()                │
 │ ◆ std::string bytes  (the whole file)│ ○───────────────────────┐ line: string_view into bytes, no copy
 └──────────────────┬───────────────────┘                         │
                    │ string_view log  (no copy)                  │
                    ↓                                             │
 ┌──────────────────────────────────────┐                         │
 │ replay_log()                         │                         │
 │ ◆ MapEngine engine                   │                         │
 │ ◆ std::string text  (one command)    │    clear() after each command: the capacity stays
 │ ◆ std::string state (end of run)     │                         │
 │ ◆ std::uint64_t h   (8 bytes)        │    the whole hash state, carried from line to line
 │ ◆ the lambda f  (captures by &)      │←────────────────────────┘
 └──────────────────┬───────────────────┘
                    │ owns
                    ↓
 ┌──────────────────────────────────────┐
 │ Engine                               │
 │ ◆ events_  (reused vector)           │ ○──→ span<const VenueEventEnvelope> in ProcessResult
 │ ◆ bids_, asks_, locator_, counters   │      valid until the next process(): use it at once
 └──────────────────────────────────────┘
```

The error path (DESIGN.md §3.5).

```text
 for_each_line gives a line
          │
          ↓
 ┌─────────────────┐  no   ┌──────────────────────────────────┐   ┌─────────────────────────────────┐
 │ parse_command   │──────→│ keep ReplayError{n, ParseError}  │──→│ for_each_line stops at once     │
 │ gives a command?│       │ f returns false                  │   │ (no later line runs)            │
 └────────┬────────┘       └──────────────────────────────────┘   └────────────────┬────────────────┘
          │ yes                                                                    │
          ↓                                                                        ↓
 ┌─────────────────┐       ┌──────────────────────────────────┐   ┌─────────────────────────────────┐
 │ process,        │       │ end of buf: canonical_state,     │   │ replay_log returns the error    │
 │ append, hash    │       │ fnv1a64 → ReplayResult           │   │ venue_tools: "line 3, column 5: │
 │ f returns true  │       │ venue_tools prints, exit 0       │   │ bad_integer", exit 2            │
 └────────┬────────┘       └──────────────────────────────────┘   └─────────────────────────────────┘
          │ next line, or the end of buf ─→ (box at the right)
          ↓
```

```text
 compile time: who includes whom (an arrow points to the included header)

 layer 3   apps/venue_tools.cpp ──→ replay.hpp, parser.hpp, canonical.hpp, tests/command_stream.hpp
 layer 2   src/replay.cpp ──→ replay.hpp ──→ parser.hpp          (the loop body adds engine.hpp, canonical.hpp)
 layer 1   engine.hpp ──→ canonical.hpp, side_books.hpp, id_maps.hpp, fifo.hpp
           parser.hpp ──→ messages.hpp                            src/parser.cpp ──→ canonical.hpp
 layer 0   canonical.hpp ──→ messages.hpp ──→ types.hpp

 parser.hpp does not include engine.hpp, and engine.hpp does not include parser.hpp.
 Thus the engine never sees text, and the parser never sees the book.
```

## L2.1. Engine: one command

The path of one command through the engine. No state changes before the last check passes.

```text
 process(command) noexcept
   │ events_.clear()
   ↓
 std::visit ─┬─→ apply(SubmitLimit) ─┐
             ├─→ apply(Cancel)       │  checks in SPEC §3 order
             ├─→ apply(Reduce)       ├─ first failure ──→ emit(PRV reject) ──→ return Rejected
             ├─→ apply(Replace)      │
             └─→ apply(Uncross)      │  pass
                                     ↓
       ┌────────────────────────────────────────────────────────────────────────────────────────────────┐
       │ Cancel, Reduce, Replace:  locator_.find(id) ─→ std::visit(BidLoc | AskLoc) ─→ constexpr Side S │
       └─────────────────────────────┬──────────────────────────────────────────────────────────────────┘
                                     │
           ┌─────────────────┬───────┴─────────┬──────────────────┐
           ↓                 ↓                 ↓                  ↓
   place_order<S>     remove_order<S>   handle_reduce<S>   handle_replace<S>
           │                 ↑                 │                  │ remove_order<S>, then
           ↓                 └─────────────────┘                  │ match or rest
   match_and_rest<S> ←────────────────────────────────────────────┘
           │ remainder, GTC
           ↓
   insert_to_book<S> ──→ locator_.emplace
   each step ──→ emit(channel, event) ──→ events_.push_back, ++next_venue_sequence_
   end ──→ return ProcessResult{Accepted, span(events_)}
```

## L2.2. Trading phases

The phase decides if an order can match.

```text
   start_in_auction = true                           start_in_auction = false
            │                                                  │
            ↓                                                  ↓
 ┌──────────────────────────┐   Uncross{reference}   ┌──────────────────────────┐
 │ PreOpen                  │ ══════════════════════→│ Continuous               │
 │ GTC orders rest          │   one clearing price   │ match on arrival         │
 │ no match; book can cross │   PUB Cross [Ph8]      │ book never crossed       │
 │ IOC rejected             │                        │ Uncross rejected         │
 └──────────────────────────┘                        └──────────────────────────┘
 Today: an Uncross that passes checks #1–#3 calls std::abort(). Ph8 builds the uncross.
```

## L3.1. Side book: `MapSideBook<S>`

One side of the book. A map node holds a price level. A list node holds an order.

```text
 MapSideBook<Buy> ◆── std::map<Price, Level, Cmp>     Cmp = better<Buy>: higher price first
                                                      best_handle() = begin()
   map node 80 B (96-B chunk)
 ┌──────────────────────┬─────────┬─────────────────────────────────────┐
 │ parent, left, right, │ key     │ Level 40 B: price, total,           │
 │ color                │ Price   │ fifo (std::list) ───────────────────┼──┐
 └──────────────────────┴─────────┴─────────────────────────────────────┘  │
                                                                           ↓
   list node 72 B (80-B chunk)          front = oldest = first to trade
 ┌──────┬──────┬──────────────────┐   ┌──────┬──────┬──────────────────┐
 │ prev │ next │ RestingOrder 56 B│←─→│ prev │ next │ RestingOrder     │←─→ ...
 └──────┴──────┴──────────────────┘   └──────┴──────┴──────────────────┘
 One level = 1 map node + N list nodes. Each node is a separate heap block.
```

## L3.2. `RestingOrder` bytes

The 56 bytes of one resting order. The canonical text reads the fields, never the bytes.

```text
 offset 0       8  9             16      24      32      40      48      56
        ├───────┼──┼─────────────┼───────┼───────┼───────┼───────┼───────┤
        │ id    │sd│ padding 7 B │ price │ total │filled │leaves │ prio  │
        └───────┴──┴─────────────┴───────┴───────┴───────┴───────┴───────┘
  sd = side (1 B). Padding: unspecified content; never hashed, compared or written.
```

## L3.3. Order locator

The locator finds a live order by ID in O(1) average. It points into the books. It owns nothing in them.

```text
 locator_ = StdIdMap<Locator> ◆── std::unordered_map<OrderId, Locator, OrderIdHash>

  buckets        hash node (heap)
 ┌───┐        ┌──────┬─────────┬──────────────────────────────────────┐
 │ ● ├───────→│ next │ OrderId │ Locator 24 B = variant<BidLoc,AskLoc>│
 ├───┤        └──────┴─────────┤ level_handle ○──┐  fifo_it ○──┐      │
 │ ∅ │                         └─────────────────┼─────────────┼──────┘
 ├───┤                                           ↓             ↓
 │ ● ├──→ ...                        map node (Level)    list node (RestingOrder)
 └───┘
 reserve(expected_live_orders) at startup. rehashes() stays 0 after startup.
```

## L3.4. Text formats

The three texts of SPEC §8. Each value has one spelling, so equal states give equal bytes.

```text
   Command line (SPEC §8.1): parse_command ─→ VenueCommand ─→ format_command ─→ the same line

     N,7,42,B,10100,25,GTC
     │ │ │  │ │     │  └───→ tif        GTC | IOC
     │ │ │  │ │     └──────→ qty        u64
     │ │ │  │ └────────────→ price      i64, signed
     │ │ │  └──────────────→ side       B | S
     │ │ └─────────────────→ order_id   u64
     │ └───────────────────→ cmd_seq    u64
     └─────────────────────→ type       N C D R U

   Event line (SPEC §8.2):  #12 PUB TRADE match=3 px=10100 qty=25 aggr=B
                            ─┬─ ─┬─ ──┬── ──────────────┬───────────────
                             │   │    │                 └ key=value pairs, a fixed order per type
                             │   │    └ the event type
                             │   └ channel from the envelope: PRV | PUB
                             └ venue sequence

   State text (SPEC §8.3):  venue_core.state v1
                            seq cmd=7 prio=12 event=40 match=3 phase=C   ← hidden counters
                            L B 10100 25 2                               ← bids, best first
                            O 42 20 0 20 9                               ← its orders, FIFO order
                            O 43 5 0 5 11
                            L A 10101 10 1                               ← asks, best first
                            O 44 10 0 10 10
```

## L3.5. Command line parser: `LineReader`

`parse_command` reads one line from left to right. The first error sticks, so each `read_*` function is one braced initializer with no error checks.

```text
 ┌──────────────────────────────────────────────────────────────────────────────┐
 │ parse_command(line) noexcept                                                 │
 │   0  one '\r' at the end     ─→ removed (D11)                                │
 │   1  line.empty()            ─→ empty_line@0                                 │
 │   2  switch (r.type())       ─→ read_submit | read_cancel | read_reduce      │
 │                                 read_replace | read_uncross                  │
 │   3  r.finish()              ─→ trailing_characters if a field is pending    │
 │   4  r.error() ? unexpected(*error) : command                                │
 └───────────────────────────────────────┬──────────────────────────────────────┘
                                         │ read_*: one braced initializer, so the reads run left to right
                                         ↓
 ┌──────────────────────────────────────────────────────────────────────────────┐
 │ LineReader (one line, no allocation)                                         │
 │                                                                              │
 │   type()   u64() / i64()   side()   tif()       field readers: errors in     │
 │                 │                               the content, at field_col_   │
 │                 └─→ integer<Int>(): D3, D4, from_chars                       │
 │                                                                              │
 │   next_field()      the only writer of the cursor; missing_field@size        │
 │   fail(code, col)   keeps only the first error                               │
 │                                                                              │
 │   ◆ line_   ◆ pos_   ◆ field_pending_   ◆ field_col_   ◆ error_              │
 └──────────────────────────────────────────────────────────────────────────────┘

 Cursor over "C,12,5,9"     index   0 1 2 3 4 5 6 7
                            char    C , 1 2 , 5 , 9

   call         returns   field_col_   pos_   pending
   (start)        —           0          0     true
   type()        'C'          0          2     true     ',' at 1
   u64()          12          2          5     true     ',' at 4
   u64()          5           5          7     true     ',' at 6
   finish()       —           5          7     true     → trailing_characters@6 (pos_ − 1)

 Sticky error over "N,7,1,X,1,1,GTC"
   type() 'N' → u64() 7 → u64() 1 → side() "X": bad_side@6 → i64() 0 → u64() 0 → tif() {} → finish(): no change
   After the first error, next_field() gives nullopt and each reader gives a zero value.
```

## F1. `SubmitLimit` that trades, then rests

A buy takes one ask, then rests its remainder. The events come out in this order.

```text
 caller        Engine         asks_         bids_       locator_       events_
    │             │             │             │             │             │
    ├────────────→│             │             │             │             │   SubmitLimit: buy 10 @ 101, GTC
    │             ●             │             │             │             │   checks #1–#5 pass; accept_id(id)
    │             ├──────────────────────────────────────────────────────→│   PRV OrderAccepted
    │             ├────────────→│             │             │             │   best_handle(): the best ask, 4 @ 100
    │             ●             │             │             │             │   crosses<Buy>(101, 100): fill 4 at the maker price, 100
    │             ├──────────────────────────────────────────────────────→│   PRV OrderExecuted (maker)   ┐
    │             ├──────────────────────────────────────────────────────→│   PRV OrderExecuted (taker)   │  one fill group:
    │             ├──────────────────────────────────────────────────────→│   PUB OrderExecuted (maker)   │  four events, one match_id
    │             ├──────────────────────────────────────────────────────→│   PUB Trade                   ┘
    │             ├────────────→│             │             │             │   maker leaves 0: pop it from the FIFO; the level is empty: erase_level
    │             ├────────────────────────────────────────→│             │   erase(maker)
    │             ●             │             │             │             │   no more asks; taker leaves 6, GTC: rest the remainder
    │             ├──────────────────────────→│             │             │   insert_to_book: 6 @ 101, at the back of the FIFO
    │             ├────────────────────────────────────────→│             │   emplace(taker id, BidLoc)
    │             ├──────────────────────────────────────────────────────→│   PUB AddOrder 6 @ 101
    │←────────────┤             │             │             │             │   return ProcessResult{Accepted, span(events_)}
    │             │             │             │             │             │
```

## F2. `Replace`: two outcomes

The old order leaves the book first. Then the new order trades or rests.

```text
 Replace{old_id, new_id, price, new_total, tif}
   │ checks #1–#7 pass (old order live, new total > filled, ...)
   ↓
 remove_order<S>(old) ──→ PRV OrderReplaced
   │
   ├─ Continuous, and (the new price crosses the best maker, or tif = IOC)
   │      PUB OrderDeleted(old_id) ──→ match_and_rest<S>(new order)   as F1, from the fills
   │
   └─ else (PreOpen, or GTC that does not cross)
          PUB OrderReplaced(old_id ─→ new_id) ──→ insert_to_book<S>   new priority, back of queue
 The new order keeps the side and the filled quantity. The old ID is terminal.
```

## F3. Failure and recovery

What happens when a check fails, and when an allocation fails.

```text
 command ──→ all checks (no state change) ──fail──→ PRV reject; state unchanged; Rejected
                   │ pass
                   ↓
             change state + emit ──bad_alloc──→ noexcept ──→ std::terminate ──→ abort
                   │ ok                                                           │
                   ↓                                         state partly changed │
             return span(events_)                            nobody reads events_ │
                                                                                  ↓
                                                           ┌┄┄┄┄┄┄┄┄┄┄┄┄┄┄┄┄┄┄┄┄┄┄┄┄┄┄┄┄┄┄┄┄┄┄┄┄┄┄┄┄┄┄┄┄┄┐
                                                           ┆ restart ─→ replay the journal ─→ same state ┆
                                                           ┆ [Ph10]                                      ┆
                                                           └┄┄┄┄┄┄┄┄┄┄┄┄┄┄┄┄┄┄┄┄┄┄┄┄┄┄┄┄┄┄┄┄┄┄┄┄┄┄┄┄┄┄┄┄┄┘
```

## F4. Verification architecture

How the tests prove the engine correct. The oracle and the engine share only the types, the messages and the spec.

```text
                             ┌───────────────┐
                             │ docs/SPEC.md  │
                             └───────┬───────┘
            ┌────────────────────────┼─────────────────────────┐
            ↓                        ↓                         ↓
 ┌─────────────────────┐  ┌─────────────────────┐  ┌─────────────────────────┐
 │ testing::Oracle     │  │ MapEngine (product) │  │ golden traces           │
 │ flat vector, scan   │  │ + audit()           │  │ docs/golden_traces.md   │
 └──────────┬──────────┘  └──────────┬──────────┘  └────────────┬────────────┘
            │ events                 │ events                   │ expected events
            ↓                        ↓                          ↓
 ┌────────────────────────────────────────────────────────────────────────────┐
 │ test_golden.cpp: each trace × {Oracle, MapEngine} × {reserve 2^16, 0}      │
 │ check_audit() after each command                                           │
 └────────────────────────────────────────────────────────────────────────────┘
 ┌─────────────────┐ ┌────────────────┐ ┌─────────────────┐ ┌┄┄┄┄┄┄┄┄┄┄┄┄┄┄┄┄┄┐ ┌──────────┐
 │ event ledger    │ │ PublicFeedBook │ │ digests         │ ┆ differential    ┆ │ fuzz     │
 │ event contract  │ │ PUB events ─→  │ │ same log twice, │ ┆ random logs:    ┆ │ P1 to P5 │
 │ on each stream  │ │ L3 book        │ │ same digests    │ ┆ oracle = engine ┆ │ on each  │
 │                 │ │                │ │                 │ ┆ [Ph7]           ┆ │ input    │
 └─────────────────┘ └────────────────┘ └─────────────────┘ └┄┄┄┄┄┄┄┄┄┄┄┄┄┄┄┄┄┘ └──────────┘
```

## F4.1. Parser verification

How the tests prove `parse_command` correct. The model parser has a different structure, so one bug cannot hide in both. The hand table checks the model too.

```text
                               ┌───────────────────────┐
                               │ docs/SPEC.md §8.1     │
                               └───────────┬───────────┘
              ┌────────────────────────────┼────────────────────────────┐
              ↓                            ↓                            ↓
 ┌─────────────────────────┐  ┌─────────────────────────┐  ┌─────────────────────────┐
 │ testing::model_parse    │  │ parse_command (product) │  │ SPEC table: 88 rows     │
 │ split, then check       │  │ LineReader, one pass    │  │ written by hand         │
 └────────────┬────────────┘  └────────────┬────────────┘  └────────────┬────────────┘
              │                            │                            │
              ↓                            ↓                            ↓
 ┌───────────────────────────────────────────────────────────────────────────────────┐
 │ test_parser.cpp                                                                   │
 │   T1 SPEC table ─→ product and model      T2 parse(format(c)) == c                │
 │   T3 format(parse(line)) == line          T4 product == model on gen_line         │
 │   T5 noexcept, 0 allocations, 10 000-byte lines                                   │
 └───────────────────────────────────────────────────────────────────────────────────┘
```

## F4.2. Digest verification

`test_canonical.cpp` checks `fnv1a64` and `append_hex64` against SPEC §8.4 and a slow model.

```text
 ┌──────────────────────┐   ┌──────────────────────────┐   ┌──────────────────────────┐
 │ SPEC §8.4 vectors    │   │ model_fnv1a64 (test)     │   │ properties               │
 │ "", "a", "foobar",   │   │ std::uint8_t bytes:      │   │ chaining at each split   │
 │ "\xff", "\x80"       │   │ no sign can get in       │   │ one bit changed → new h  │
 └──────────┬───────────┘   └────────────┬─────────────┘   └────────────┬─────────────┘
            │ STATIC_REQUIRE             │ = fnv1a64                    │ random bytes, seeds
            ↓                            ↓                              ↓
 ┌─────────────────────────────────────────────────────────────────────────────────────┐
 │ test_canonical.cpp                                                                  │
 │   D1 vectors at compile time      D2 256 bytes, 20 000 random cases, 1 MiB = model  │
 │   D3 chaining: each split point, 4 KiB parts      D4 a change of one bit            │
 │   D5 hex: 16 lowercase digits, leading zeros, read back                             │
 └─────────────────────────────────────────────────────────────────────────────────────┘

 planted bug                caught by
 ─────────────────────────  ──────────────────────────────────────
 no unsigned char cast      D1 "\xff", D2      (not by "", "a", "foobar")
 multiply, then XOR (FNV-1) D1, D2
 seed ignored               D1 chained vector, D3
 even prime                 D1, D2, D4
 a byte skipped             D1, D2, D3, D4
 no leading zeros in hex    D5
```

## F4.3. State verification

Two independent checks of the state text. The oracle finds a bug in the engine. The hand-written texts find a bug in the shared text functions.

```text
 ┌──────────────────────────┐   ┌──────────────────────────┐   ┌──────────────────────────┐
 │ golden_traces.md         │   │ Oracle::canonical_state  │   │ CommandStream (test)     │
 │ texts written by hand    │   │ flat list: filter, sort, │   │ new IDs from a counter,  │
 │ (S2, in test_golden.cpp) │   │ group, SUM of the leaves │   │ recent IDs, narrow band  │
 └────────────┬─────────────┘   └────────────┬─────────────┘   └────────────┬─────────────┘
              │ ==                           │ == after each command        │ 4 configs × 30 seeds × 500
              ↓                              ↓                              ↓
 ┌───────────────────────────────────────────────────────────────────────────────────────┐
 │ MapEngine::canonical_state: STORED level.total, fifo.size() (D5)                      │
 │ S1 empty venue   S3 events + state + digests = oracle   S4 append   S5 no ID state    │
 └───────────────────────────────────────────────────────────────────────────────────────┘

 planted bug                          S3 (oracle)   S2 (by hand)
 ───────────────────────────────────  ────────────  ────────────
 engine dump: wrong side or count    caught        caught
 engine: reduce or fill keeps total   caught        caught
 engine: no new priority on rest      caught        caught
 shared append_level / append_order   NOT caught    caught         both sides call the same function
 shared append_state_header           NOT caught    caught
```

### F4.4. Contract checkers

The differential test finds a bug in one venue. The checkers find a bug that both venues share: they check the SPEC, not an agreement.

```text
                         one command
                             │
              ┌──────────────┴──────────────┐
              ↓                             ↓
       ┌─────────────┐               ┌─────────────┐
       │ Oracle      │               │ MapEngine   │
       └──────┬──────┘               └──────┬──────┘
              │ events                      │ events, state text
              └───────→ equal? ←────────────┤                 S3: a bug in ONE venue
                                            │
                     ┌──────────────────────┴───────────────────────┐
                     ↓ all events                                   ↓ PUB events only
        ┌─────────────────────────────────┐          ┌─────────────────────────────────┐
        │ EventLedger         ledger.hpp  │          │ PublicFeedBook                  │
        │ sequences, match IDs, channels  │          │ ADD → back of the queue         │
        │ fill group: 4 events, 1 match   │          │ EXEC, CANCEL → keep the place   │
        │ leaves, removed, filled         │          │ REPLACE → back of the queue     │
        │ live = in the public book       │          │ full EXEC → remove              │
        │                                 │          │ EXEC → front of the best level  │
        └────────────────┬────────────────┘          └────────────────┬────────────────┘
                         │ "" or the first fault                      │ L3 book, queue order
                         ↓                                            ↓
                 a bug in BOTH venues                  = book_view(state text) of the engine?

 StreamCheck runs both after each command:  S3 (4 configs × 30 seeds × 500)  and  Watched<Venue> in the 13 golden traces
 proof: the same IOC bug in engine AND oracle → S3 without the checkers passes; with them: "CANCELED qty 10 != leaves 8"
 proof: a last-first queue in engine AND oracle → S3 without the front check passes; with it: "EXEC is not on the front order of the best level"
```

### F4.5. Fuzz target

One input of `fuzz_venue` (docs/DESIGN.md §5). libFuzzer changes the bytes. The properties decide if the output is correct.

```text
 input: [config byte][command log bytes]
     │              │
     ↓              ↓ for_each_line: at most 256 lines
 ┌──────────────────┐   one line
 │ config_of()      │     │
 │ bit 0 auction    │     ↓
 │ bit 1 IDs        │ ┌──────────────────────────────────────────────┐
 │ bit 2 [95, 105]  │ │ P1 parse_command(line) = model_parse(line)   │
 │ bit 3 qty max 20 │ └─────────────────────┬────────────────────────┘
 │ 64 live orders   │                       │ an error: the next line, no venue
 └──────────────────┘                       ↓ command c
                      ┌──────────────────────────────────────────────┐
                      │ P2 format_command(c) = line without its \r   │
                      └─────────────────────┬────────────────────────┘
                            ┌───────────────┴───────────────┐
                            ↓                               ↓
                     ┌─────────────┐                 ┌─────────────┐
                     │ Oracle      │                 │ MapEngine   │──→ P4 StreamCheck: ledger, feed book, book compare
                     └──────┬──────┘                 └──────┬──────┘
                            └──── P3 events and state ──────┘
                                           │ after the last line
                                           ↓
                                   P5 MapEngine::audit() is empty

 a failed property ─→ stderr: property, line, detail ─→ abort() ─→ libFuzzer saves the input
 seeds (make_corpus.py, at build time) + corpus/venue/regress (git) ─→ ctest "fuzz: corpus replay" in each build
```

## F5. Replay and digests

One log gives two digests. The same log must give the same digests on each run and on each engine.

```text
 venue_tools replay <file>          cold path; it calls the hot path one time for each line

 ┌──────────────────────────┐
 │ command log file         │
 └────────────┬─────────────┘
              │ read one time into buf                     replay ◆── buf
              ↓
 ┌──────────────────────────┐
 │ for_each_line            │  memchr finds each '\n'
 └────────────┬─────────────┘
              │ string_view line, without '\n'             line ○── buf (no copy)
              ↓
 ┌──────────────────────────┐
 │ parse_command            │──→ ParseError ─→ stderr: line, column, code ─→ exit 2
 └────────────┬─────────────┘
              │ VenueCommand, a value on the stack
              ↓
 ╔══════════════════════════╗
 ║ Engine::process          ║  the hot path; it has no text
 ╚════════════╤═════════════╝
              │ span<const VenueEventEnvelope>             span ○── engine events_ (valid to the next process)
              ↓
 ┌──────────────────────────┐
 │ append_event             │  one line for each event
 └────────────┬─────────────┘
              │ std::string text: the event lines of one command    replay ◆── text
              ↓
 ┌──────────────────────────┐
 │ h = fnv1a64(text, h)     │  then text.clear(): the capacity stays
 └────────────┬─────────────┘
              │ uint64_t h: 8 bytes, the full hash state, carried to the next line
              ↓
        event digest

 after the last line:
 ┌──────────────────────────┐  std::string state  ┌──────────────────────────┐
 │ Engine::canonical_state  │───────────────────→│ fnv1a64(state)           │──→ state digest
 │ D5: stored totals        │                    │ starts at the basis      │
 └──────────────────────────┘                    └──────────────────────────┘

 output: counts, append_hex64(event digest), append_hex64(state digest)    16 lowercase hex digits each
```

### F5.1. Who calls whom

Only `replay_log` knows all the parts. The parser, the engine and the hash do not call each other. `venue_tools` owns the file and the exit code (D7).

```text
 venue_tools replay <file> [--text <e> <s>]
 │
 ├─ bytes = read the file                          one allocation    ── fail → exit 1
 ├─ r = replay_log(bytes, config, texts or null)
 │   │
 │   ├─ engine = MapEngine{config}, text = "", h = fnv_offset_basis
 │   ├─ n = for_each_line(bytes, [&](string_view line) {
 │   │     ├─ c = parse_command(line)              no allocation, no throw
 │   │     ├─ if (!c) → keep the error → return false
 │   │     ├─ res = engine.process(*c)
 │   │     ├─ for each event e in res.events:      valid until the next process
 │   │     │     └─ append_event(text, e)
 │   │     ├─ h = fnv1a64(text, h)
 │   │     ├─ if (texts) texts->events += text     D8
 │   │     ├─ text.clear()                         keeps the capacity
 │   │     └─ return true
 │   │  })
 │   ├─ error kept → unexpected{line n, column, code}
 │   ├─ engine.canonical_state(state)
 │   ├─ if (texts) texts->state += state           D8
 │   └─ return {n commands, events, h, fnv1a64(state)}
 │
 ├─ r is an error → write "line N, column C: code"  ── exit 2
 ├─ --text → write texts->events to <e>, texts->state to <s>   ── fail → exit 1
 └─ write the counts and the two digests            ── exit 0

 memory: bytes + one text buffer + 8 bytes of hash, for a log of any length (without --text)
```

### F5.2. Chaining

The `hash` argument continues a hash. Thus replay hashes the text of one command, and then clears it.

```text
 basis ─→ fnv1a64(line 1) ─→ h1 ─→ fnv1a64(line 2, h1) ─→ h2 ─→ ... ─→ hN

 hN == fnv1a64(line 1 + line 2 + ... + line N)        fnv1a64(a + b) == fnv1a64(b, fnv1a64(a))

 for each byte:   h = h XOR byte    then    h = h × 0x100000001b3 (mod 2^64)
                  ↑ unsigned char: a byte 0xFF is 255, never -1
```

### F5.3. Why a digest of the text

```text
 what to compare      result
 ───────────────────  ─────────────────────────────────────────────────────────────────────
 engine bytes         no:  node addresses and padding change on each run; each engine has its own layout
 full event text      yes: exact, but large: approx. 135 MB for 1M commands (assumption: 3 events, 45 B each)
 digest of the text   yes: 16 hex digits; it finds a difference, the text shows where

 run A ─→ digest A ─┐
                    ├─→ equal ─→ same behavior
 run B ─→ digest B ─┘     │
                          └ different ─→ write both texts ─→ diff ─→ the first different line

 the same check:  run twice (Ph5 exit)   MapEngine vs oracle   golden digests in CI   restart vs no restart (Ph10)
```

### F5.4. What a digest is compared to

A digest alone proves nothing. Each reference proves one property, and each misses one class of bug.

```text
                                ┌───────────────────────────────────┐
                                │ replay_log(log) on MapEngine      │
                                │ → event digest, state digest      │
                                └─────────────────┬─────────────────┘
                                                  │ compared to
       ┌──────────────────┬──────────────────┬────┴─────────────┬──────────────────┬──────────────────┐
       ↓                  ↓                  ↓                  ↓                  ↓                  ↓
 ┌───────────────┐  ┌───────────────┐  ┌───────────────┐  ┌┄┄┄┄┄┄┄┄┄┄┄┄┄┄┄┐  ┌───────────────┐  ┌┄┄┄┄┄┄┄┄┄┄┄┄┄┄┄┐
 │ the same log, │  │ the same log, │  │ a stored      │  ┆ another book  ┆  │ the oracle    │  ┆ restart from  ┆
 │ run 2, in the │  │ run 2, a new  │  │ golden digest │  ┆ variant on    ┆  │ (state text   │  ┆ snapshot +    ┆
 │ same process  │  │ process       │  │ in the tests  │  ┆ the same log  ┆  │ per command)  │  ┆ journal       ┆
 │ [done: R1]    │  │ [done: R6]    │  │ [done: R3]    │  ┆ [Ph9]         ┆  │ [done: S3]    │  ┆ [Ph10]        ┆
 └───────────────┘  └───────────────┘  └───────────────┘  └┄┄┄┄┄┄┄┄┄┄┄┄┄┄┄┘  └───────────────┘  └┄┄┄┄┄┄┄┄┄┄┄┄┄┄┄┘
   determinism        determinism with   no change since    the variant =      correct logic      recovery gives
                      new addresses      the commit         the baseline                          the same state
```
