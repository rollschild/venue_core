# Golden traces

Each trace is a list of commands and the full list of events that they must make.
Work out the events by hand from `SPEC.md` only.
Do not use the oracle or the engine to get the expected events.
The tests in `tests/` copy these lists. The oracle and every engine must give them exactly.
`tests/test_golden.cpp` runs each trace on each venue twice: with the default locator reserve, and with no reserve.

## Format

One block for each command. One line for each event, in order:

```
seq <n>  <command>
  #<venue sequence>  <PRV or PUB> <Event>{<fields>}
```

For `OrderExecuted`, give: order ID, `match_id`, price, quantity, leaves, liquidity.
For `Trade`, give: `match_id`, price, quantity, aggressor.

## Trace 1: a sweep at maker prices

It pins: price priority, time priority, fills at the maker price, the fill group,
leaves on both sides, removal at leaves 0 with no `OrderDeleted`, a partly filled maker
that stays, D2 (a taker that fills completely is not public), and a GTC remainder that rests.

Configuration: the default `VenueConfig` (continuous trading, `session_unique`).

### Commands

```
seq 1  SubmitLimit id 1  Sell 3 @ 101 GTC
seq 2  SubmitLimit id 2  Sell 2 @ 101 GTC
seq 3  SubmitLimit id 3  Sell 4 @ 103 GTC
seq 4  SubmitLimit id 4  Buy  8 @ 104 GTC
seq 5  SubmitLimit id 5  Buy  3 @ 103 GTC
```

### Method

Keep the book on paper next to the events. Update it after each fill.

For each command:

1. Write `PRV OrderAccepted` (SPEC §6.2 step 1).
2. Find the maker: the best price first, then the order that rested first (SPEC §6.1).
   Stop when no maker price is inside the taker's limit, or the taker leaves are 0.
3. For each fill: quantity = the smaller leaves; price = the maker's price;
   `match_id` = the next one. Update both leaves, then write the 4 events (SPEC §6.2 step 2).
4. A maker at leaves 0 leaves the book. Write no `OrderDeleted` for it (SPEC §4).
5. Taker leaves > 0 at the end: GTC writes `PUB AddOrder` with the leaves (SPEC §6.2 step 3).

### Expected events

Notes after `--` tell where each value comes from. They are not part of the events.

```
seq 1  SubmitLimit id 1  Sell 3 @ 101 GTC
  #1  PRV OrderAccepted{order 1, Sell, 101, qty 3, Gtc}
  #2  PUB AddOrder{order 1, Sell, 101, qty 3}
                                   -- no bid in the book, so no fill; GTC rests all 3

seq 2  SubmitLimit id 2  Sell 2 @ 101 GTC
  #3  PRV OrderAccepted{order 2, Sell, 101, qty 2, Gtc}
  #4  PUB AddOrder{order 2, Sell, 101, qty 2}
                                   -- same price as order 1, but later: behind it in time

seq 3  SubmitLimit id 3  Sell 4 @ 103 GTC
  #5  PRV OrderAccepted{order 3, Sell, 103, qty 4, Gtc}
  #6  PUB AddOrder{order 3, Sell, 103, qty 4}

  Book after seq 3:  asks  101: order 1 (3), then order 2 (2)
                           103: order 3 (4)
                     bids  none

seq 4  SubmitLimit id 4  Buy 8 @ 104 GTC
  #7  PRV OrderAccepted{order 4, Buy, 104, qty 8, Gtc}
                                   -- before all fills (SPEC §6.2 step 1)

  Fill 1: the lowest ask is 101 <= 104; at 101, order 1 rested first.
          qty = min(taker leaves 8, maker leaves 3) = 3; price = maker price 101; match 1.
          After: order 1 leaves 0; order 4 leaves 5.
  #8  PRV OrderExecuted{order 1, match 1, 101, qty 3, leaves 0, Maker}
  #9  PRV OrderExecuted{order 4, match 1, 101, qty 3, leaves 5, Taker}
                                   -- the taker gets 101, not its limit 104
  #10 PUB OrderExecuted{order 1, match 1, qty 3}
  #11 PUB Trade{match 1, 101, qty 3, aggressor Buy}
                                   -- order 1 is at leaves 0: it leaves the book, no OrderDeleted
                                   -- OrderDeleted means "removed for a reason other than a trade".

  Fill 2: the lowest ask is 101 <= 104; at 101, order 2.
          qty = min(taker leaves 5, maker leaves 2) = 2; price = maker price 101; match 2.
          After: order 2 leaves 0; order 4 leaves 3. -- #12 is venue sequence
  #12  PRV OrderExecuted{order 2, match 2, 101, qty 2, leaves 0, Maker}
  #13  PRV OrderExecuted{order 4, match 2, 101, qty 2, leaves 3, Taker}
  #14 PUB OrderExecuted{order 2, match 2, qty 2}
  #15 PUB Trade{match 2, 101, qty 2, aggressor Buy}

  Fill 3: the lowest ask is 103 <= 104; at 103, order 3.
          qty = min(taker leaves 3, maker leaves 4) = 3; price = maker price 103; match 3.
          After: order 3 leaves 1; order 4 leaves 0.
  #16  PRV OrderExecuted{order 3, match 3, 103, qty 3, leaves 1, Maker}
  #17  PRV OrderExecuted{order 4, match 3, 103, qty 3, leaves 0, Taker}
  #18 PUB OrderExecuted{order 3, match 3, qty 3}
  #19 PUB Trade{match 3, 103, qty 3, aggressor Buy}

  Book after seq 4:  asks  103: order 3 (1)
                     bids  none

seq 5  SubmitLimit id 5  Buy 3 @ 103 GTC
  #20 PRV OrderAccepted{order 5, Buy, 103, qty 3, Gtc}

  Fill 1: the lowest ask is 103 <= 103; at 103, order 3 (what is left after seq 4).
          qty = min(taker leaves 3, maker leaves 1) = 1; price = maker price 103; match 4.
          After: order 3 leaves 0; order 5 leaves 2.
  #21 PRV OrderExecuted{order 3, match 4, 103, qty 1, leaves 0, Maker}
  #22 PRV OrderExecuted{order 5, match 4, 103, qty 1, leaves 2, Taker}
  #23 PUB OrderExecuted{order 3, match 4, qty 1}
  #24 PUB Trade{match 4, 103, qty 1, aggressor Buy}
                                   -- order 3 is at leaves 0: it leaves the book, no OrderDeleted

  No ask is left: the fills stop with taker leaves 2.
  #25 PUB AddOrder{order 5, Buy, 103, qty 2}
                                   -- GTC remainder (SPEC §6.2 step 3): rests at its limit 103,
                                   -- quantity = leaves 2, not 3; no private event for it
```

### Book after seq 5

```
asks  none
bids  103: order 5 (2), filled 1 of 3
```

Totals: 25 events (#1 to #25), `match_id` 1 to 4. The book is not crossed.

## Trace 2: reduce keeps priority, replace loses it, IOC, price improvement

It pins: a reduce keeps the order's place in the queue; a replace at the same price and size
goes to the back of the queue; a replace that does not cross gives `PUB OrderReplaced`;
a buy fills at the makers' price below its limit; an IOC remainder is canceled with no public event.

Configuration: the default `VenueConfig` (continuous trading, `session_unique`).

### Commands

```
seq 1  SubmitLimit id 1  Sell 5 @ 101 GTC
seq 2  SubmitLimit id 2  Sell 5 @ 101 GTC
seq 3  SubmitLimit id 3  Sell 5 @ 101 GTC
seq 4  Reduce      id 1  new total 2
seq 5  Replace     old id 2, new id 4, price 101, new total 5, GTC
seq 6  SubmitLimit id 5  Buy 14 @ 102 IOC
```

Queue at 101 after seq 3: order 1, then order 2, then order 3.

### Expected events

Read SPEC §6.2 "Reduce, accepted" and "Replace, accepted" before seq 4 and seq 5.

```
seq 1  SubmitLimit id 1  Sell 5 @ 101 GTC
  #1  PRV OrderAccepted{order 1, Sell, 101, qty 5, Gtc}
  #2  PUB AddOrder{order 1, Sell, 101, qty 5}

seq 2  SubmitLimit id 2  Sell 5 @ 101 GTC
  #3  PRV OrderAccepted{order 2, Sell, 101, qty 5, Gtc}
  #4  PUB AddOrder{order 2, Sell, 101, qty 5}

seq 3  SubmitLimit id 3  Sell 5 @ 101 GTC
  #5  PRV OrderAccepted{order 3, Sell, 101, qty 5, Gtc}
  #6  PUB AddOrder{order 3, Sell, 101, qty 5}

  Book after seq 3:  asks  101: order 1 (5), order 2 (5), order 3 (5)

seq 4  Reduce id 1, new total 2
          new leaves = new total 2 - filled 0 = 2; removed = old leaves 5 - new leaves 2 = 3.
  #7  PRV OrderReduced{order 1, new total 2, leaves 2, removed 3}
  #8  PUB OrderCanceled{order 1, canceled 3}
                                   -- new leaves > 0: OrderCanceled, not OrderDeleted
                                   -- a reduce keeps the priority: order 1 stays first

  Book after seq 4:  asks  101: order 1 (2), order 2 (5), order 3 (5)

seq 5  Replace old id 2, new id 4, price 101, new total 5, GTC
          leaves = new total 5 - filled 0 = 5. No bid in the book: it cannot trade,
          and it is GTC, so SPEC §6.2 Replace step 3.
  #9  PRV OrderReplaced{old 2, new 4, price 101, new total 5, leaves 5}
  #10 PUB OrderReplaced{old 2, new 4, price 101, qty 5}
                                   -- qty = leaves; order 2 is now terminal
                                   -- order 4 gets a new priority: back of the queue at 101

  Book after seq 5:  asks  101: order 1 (2), order 3 (5), order 4 (5)

seq 6  SubmitLimit id 5  Buy 14 @ 102 IOC
  #11 PRV OrderAccepted{order 5, Buy, 102, qty 14, Ioc}

  Fill 1: order 1 first (the reduce kept its place). qty = min(14, 2) = 2 @ 101; match 1.
          After: order 1 leaves 0; order 5 leaves 12.
  #12 PRV OrderExecuted{order 1, match 1, 101, qty 2, leaves 0, Maker}
  #13 PRV OrderExecuted{order 5, match 1, 101, qty 2, leaves 12, Taker}
                                   -- price improvement: 101, not the limit 102
  #14 PUB OrderExecuted{order 1, match 1, qty 2}
  #15 PUB Trade{match 1, 101, qty 2, aggressor Buy}

  Fill 2: order 3, before order 4 (the replace lost its place). qty = min(12, 5) = 5 @ 101; match 2.
          After: order 3 leaves 0; order 5 leaves 7.
  #16 PRV OrderExecuted{order 3, match 2, 101, qty 5, leaves 0, Maker}
  #17 PRV OrderExecuted{order 5, match 2, 101, qty 5, leaves 7, Taker}
  #18 PUB OrderExecuted{order 3, match 2, qty 5}
  #19 PUB Trade{match 2, 101, qty 5, aggressor Buy}

  Fill 3: order 4. qty = min(7, 5) = 5 @ 101; match 3.
          After: order 4 leaves 0; order 5 leaves 2.
  #20 PRV OrderExecuted{order 4, match 3, 101, qty 5, leaves 0, Maker}
  #21 PRV OrderExecuted{order 5, match 3, 101, qty 5, leaves 2, Taker}
  #22 PUB OrderExecuted{order 4, match 3, qty 5}
  #23 PUB Trade{match 3, 101, qty 5, aggressor Buy}

  No ask is left: the fills stop with taker leaves 2.
  #24 PRV OrderCanceled{order 5, canceled 2, IocRemainder}
                                   -- IOC remainder: private only; order 5 never rests (D2)

  Book after seq 6:  empty
```

Totals: 24 events (#1 to #24), `match_id` 1 to 3. The book is not crossed.

## Trace 2b: reduce and cancel on a partly filled order

It pins:

- A reduce on a partly filled order: new leaves = new total − filled; removed = old leaves − new leaves.
- A reduce to exactly the filled quantity: leaves 0, `PUB OrderDeleted`, and the order leaves the book (SPEC §5).
- A later command shows that the order is gone.
- A cancel of a partly filled order: the canceled quantity is the leaves, not the total.
- A replace that cannot trade, on a partly filled order: `PUB OrderReplaced` carries the leaves (new total − filled), not the total.

Configuration: the default `VenueConfig` (continuous trading, `session_unique`).

### Commands

```
seq 1  SubmitLimit id 1  Sell 10 @ 101 GTC
seq 2  SubmitLimit id 2  Buy  4 @ 101 GTC
seq 3  Reduce      id 1  new total 7
seq 4  Reduce      id 1  new total 4
seq 5  Cancel      id 1
seq 6  SubmitLimit id 3  Buy  5 @ 99 GTC
seq 7  SubmitLimit id 4  Sell 2 @ 99 GTC
seq 8  Cancel      id 3
seq 9  SubmitLimit id 5  Buy  6 @ 98 GTC
seq 10 SubmitLimit id 6  Sell 1 @ 98 GTC
seq 11 Replace     old id 5, new id 7, price 97, new total 4, GTC
```

### Expected events

Work them out by hand from SPEC §3, §6.1 and §6.2 only. Keep the book on paper next to the events.

```
seq 1  SubmitLimit id 1  Sell 10 @ 101 GTC
  #1  PRV OrderAccepted{order 1, Sell, 101, qty 10, Gtc}
  #2  PUB AddOrder{order 1, Sell, 101, qty 10}

seq 2  SubmitLimit id 2  Buy 4 @ 101 GTC
  #3  PRV OrderAccepted{order 2, Buy, 101, qty 4, Gtc}

  Fill 1: order 1 @ 101. qty = min(4, 10) = 4; match 1. After: order 1 leaves 6; order 2 leaves 0.
  #4  PRV OrderExecuted{order 1, match 1, 101, qty 4, leaves 6, Maker}
  #5  PRV OrderExecuted{order 2, match 1, 101, qty 4, leaves 0, Taker}
  #6  PUB OrderExecuted{order 1, match 1, qty 4}
  #7  PUB Trade{match 1, 101, qty 4, aggressor Buy}

  Book after seq 2:  asks  101: order 1 (total 10, filled 4, leaves 6)
                     bids  none

seq 3 Reduce id 1 new total 7
  #8 PRV OrderReduced{order 1, new total 7, leaves 3, removed 3}
  #9 PUB OrderCanceled{order 1, canceled 3}

seq 4  Reduce      id 1  new total 4
  #10 PRV OrderReduced{order 1, new total 4, leaves 0, removed 3}
  #11 PUB OrderDeleted{order 1}

  Book after seq 4: asks none
                    bids none

seq 5  Cancel      id 1
  #12 PRV CancelRejected{seq 5, order 1, reason unknown_or_terminal_order_id}

seq 6  SubmitLimit id 3  Buy 5 @ 99 GTC
  #13 PRV OrderAccepted{order 3, Buy, 99, qty 5, Gtc}
  #14 PUB AddOrder{order 3, Buy, 99, qty 5}

seq 7  SubmitLimit id 4  Sell 2 @ 99 GTC
  #15 PRV OrderAccepted{order 4, Sell, 99, qty 2, Gtc}

  Fill 1: order 3 @ 99. qty = min(2, 5) = 2; match 2. After: order 3 leaves 3; order 4 leaves 0.
  #16 PRV OrderExecuted{order 3, match 2, 99, qty 2, leaves 3, Maker}
  #17 PRV OrderExecuted{order 4, match 2, 99, qty 2, leaves 0, Taker}
  #18 PUB OrderExecuted{order 3, match 2, qty 2}
  #19 PUB Trade{match 2, 99, qty 2, aggressor Sell}

  Book after seq 7:  asks  none
                     bids   99: order 3 (total 5, filled 2, leaves 3)

seq 8  Cancel id 3
  #20 PRV OrderCanceled{order 3, canceled 3, User}
  #21 PUB OrderDeleted{order 3}

seq 9  SubmitLimit id 5  Buy 6 @ 98 GTC
  #22 PRV OrderAccepted{order 5, Buy, 98, qty 6, Gtc}
  #23 PUB AddOrder{order 5, Buy, 98, qty 6}

seq 10 SubmitLimit id 6  Sell 1 @ 98 GTC
  #24 PRV OrderAccepted{order 6, Sell, 98, qty 1, Gtc}

  Fill 1: order 5 @ 98. qty = min(1, 6) = 1; match 3. After: order 5 leaves 5; order 6 leaves 0.
  #25 PRV OrderExecuted{order 5, match 3, 98, qty 1, leaves 5, Maker}
  #26 PRV OrderExecuted{order 6, match 3, 98, qty 1, leaves 0, Taker}
  #27 PUB OrderExecuted{order 5, match 3, qty 1}
  #28 PUB Trade{match 3, 98, qty 1, aggressor Sell}

  Book after seq 10: asks  none
                     bids   98: order 5 (total 6, filled 1, leaves 5)

seq 11 Replace old id 5, new id 7, price 97, new total 4, GTC
          Order 7: Buy, filled 1 (from order 5), leaves = 4 - 1 = 3.
          No ask: it cannot trade, and it is GTC, so SPEC §6.2 Replace step 3.
  #29 PRV OrderReplaced{old 5, new 7, price 97, new total 4, leaves 3}
  #30 PUB OrderReplaced{old 5, new 7, price 97, qty 3}
                                   -- qty = leaves 3, not the new total 4: the filled 1 already traded
                                   -- order 7 rests at 97 with a new priority; no AddOrder

  Book after seq 11: asks  none
                     bids   97: order 7 (total 4, filled 1, leaves 3)
```

Totals: 11 commands, 30 events (#1 to #30), `match_id` 1 to 3. One bid rests at the end.

## Trace 3: every reject in SPEC §3

It pins:

- Each reject reason in SPEC §3, and the reject event of each command type.
- The check order: the first failed check gives the reason.
- One `PRV` reject event, and no other event.
- A reject changes no book state and uses no `match_id`.
- A reject with an in-order sequence uses that sequence (D1).
- A rejected command does not use its order ID.
- A filled, canceled or replaced ID is terminal for every command type.

It has three parts, one for each configuration:

- 3a: the default `VenueConfig` (continuous trading, `session_unique`).
- 3b: `id_policy = strictly_increasing`.
- 3c: `start_in_auction = true` (the pre-open auction).

### How to read it

Each block gives the command and its events. There is no separate list of commands.
Some commands fail more than one check. The note gives the failed checks, for example "fails #2 to #4".
The reason is the first check of that list. Thus each such command pins the check order.
"Again" marks a command sequence that was used before.
The quantity comes before the price: `Buy 4 @ 100` is quantity 4 at price 100.

### Trace 3a: continuous trading, `session_unique`

```
Part A: the book

seq 1  SubmitLimit id 1  Sell 10 @ 100 GTC
  #1  PRV OrderAccepted{order 1, Sell, 100, qty 10, Gtc}
  #2  PUB AddOrder{order 1, Sell, 100, qty 10}

seq 2  SubmitLimit id 2  Buy 4 @ 100 GTC
  #3  PRV OrderAccepted{order 2, Buy, 100, qty 4, Gtc}
  #4  PRV OrderExecuted{order 1, match 1, 100, qty 4, leaves 6, Maker}
  #5  PRV OrderExecuted{order 2, match 1, 100, qty 4, leaves 0, Taker}
  #6  PUB OrderExecuted{order 1, match 1, qty 4}
  #7  PUB Trade{match 1, 100, qty 4, aggressor Buy}
                                   -- order 2 is filled: its ID is terminal

seq 3  SubmitLimit id 3  Sell 5 @ 101 GTC
  #8  PRV OrderAccepted{order 3, Sell, 101, qty 5, Gtc}
  #9  PUB AddOrder{order 3, Sell, 101, qty 5}

seq 4  Cancel id 3
  #10 PRV OrderCanceled{order 3, canceled 5, User}
  #11 PUB OrderDeleted{order 3}
                                   -- order 3 is canceled: its ID is terminal

seq 5  SubmitLimit id 4  Sell 3 @ 100 GTC
  #12 PRV OrderAccepted{order 4, Sell, 100, qty 3, Gtc}
  #13 PUB AddOrder{order 4, Sell, 100, qty 3}

seq 6  Replace old 4, new 5, price 100, new total 3, GTC
  #14 PRV OrderReplaced{old 4, new 5, price 100, new total 3, leaves 3}
  #15 PUB OrderReplaced{old 4, new 5, price 100, qty 3}
                                   -- no bid, GTC: SPEC §6.2 Replace step 3
                                   -- order 4 is replaced: its ID is terminal

seq 7  SubmitLimit id 6  Buy 1000000000 @ 1 GTC
  #16 PRV OrderAccepted{order 6, Buy, 1, qty 1000000000, Gtc}
  #17 PUB AddOrder{order 6, Buy, 1, qty 1000000000}
                                   -- min_price and max_order_quantity are valid: both ends are included

  Book after seq 7:  asks  100: order 1 (6 of 10, filled 4), then order 5 (3)
                     bids    1: order 6 (1000000000)
  Last command sequence: 7. Terminal IDs: 2 (filled), 3 (canceled), 4 (replaced).

Part B: SubmitLimit

seq 7  SubmitLimit id 1  Buy 0 @ 0 IOC            -- seq 7 again
  #18 PRV OrderRejected{seq 7, order 1, non_monotonic_command_sequence}
                                   -- fails #1 to #4; the last sequence stays 7

seq 8  SubmitLimit id 2  Buy 0 @ 0 GTC
  #19 PRV OrderRejected{seq 8, order 2, duplicate_order_id}
                                   -- fails #2 to #4; ID 2 belongs to a filled order

seq 9  SubmitLimit id 1  Buy 1 @ 100 GTC
  #20 PRV OrderRejected{seq 9, order 1, duplicate_order_id}
                                   -- fails #2 only; ID 1 is live. If accepted, it would trade with order 1

seq 10 SubmitLimit id 3  Sell 5 @ 101 GTC
  #21 PRV OrderRejected{seq 10, order 3, duplicate_order_id}
                                   -- fails #2 only; ID 3 belongs to a canceled order

seq 11 SubmitLimit id 4  Sell 3 @ 100 GTC
  #22 PRV OrderRejected{seq 11, order 4, duplicate_order_id}
                                   -- fails #2 only; ID 4 belongs to a replaced order

seq 12 SubmitLimit id 7  Buy 0 @ 4097 GTC
  #23 PRV OrderRejected{seq 12, order 7, invalid_price}
                                   -- fails #3, #4 (SPEC §5: a bad price and quantity 0)

seq 13 SubmitLimit id 7  Sell 1 @ 0 GTC
  #24 PRV OrderRejected{seq 13, order 7, invalid_price}
                                   -- below min_price 1

seq 14 SubmitLimit id 7  Buy 1000000001 @ 4096 GTC
  #25 PRV OrderRejected{seq 14, order 7, invalid_quantity}
                                   -- fails #4 only: max_price 4096 is valid

seq 15 SubmitLimit id 7  Sell 0 @ 1 GTC
  #26 PRV OrderRejected{seq 15, order 7, invalid_quantity}

Part C: Cancel

seq 2  Cancel id 99                                -- lower than the last sequence 15
  #27 PRV CancelRejected{seq 2, order 99, non_monotonic_command_sequence}
                                   -- fails #1, #2

seq 16 Cancel id 99
  #28 PRV CancelRejected{seq 16, order 99, unknown_or_terminal_order_id}
                                   -- no order 99

seq 17 Cancel id 2
  #29 PRV CancelRejected{seq 17, order 2, unknown_or_terminal_order_id}
                                   -- filled

seq 18 Cancel id 3
  #30 PRV CancelRejected{seq 18, order 3, unknown_or_terminal_order_id}
                                   -- canceled

seq 19 Cancel id 4
  #31 PRV CancelRejected{seq 19, order 4, unknown_or_terminal_order_id}
                                   -- replaced

seq 19 Cancel id 1                                 -- seq 19 again
  #32 PRV CancelRejected{seq 19, order 1, non_monotonic_command_sequence}
                                   -- a valid cancel, but the reject at seq 19 used the sequence (D1)

Part D: Reduce. Order 1: total 10, filled 4, leaves 6.

seq 19 Reduce id 2  new total 20                   -- seq 19 again
  #33 PRV CancelRejected{seq 19, order 2, non_monotonic_command_sequence}
                                   -- fails #1 to #3

seq 20 Reduce id 2  new total 20
  #34 PRV CancelRejected{seq 20, order 2, unknown_or_terminal_order_id}
                                   -- fails #2, #3; a Reduce reject is a CancelRejected (SPEC §3)

seq 21 Reduce id 1  new total 11
  #35 PRV CancelRejected{seq 21, order 1, invalid_reduction}
                                   -- up: 11 > total 10

seq 22 Reduce id 1  new total 10
  #36 PRV CancelRejected{seq 22, order 1, invalid_reduction}
                                   -- no change: 10 = total 10

seq 23 Reduce id 1  new total 3
  #37 PRV CancelRejected{seq 23, order 1, invalid_reduction}
                                   -- below filled 4

seq 23 Reduce id 1  new total 8                    -- seq 23 again
  #38 PRV CancelRejected{seq 23, order 1, non_monotonic_command_sequence}
                                   -- a valid reduce, but seq 23 is used; order 1 keeps leaves 6

Part E: Replace. Old order 1: Sell @ 100, total 10, filled 4. All are GTC.

seq 23 Replace old 3, new 1, price 0, new total 0  -- seq 23 again
  #39 PRV ReplaceRejected{seq 23, old 3, new 1, non_monotonic_command_sequence}
                                   -- fails #1 to #5

seq 24 Replace old 3, new 1, price 0, new total 0
  #40 PRV ReplaceRejected{seq 24, old 3, new 1, unknown_or_terminal_order_id}
                                   -- fails #2 to #5; order 3 is canceled

seq 25 Replace old 4, new 7, price 100, new total 3
  #41 PRV ReplaceRejected{seq 25, old 4, new 7, unknown_or_terminal_order_id}
                                   -- fails #2 only; order 4 is replaced

seq 26 Replace old 1, new 2, price 0, new total 0
  #42 PRV ReplaceRejected{seq 26, old 1, new 2, duplicate_replacement_id}
                                   -- fails #3 to #6; the reason is not duplicate_order_id

seq 27 Replace old 1, new 1, price 100, new total 10
  #43 PRV ReplaceRejected{seq 27, old 1, new 1, duplicate_replacement_id}
                                   -- the new ID cannot be the old ID

seq 28 Replace old 1, new 7, price 4097, new total 0
  #44 PRV ReplaceRejected{seq 28, old 1, new 7, invalid_price}
                                   -- fails #4 to #6

seq 29 Replace old 1, new 7, price 0, new total 10
  #45 PRV ReplaceRejected{seq 29, old 1, new 7, invalid_price}
                                   -- below min_price 1

seq 30 Replace old 1, new 7, price 100, new total 0
  #46 PRV ReplaceRejected{seq 30, old 1, new 7, invalid_quantity}
                                   -- fails #5, #6

seq 31 Replace old 1, new 7, price 100, new total 1000000001
  #47 PRV ReplaceRejected{seq 31, old 1, new 7, invalid_quantity}

seq 32 Replace old 1, new 7, price 100, new total 4
  #48 PRV ReplaceRejected{seq 32, old 1, new 7, replacement_below_filled_quantity}
                                   -- 4 = filled: the leaves would be 0

seq 33 Replace old 1, new 7, price 100, new total 3
  #49 PRV ReplaceRejected{seq 33, old 1, new 7, replacement_below_filled_quantity}
                                   -- 3 < filled 4

seq 33 Replace old 1, new 7, price 100, new total 10  -- seq 33 again
  #50 PRV ReplaceRejected{seq 33, old 1, new 7, non_monotonic_command_sequence}
                                   -- a valid replace, but seq 33 is used; order 1 keeps its place

Part F: Uncross

seq 33 Uncross reference price 0                   -- seq 33 again
  #51 PRV ControlRejected{seq 33, non_monotonic_command_sequence}
                                   -- fails #1 to #3

seq 34 Uncross reference price 0
  #52 PRV ControlRejected{seq 34, not_in_auction}
                                   -- fails #2, #3

Part G: the proof that no reject changed the book

seq 35 SubmitLimit id 7  Buy 9 @ 4096 GTC
  #53 PRV OrderAccepted{order 7, Buy, 4096, qty 9, Gtc}
                                   -- ID 7 is free: a rejected command does not use its ID

  Fill 1: order 1 first, with leaves 6: no reject changed its leaves or its place.
          qty = min(9, 6) = 6; price = maker price 100; match 2.
  #54 PRV OrderExecuted{order 1, match 2, 100, qty 6, leaves 0, Maker}
  #55 PRV OrderExecuted{order 7, match 2, 100, qty 6, leaves 3, Taker}
  #56 PUB OrderExecuted{order 1, match 2, qty 6}
  #57 PUB Trade{match 2, 100, qty 6, aggressor Buy}
                                   -- match 2: the rejects used no match_id

  Fill 2: order 5. qty = min(3, 3) = 3 @ 100; match 3.
  #58 PRV OrderExecuted{order 5, match 3, 100, qty 3, leaves 0, Maker}
  #59 PRV OrderExecuted{order 7, match 3, 100, qty 3, leaves 0, Taker}
  #60 PUB OrderExecuted{order 5, match 3, qty 3}
  #61 PUB Trade{match 3, 100, qty 3, aggressor Buy}
                                   -- taker leaves 0: no remainder event, order 7 is not public (D2)

  Book after seq 35:  asks  none
                      bids    1: order 6 (1000000000)
```

Totals: 43 commands, 61 events (#1 to #61), `match_id` 1 to 3. The book is not crossed.

### Trace 3b: `strictly_increasing`

Configuration: `VenueConfig{.id_policy = strictly_increasing}`. Under this policy, the reason is
`non_increasing_order_id`, also for a Replace. Only the highest accepted ID decides (SPEC §1).

```
seq 1  SubmitLimit id 10  Sell 5 @ 100 GTC
  #1  PRV OrderAccepted{order 10, Sell, 100, qty 5, Gtc}
  #2  PUB AddOrder{order 10, Sell, 100, qty 5}
                                   -- the highest accepted ID is 10

seq 2  SubmitLimit id 10  Sell 5 @ 100 GTC
  #3  PRV OrderRejected{seq 2, order 10, non_increasing_order_id}
                                   -- 10 = the highest; not duplicate_order_id

seq 3  SubmitLimit id 7  Buy 0 @ 0 GTC
  #4  PRV OrderRejected{seq 3, order 7, non_increasing_order_id}
                                   -- fails #2 to #4; ID 7 was never used, but 7 < 10

seq 4  Replace old 10, new 10, price 100, new total 5
  #5  PRV ReplaceRejected{seq 4, old 10, new 10, non_increasing_order_id}
                                   -- not duplicate_replacement_id

seq 5  Replace old 10, new 8, price 0, new total 0
  #6  PRV ReplaceRejected{seq 5, old 10, new 8, non_increasing_order_id}
                                   -- fails #3 to #6

seq 6  Replace old 10, new 12, price 4097, new total 5
  #7  PRV ReplaceRejected{seq 6, old 10, new 12, invalid_price}
                                   -- 12 passes #3; the reject changes no state: the highest ID stays 10

seq 7  SubmitLimit id 11  Sell 1 @ 101 GTC
  #8  PRV OrderAccepted{order 11, Sell, 101, qty 1, Gtc}
  #9  PUB AddOrder{order 11, Sell, 101, qty 1}
                                   -- 11 > 10; the highest ID is now 11

seq 8  Replace old 10, new 12, price 100, new total 5
  #10 PRV OrderReplaced{old 10, new 12, price 100, new total 5, leaves 5}
  #11 PUB OrderReplaced{old 10, new 12, price 100, qty 5}
                                   -- no bid, GTC: SPEC §6.2 Replace step 3; the highest ID is now 12

seq 9  SubmitLimit id 12  Sell 1 @ 102 GTC
  #12 PRV OrderRejected{seq 9, order 12, non_increasing_order_id}
                                   -- the new ID of a replace is an accepted ID

seq 10 SubmitLimit id 10  Sell 1 @ 102 GTC
  #13 PRV OrderRejected{seq 10, order 10, non_increasing_order_id}
                                   -- the replaced ID is terminal

  Book after seq 10:  asks  100: order 12 (5)
                            101: order 11 (1)
```

Totals: 10 commands, 13 events (#1 to #13), no fill.

### Trace 3c: the pre-open auction

Configuration: `VenueConfig{.start_in_auction = true}`. The auction itself is Ph8.
This part has one order only, so nothing can trade.

```
seq 1  SubmitLimit id 1  Buy 0 @ 100 IOC
  #1  PRV OrderRejected{seq 1, order 1, invalid_quantity}
                                   -- fails #4, #5

seq 2  SubmitLimit id 1  Buy 5 @ 100 IOC
  #2  PRV OrderRejected{seq 2, order 1, ioc_in_auction}

seq 3  SubmitLimit id 1  Buy 5 @ 100 GTC
  #3  PRV OrderAccepted{order 1, Buy, 100, qty 5, Gtc}
  #4  PUB AddOrder{order 1, Buy, 100, qty 5}
                                   -- GTC is valid in the auction; the book was empty

seq 4  Replace old 1, new 2, price 100, new total 0, IOC
  #5  PRV ReplaceRejected{seq 4, old 1, new 2, invalid_quantity}
                                   -- fails #5 to #7

seq 5  Replace old 1, new 2, price 100, new total 5, IOC
  #6  PRV ReplaceRejected{seq 5, old 1, new 2, ioc_in_auction}

seq 6  Uncross reference price 0
  #7  PRV ControlRejected{seq 6, invalid_price}
                                   -- #2 passes in the auction

seq 7  Uncross reference price 4097
  #8  PRV ControlRejected{seq 7, invalid_price}

seq 7  Uncross reference price 100                 -- seq 7 again
  #9  PRV ControlRejected{seq 7, non_monotonic_command_sequence}
                                   -- a valid uncross, but seq 7 is used; the auction does not end

seq 8  SubmitLimit id 2  Sell 5 @ 100 IOC
  #10 PRV OrderRejected{seq 8, order 2, ioc_in_auction}
                                   -- still in the auction: no reject ended it

  Book after seq 8:  bids  100: order 1 (5)
```

Totals: 9 commands, 10 events (#1 to #10), no fill.
Replace #6 before #7 cannot be pinned here: an order has no fills before the auction ends (Ph8).

### Trace 3d: the pre-open auction does not match

Configuration: `VenueConfig{.start_in_auction = true}`. It pins SPEC §6.2, pre-open.
Each order can trade with the order before it in continuous trading. In pre-open, nothing trades.

```
seq 1  SubmitLimit id 1  Sell 10 @ 100 GTC
  #1  PRV OrderAccepted{order 1, Sell, 100, qty 10, Gtc}
  #2  PUB AddOrder{order 1, Sell, 100, qty 10}

seq 2  SubmitLimit id 2  Buy 10 @ 101 GTC
  #3  PRV OrderAccepted{order 2, Buy, 101, qty 10, Gtc}
  #4  PUB AddOrder{order 2, Buy, 101, qty 10}
                                   -- crosses ask 100, but no fill: the book is crossed

seq 3  Replace old 1, new 3, price 99, new total 10, GTC
  #5  PRV OrderReplaced{old 1, new 3, price 99, total 10, leaves 10}
  #6  PUB OrderReplaced{old 1, new 3, price 99, qty 10}
                                   -- step 3, though bid 101 is inside the new limit

  Book after seq 3:  bids  101: order 2 (10)   asks  99: order 3 (10)
```

Totals: 3 commands, 6 events, no fill, 2 live orders.

### Trace 3e: every SubmitLimit reject, on the oracle and the engine

This trace has `SubmitLimit` commands only, so the Ph3 engine can run it. Since Ph4, every trace runs on the oracle and on each engine.

Coverage of SPEC §3, `SubmitLimit`:

| Rule | Step |
|---|---|
| #1 sequence ≤ last; a reject uses its sequence | (a) seq 1 again; (a) seq 7 again |
| #2 `session_unique`: a live ID; the ID of a filled order | (a) seq 2; (a) seq 11 |
| #2 `strictly_increasing`: an equal ID; a lower ID | (c) seq 2; (c) seq 3 |
| #3 below `min_price`; above `max_price`; the two limits accepted | (a) seq 3, 4; (a) seq 8, 9 |
| #4 quantity 0; above `max_order_quantity`; the maximum accepted | (a) seq 5, 6; (a) seq 9 |
| #5 IOC in the auction | (b) seq 1 |
| Two faults: the first check wins | (a) seq 7 (#3 before #4); (b) seq 2 (#4 before #5) |
| A rejected ID is not recorded | (a) seq 8; (b) seq 3; (c) seq 5 |

(a) Configuration: the default (continuous, `session_unique`, collar [1, 4096], `max_order_quantity` 10⁹).

```
seq 1  SubmitLimit id 1  Buy 10 @ 100 GTC
  #1  PRV OrderAccepted{order 1, Buy, 100, qty 10, Gtc}
  #2  PUB AddOrder{order 1, Buy, 100, qty 10}

seq 1  SubmitLimit id 2  Buy 10 @ 100 GTC          -- seq 1 again
  #3  PRV OrderRejected{seq 1, order 2, non_monotonic_command_sequence}

seq 2  SubmitLimit id 1  Sell 5 @ 200 GTC
  #4  PRV OrderRejected{seq 2, order 1, duplicate_order_id}          -- order 1 is live

seq 3  SubmitLimit id 3  Buy 10 @ 0 GTC
  #5  PRV OrderRejected{seq 3, order 3, invalid_price}

seq 4  SubmitLimit id 3  Buy 10 @ 4097 GTC
  #6  PRV OrderRejected{seq 4, order 3, invalid_price}

seq 5  SubmitLimit id 3  Buy 0 @ 100 GTC
  #7  PRV OrderRejected{seq 5, order 3, invalid_quantity}

seq 6  SubmitLimit id 3  Buy 1000000001 @ 100 GTC
  #8  PRV OrderRejected{seq 6, order 3, invalid_quantity}

seq 7  SubmitLimit id 3  Buy 0 @ 0 GTC
  #9  PRV OrderRejected{seq 7, order 3, invalid_price}               -- #3 before #4

seq 7  SubmitLimit id 3  Buy 10 @ 100 GTC          -- seq 7 again
  #10 PRV OrderRejected{seq 7, order 3, non_monotonic_command_sequence}

seq 8  SubmitLimit id 3  Buy 1 @ 1 GTC
  #11 PRV OrderAccepted{order 3, Buy, 1, qty 1, Gtc}
  #12 PUB AddOrder{order 3, Buy, 1, qty 1}                           -- rejected ID 3 is fresh

seq 9  SubmitLimit id 4  Sell 1000000000 @ 4096 GTC
  #13 PRV OrderAccepted{order 4, Sell, 4096, qty 1000000000, Gtc}
  #14 PUB AddOrder{order 4, Sell, 4096, qty 1000000000}

seq 10 SubmitLimit id 5  Sell 10 @ 100 IOC
  #15 PRV OrderAccepted{order 5, Sell, 100, qty 10, Ioc}
  #16 PRV OrderExecuted{order 1, match 1, 100, qty 10, leaves 0, Maker}
  #17 PRV OrderExecuted{order 5, match 1, 100, qty 10, leaves 0, Taker}
  #18 PUB OrderExecuted{order 1, match 1, qty 10}
  #19 PUB Trade{match 1, 100, qty 10, aggressor Sell}               -- order 1 is filled

seq 11 SubmitLimit id 1  Buy 1 @ 50 GTC
  #20 PRV OrderRejected{seq 11, order 1, duplicate_order_id}         -- a filled ID stays used

  Book after seq 11:  bids  1: order 3 (1)   asks  4096: order 4 (1000000000)
```

(b) Configuration: `VenueConfig{.start_in_auction = true}`.

```
seq 1  SubmitLimit id 1  Buy 5 @ 100 IOC
  #1  PRV OrderRejected{seq 1, order 1, ioc_in_auction}
seq 2  SubmitLimit id 1  Buy 0 @ 100 IOC
  #2  PRV OrderRejected{seq 2, order 1, invalid_quantity}            -- #4 before #5
seq 3  SubmitLimit id 1  Buy 5 @ 100 GTC
  #3  PRV OrderAccepted{order 1, Buy, 100, qty 5, Gtc}
  #4  PUB AddOrder{order 1, Buy, 100, qty 5}
```

(c) Configuration: `VenueConfig{.id_policy = IdPolicy::StrictlyIncreasing}`.

```
seq 1  SubmitLimit id 10 Buy 1 @ 100 GTC
  #1  PRV OrderAccepted{order 10, Buy, 100, qty 1, Gtc}
  #2  PUB AddOrder{order 10, Buy, 100, qty 1}
seq 2  SubmitLimit id 10 Buy 1 @ 100 GTC
  #3  PRV OrderRejected{seq 2, order 10, non_increasing_order_id}    -- equal
seq 3  SubmitLimit id 5  Buy 1 @ 100 GTC
  #4  PRV OrderRejected{seq 3, order 5, non_increasing_order_id}     -- lower
seq 4  SubmitLimit id 20 Buy 1 @ 0 GTC
  #5  PRV OrderRejected{seq 4, order 20, invalid_price}
seq 5  SubmitLimit id 11 Buy 1 @ 100 GTC
  #6  PRV OrderAccepted{order 11, Buy, 100, qty 1, Gtc}
  #7  PUB AddOrder{order 11, Buy, 100, qty 1}                        -- the rejected 20 did not move the mark
```

Totals: (a) 13 commands, 20 events, 1 fill, 2 live orders; (b) 3 commands, 4 events, 1 live order; (c) 5 commands, 7 events, 2 live orders.

## Trace 4: a replace that can trade

It pins SPEC §6.2 Replace step 2:

- Step 2 starts when the new order can trade with a resting order, or when its `tif` is IOC.
- The events: `PRV OrderReplaced`, then `PUB OrderDeleted` for the old ID, then the fills and the remainder.
- The new order is the taker, with the new ID. A fill is at the maker price (price improvement).
- The new order keeps the filled quantity of the old order: leaves = new total − filled.
- A GTC remainder rests with `PUB AddOrder` (quantity = leaves).
- A GTC new order that fills completely is not public (D2).
- An IOC remainder gets `PRV OrderCanceled` only, also when nothing trades.
- Both sides: a buy sweeps the asks up, a sell sweeps the bids down.

Configuration: the default `VenueConfig` (continuous trading, `session_unique`).

### Commands

```
seq 1  SubmitLimit id 1  Sell 4 @ 102 GTC
seq 2  SubmitLimit id 2  Sell 3 @ 103 GTC
seq 3  SubmitLimit id 3  Buy  6 @ 100 GTC
seq 4  SubmitLimit id 4  Sell 2 @ 100 GTC
seq 5  Replace     old id 3, new id 5, price 103, new total 10, GTC
seq 6  Replace     old id 5, new id 6, price 101, new total 12, IOC
seq 7  SubmitLimit id 7  Buy  5 @ 98 GTC
seq 8  SubmitLimit id 8  Sell 2 @ 99 GTC
seq 9  SubmitLimit id 9  Buy  3 @ 97 GTC
seq 10 Replace     old id 8, new id 10, price 98, new total 3, GTC
seq 11 SubmitLimit id 11 Sell 1 @ 101 GTC
seq 12 Replace     old id 11, new id 12, price 97, new total 7, IOC
```

### Expected events

```
seq 1  SubmitLimit id 1  Sell 4 @ 102 GTC
  #1  PRV OrderAccepted{order 1, Sell, 102, qty 4, Gtc}
  #2  PUB AddOrder{order 1, Sell, 102, qty 4}

seq 2  SubmitLimit id 2  Sell 3 @ 103 GTC
  #3  PRV OrderAccepted{order 2, Sell, 103, qty 3, Gtc}
  #4  PUB AddOrder{order 2, Sell, 103, qty 3}

seq 3  SubmitLimit id 3  Buy 6 @ 100 GTC
  #5  PRV OrderAccepted{order 3, Buy, 100, qty 6, Gtc}
  #6  PUB AddOrder{order 3, Buy, 100, qty 6}

seq 4  SubmitLimit id 4  Sell 2 @ 100 GTC
  #7  PRV OrderAccepted{order 4, Sell, 100, qty 2, Gtc}
  #8  PRV OrderExecuted{order 3, match 1, 100, qty 2, leaves 4, Maker}
  #9  PRV OrderExecuted{order 4, match 1, 100, qty 2, leaves 0, Taker}
  #10 PUB OrderExecuted{order 3, match 1, qty 2}
  #11 PUB Trade{match 1, 100, qty 2, aggressor Sell}
                                   -- order 3: total 6, filled 2, leaves 4

  Book after seq 4:  asks  102: order 1 (4)
                           103: order 2 (3)
                     bids  100: order 3 (4 of 6, filled 2)

seq 5  Replace old id 3, new id 5, price 103, new total 10, GTC
          Order 5: Buy, filled 2 (from order 3), leaves = 10 - 2 = 8.
          The lowest ask 102 <= 103: it can trade, so SPEC §6.2 Replace step 2.
  #12 PRV OrderReplaced{old 3, new 5, price 103, new total 10, leaves 8}
  #13 PUB OrderDeleted{order 3}
                                   -- the old order leaves the book before the fills

  Fill 1: order 1 @ 102. qty = min(8, 4) = 4; match 2. After: order 1 leaves 0; order 5 leaves 4.
  #14 PRV OrderExecuted{order 1, match 2, 102, qty 4, leaves 0, Maker}
  #15 PRV OrderExecuted{order 5, match 2, 102, qty 4, leaves 4, Taker}
                                   -- price improvement: 102, not the limit 103
  #16 PUB OrderExecuted{order 1, match 2, qty 4}
  #17 PUB Trade{match 2, 102, qty 4, aggressor Buy}

  Fill 2: order 2 @ 103. qty = min(4, 3) = 3; match 3. After: order 2 leaves 0; order 5 leaves 1.
  #18 PRV OrderExecuted{order 2, match 3, 103, qty 3, leaves 0, Maker}
  #19 PRV OrderExecuted{order 5, match 3, 103, qty 3, leaves 1, Taker}
  #20 PUB OrderExecuted{order 2, match 3, qty 3}
  #21 PUB Trade{match 3, 103, qty 3, aggressor Buy}

  No ask is left: the fills stop with taker leaves 1.
  #22 PUB AddOrder{order 5, Buy, 103, qty 1}
                                   -- GTC remainder: quantity = leaves 1, not 10 or 8

  Book after seq 5:  asks  none
                     bids  103: order 5 (1 of 10, filled 9)

seq 6  Replace old id 5, new id 6, price 101, new total 12, IOC
          Order 6: Buy, filled 9 (from order 5), leaves = 12 - 9 = 3.
          No ask: it cannot trade. But it is IOC, so step 2, not step 3.
  #23 PRV OrderReplaced{old 5, new 6, price 101, new total 12, leaves 3}
  #24 PUB OrderDeleted{order 5}
                                   -- not PUB OrderReplaced
  #25 PRV OrderCanceled{order 6, canceled 3, IocRemainder}
                                   -- no fill; the IOC remainder is private; order 6 is never public (D2)

  Book after seq 6:  empty

seq 7  SubmitLimit id 7  Buy 5 @ 98 GTC
  #26 PRV OrderAccepted{order 7, Buy, 98, qty 5, Gtc}
  #27 PUB AddOrder{order 7, Buy, 98, qty 5}

seq 8  SubmitLimit id 8  Sell 2 @ 99 GTC
  #28 PRV OrderAccepted{order 8, Sell, 99, qty 2, Gtc}
  #29 PUB AddOrder{order 8, Sell, 99, qty 2}
                                   -- 99 > the best bid 98: no trade

seq 9  SubmitLimit id 9  Buy 3 @ 97 GTC
  #30 PRV OrderAccepted{order 9, Buy, 97, qty 3, Gtc}
  #31 PUB AddOrder{order 9, Buy, 97, qty 3}

  Book after seq 9:  asks   99: order 8 (2)
                     bids   98: order 7 (5)
                            97: order 9 (3)

seq 10 Replace old id 8, new id 10, price 98, new total 3, GTC
          Order 10: Sell, filled 0, leaves 3. The highest bid 98 >= 98: step 2.
  #32 PRV OrderReplaced{old 8, new 10, price 98, new total 3, leaves 3}
  #33 PUB OrderDeleted{order 8}

  Fill 1: order 7 @ 98. qty = min(3, 5) = 3; match 4. After: order 7 leaves 2; order 10 leaves 0.
  #34 PRV OrderExecuted{order 7, match 4, 98, qty 3, leaves 2, Maker}
  #35 PRV OrderExecuted{order 10, match 4, 98, qty 3, leaves 0, Taker}
  #36 PUB OrderExecuted{order 7, match 4, qty 3}
  #37 PUB Trade{match 4, 98, qty 3, aggressor Sell}
                                   -- order 10 fills completely: no AddOrder, it is never public (D2)
                                   -- order 7 is partly filled and stays

  Book after seq 10: asks  none
                     bids   98: order 7 (2 of 5, filled 3)
                            97: order 9 (3)

seq 11 SubmitLimit id 11  Sell 1 @ 101 GTC
  #38 PRV OrderAccepted{order 11, Sell, 101, qty 1, Gtc}
  #39 PUB AddOrder{order 11, Sell, 101, qty 1}

seq 12 Replace old id 11, new id 12, price 97, new total 7, IOC
          Order 12: Sell, filled 0, leaves 7. The highest bid 98 >= 97: step 2.
  #40 PRV OrderReplaced{old 11, new 12, price 97, new total 7, leaves 7}
  #41 PUB OrderDeleted{order 11}

  Fill 1: the highest bid first: order 7 @ 98. qty = min(7, 2) = 2; match 5.
          After: order 7 leaves 0; order 12 leaves 5.
  #42 PRV OrderExecuted{order 7, match 5, 98, qty 2, leaves 0, Maker}
  #43 PRV OrderExecuted{order 12, match 5, 98, qty 2, leaves 5, Taker}
                                   -- price improvement for a sell: 98, not the limit 97
  #44 PUB OrderExecuted{order 7, match 5, qty 2}
  #45 PUB Trade{match 5, 98, qty 2, aggressor Sell}

  Fill 2: order 9 @ 97. qty = min(5, 3) = 3; match 6. After: order 9 leaves 0; order 12 leaves 2.
  #46 PRV OrderExecuted{order 9, match 6, 97, qty 3, leaves 0, Maker}
  #47 PRV OrderExecuted{order 12, match 6, 97, qty 3, leaves 2, Taker}
  #48 PUB OrderExecuted{order 9, match 6, qty 3}
  #49 PUB Trade{match 6, 97, qty 3, aggressor Sell}

  No bid is left: the fills stop with taker leaves 2.
  #50 PRV OrderCanceled{order 12, canceled 2, IocRemainder}
                                   -- IOC remainder: private only

  Book after seq 12: empty
```

Totals: 12 commands, 50 events (#1 to #50), `match_id` 1 to 6. The book is not crossed after each command.
