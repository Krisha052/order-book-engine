# Limit Order Book & Matching Engine (C++20)

A single-instrument limit order book with price-time priority matching, a synthetic order-flow simulator, CSV replay, and a benchmark harness that reports throughput and per-event latency percentiles. The engine also runs as a [networked exchange](#networked-exchange): a binary TCP order-entry protocol and a UDP market data feed, with an I/O thread and a matching thread connected by lock-free SPSC ring buffers.

**Headline numbers** (Apple M1, Apple clang 17, `-O3 -flto`, 10M simulated events):

| Metric | Result |
|---|---|
| Throughput (median of 5 runs) | **~32 M events/s** (≈31 ns/event) |
| Per-event latency p50 / p90 / p99 | ≤ 42 ns / ≤ 42 ns / 125 ns |
| p99.9 | ~3 µs (OS scheduling / interrupts) |

See [Benchmarks](#benchmarks) for methodology and caveats, especially timer resolution.

## Features

- **Order types:** limit (GTC, IOC, FOK), market, cancel, modify
- **Matching:** strict price-time priority. Trades execute at the resting order's price, and an incoming order sweeps as many levels as its limit allows.
- **Modify semantics:** reducing quantity at the same price keeps queue position. A price change or quantity increase is a cancel-replace that loses priority and may trade.
- **Validation:** rejects zero quantity, out-of-range prices, duplicate live IDs, unknown IDs, and FOK orders that can't fill completely
- **Order flow:** a deterministic, seeded simulator, plus CSV record/replay (`obgen` → `obreplay`)
- **Tests:** unit tests, randomized structure tests, and differential fuzzing against a reference implementation, all run under AddressSanitizer and UBSan

## Design

```
            add / cancel / modify
                     │
              ┌──────▼──────┐   id → slot   ┌─────────────┐
              │  OrderBook  │──────────────▶│   IdMap     │ open addressing,
              └──────┬──────┘               └─────────────┘ backward-shift delete
        ┌────────────┴────────────┐
   bids[price-min]          asks[price-min]       one Level per tick (flat array)
        │                         │
   Level{head,tail,count,total}   …               FIFO = intrusive doubly linked
        │                                         list of uint32 pool indices
   Node pool (vector + free list)
   LevelBitset (2-level) per side ─────────────▶  next non-empty level via ctz/clz
```

The choices below are the ones that matter for latency.

1. **Integer ticks, flat level arrays.** Prices are `int64` ticks, so there's no floating point anywhere. Each side is an array indexed by `price - min_price`, so finding a price level is a subtraction rather than a tree lookup. This assumes a bounded tick range per instrument (configurable, 65,536 ticks by default), which is normal for exchange-listed products.
2. **Two-level bitset for best price.** When the best level empties, the next one is found by scanning a summary word (one bit per 64 levels) and then one data word, using `__builtin_ctzll` and `__builtin_clzll`. That takes a couple of instructions however sparse the book is, instead of walking empty ticks.
3. **Index-linked FIFO queues.** Orders live in a `std::vector<Node>` pool with a free list, and queues link pool indices (`uint32_t`) rather than pointers. Nodes are 32 bytes and contiguous, and there's no allocator call on the hot path after warm-up.
4. **Custom hash map for cancels.** `IdMap` is open addressing with linear probing, kept at 50% load or less. It uses backward-shift deletion instead of tombstones, so the cancel-heavy churn typical of real markets doesn't slowly degrade lookups.
5. **Sizing for depth, not volume.** The pool and map are sized for the expected *resting* depth. My first benchmark sized them for the total event count and ran about 9x slower (3.5M vs 32M events/s), because a sparse 256 MB hash table turns every lookup into a cache miss. The structures still grow if the book gets deeper.

### Order-flow simulator

`generate_flow` produces a reproducible event stream for a given seed. It models a market reacting to a hidden **fair value** that moves as a random walk:

- **Passive orders** quote a geometric number of ticks around fair value, but never cross the spread. When fair value moves, new quotes improve the touch on one side.
- **Takers** (market orders, plus 10% of limit orders) lean toward fair value. If it sits above the book's mid, buys are more likely to cross, and vice versa. This consumes levels and moves the price.
- The generator runs a **shadow copy of the book**, so cancels and modifies target orders that are actually still resting, as real participants do, and it can keep the book at a steady depth (`target_resting`). Set `realistic_cancels = false` to target stale IDs and exercise the reject paths.

The default mix comes out to about 56% limit, 35% cancel, 5% market and 4% modify. Order sizes are lognormal, with a median of about 20 lots.

Getting this right took a few iterations, each found by measuring:
1. The first version picked random past orders to cancel, so **86% of cancels missed** because the order had already filled. Those misses are cheap, so they made latency look better than it should.
2. Pricing orders off the real best bid/ask fixed that, but on some seeds the price **never moved**: zero improving bids in 150K events. The benchmark then barely exercised the "level emptied, find the next price" path, and a planted best-price bug slipped through one test seed.
3. The fair-value model makes prices drift (about 1,300 ticks over 10M events), levels empty and refill, and the best bid or ask change on about 1% of events. Every test seed now catches that planted bug.

## Build & run

Requires a C++20 compiler (Clang 15+ or GCC 12+) and `make`.

```bash
make              # release binaries in bin/
make test         # unit + differential tests under ASan/UBSan
make bench        # 5M events, 5 runs

./bin/obbench --events 10000000 --runs 5 --csv build/bench_results.csv
./bin/obgen   build/flow.csv --events 200000 --seed 7
./bin/obreplay build/flow.csv --trades build/trades.csv --depth 5
```

`obreplay` prints a summary and the final ladder:

```
Replayed 200000 events in 0.006 s (35.63 M events/s, including trade output)
42348 trades, 598871 lots filled, 3057 rejects, 1011 orders resting

   bid qty |  price   |    ask qty
           |    32947 |       1258
           |    32946 |       1881
           |    32945 |       1381
           |    32944 |       1555
           |    32943 |        255
       816 |    32942 |
       133 |    32941 |
      1278 |    32940 |
     ...
```

The event CSV format is `type,id,side,price,qty,tif`, for example `LIMIT,17,B,32760,25,GTC` or `CANCEL,17,B,0,0,GTC`. Any external order flow converted to this format can be replayed.

## Benchmarks

`obbench` generates all events up front, so generation isn't timed, and then makes two kinds of measurement:

- **Throughput:** each run replays every event through a fresh book in one timed loop, with no per-event timing overhead. The median of N runs is reported.
- **Latency:** one replay with a `steady_clock` read before and after every event. It reports p50, p90, p99, p99.9 and max, overall and by event type.

Results from Apple M1, 10M events, seed 42:

```
Event mix: 5602169 limit, 499694 market, 3465279 cancel, 432858 modify
Result:    2092281 trades, 29514402 lots filled, 151764 rejects (0 cancels of already-filled orders)
Final book: 1012 resting orders, best bid 33818 / best ask 33819
Price action: best bid/ask changed on 1.0% of events; best bid ranged 32551..33831

Throughput (5 runs): median 32.17 M events/s   best 32.53 M events/s   (31.1 ns/event)

Per-event latency in ns (timer tick ~41 ns):
  type          count      p50      p90      p99    p99.9
  ALL        10000000       42       42      125     2833
  LIMIT       5602169       42       42      125     2791
  MARKET       499694       42       83      167     3125
  CANCEL      3465279       42       42       84     2875
  MODIFY       432858       42       83      166     2875
```

**Caveats about these numbers:**

- **Timer resolution:** on Apple Silicon, `steady_clock` ticks every ~41.7 ns, which is longer than the median event takes. So p50/p90 values of "42 ns" mean "under one timer tick", and the latency percentiles are quantized to that tick. The throughput figure (about 31 ns per event on average) is the more precise measure of typical cost. On x86 Linux, a calibrated `rdtsc` would give cycle-level resolution.
- **Tail latency:** the p99.9 and max values are dominated by the OS (scheduler preemption, interrupts, page faults during warm-up), not the matching logic. A production setup would pin the thread to an isolated core, pre-fault memory and disable frequency scaling.
- **Scope:** the timings measure the matching engine alone. They don't include network I/O, message parsing or the exchange's gateway thread (see [Networked exchange](#networked-exchange)).

## Testing

`make test` builds with `-fsanitize=address,undefined` and runs 70 tests: 26 for the matching engine (below), 34 for the networked exchange (protocol framing, ring buffer, exchange core, batching) and 10 for the probe client. The 26 engine tests are:

- **Unit tests** for each matching rule: FIFO within a level, trading at the maker's price, multi-level sweeps, IOC and FOK behavior, market orders on an empty book, cancelling from the middle of a queue, modify priority rules, validation, and range edges.
- **Data-structure tests**, which compare `LevelBitset` against `std::set` (sizes chosen around the 64-bit word boundaries) and `IdMap` against `std::unordered_map` under 300K random inserts and erases.
- **Differential fuzzing**, which runs about 1.6M simulated events through both the optimized engine and a simple `std::map` + `std::list` [reference book](tests/reference_book.hpp). After every event it checks that both produce the same `ExecResult`, the same trades in order, the same best bid/ask and the same order count, and at the end that the full depth matches. Narrow price ranges force constant level emptying and refilling across bitset word boundaries.

To check that the tests catch real bugs, I planted three in scratch copies of the engine. Each was caught:

| Planted bug | Caught by |
|---|---|
| A new bid that improves the price doesn't update the best bid | 5 tests; every differential seed diverges within 134 events |
| New orders go to the front of their price level (FIFO violation) | 8 tests, including 4 unit tests and all 4 differential tests |
| FOK liquidity check uses `>` instead of `>=` | 2 tests: a unit test and the aggressive-flow differential test |

## Networked exchange

`obexchange` wraps the unchanged `OrderBook` in a single-process exchange (full spec: [`PROTOCOL.md`](PROTOCOL.md); architecture: [`DESIGN.md`](DESIGN.md) section 2):

- **Order entry over TCP** with a fixed-layout little-endian binary protocol: Logon, NewOrder, Cancel, Modify and Logout in; Ack, Reject, Fill and CancelAck out. One session per connection, with sequence numbers checked per session.
- **Market data over UDP:** Trade and BookUpdate messages packed into sequenced datagrams for each subscriber.
- **Two threads:** an I/O thread frames, decodes and validates messages and writes responses; a matching thread owns the book. They communicate only through two lock-free single-producer/single-consumer ring buffers (`include/exchange/spsc_ring.hpp`), one in each direction.

```bash
make bin/obexchange
./bin/obexchange                     # order entry on 127.0.0.1:9001 (TCP), market data on 9002 (UDP)
./bin/obexchange --order-port 0 --md-port 0   # pick free ports; they are printed on the "OBX ready" line
```

**Testing the exchange:**

- `make test` includes 34 exchange tests, among them a ring-buffer stress test and protocol encode/decode round trips.
- `make integration` starts an ASan/UBSan exchange and runs a client that replays simulated order flow in lockstep, checking every response message against the [reference book](tests/reference_book.hpp) and rebuilding the book from the UDP feed to compare with the final state. The default run (5,000 events) checks 7,820 messages; `./tests/integration.sh ./bin/obexchange-asan --events 50000` checks about 73,000.
- `make tsan` runs the ring stress test and the integration test against a ThreadSanitizer build of the exchange, with and without micro-batching.

## Exchange reverse-engineering lab: micro-batching results

The engine is wrapped, unchanged, in a TCP exchange with hidden behaviors; a probe client measures it from the outside and an analysis tries to infer each behavior (design: `DESIGN.md`, protocol: `PROTOCOL.md`). The first behavior is micro-batching: the exchange collects orders for N µs and processes them together. Every number below comes from the report named, generated from the runs listed there. All runs: Apple M1, AC power, Low Power Mode off, fixed seeds.

**Confirmatory sweep** (`reports/batching.md`; `make batching-sweep`, seeds 401–406; `make batching-controls`, seeds 501–524; report: `make report EXP=batching CTRLSET=runs/20261210T213426Z_baseline MORECTRL=<controls set>`). The analysis rules were committed to `DESIGN.md` before these runs and not changed after.

- **phase** (cluster timing of `exchange_ts`) and **sawtooth** (round trip against the send's position in the window) each detected batching in **24/24** runs with N from 10 µs to 2,000 µs, with N right in all 24 (phase: 95% interval covers the true value; sawtooth: exact on a 1 µs grid).
- On 30 batching-off controls: phase **0/30** false detections (95% CI 0.0–11.6%), sawtooth **1/30** (0.1–17.2%). The combined blind rule below (both detect and agree within 10%) gives **0/30** (0.0–11.6%; `reports/blind_batching.md` section 2c).
- The **pair** estimator (two orders a known gap apart) is unreliable below N = 500 µs and false-detected 23/30 controls; it is reported as a secondary check only and never decides.

**Blind test** (`reports/blind_batching.md`; `make blind-batching`, `make blind-estimate`, `make blind-score`). 40 runs with configs drawn from a seed committed only as a hash (34 batching, N log-uniform in 10–2,000 µs; 6 off); the estimates were committed before the configs were decrypted. Batching is called only if phase and sawtooth both detect, agree within 10% and are ≤ 2,200 µs; a run is correct if the call matches and N̂ is within 10% of N.

| Primary (failed runs count as incorrect) | Result | 95% CI |
|---|---|---|
| Sensitivity (batching called, N within 10%) | 27/34 = 79% | 62.1–91.3% |
| False detections | 1/6 = 17% | 0.4–64.1% |
| Accuracy | 32/40 = 80% | 64.4–90.9% |

- **8 of the 40 runs failed** because the laptop lid was closed during the set and the machine slept (the power log shows "Clamshell Sleep"); the frozen rules count them as incorrect, and the one "false detection" is a failed off run. The set is kept as recorded.
- Secondary, excluding the failed runs: sensitivity **27/27** (87.2–100%), false detections **0/5** (0.0–52.2%), accuracy **32/32** (89.1–100%). Median N error where batching was called: 0.0007% (largest 0.0207%).
- Secondary, under the confirmatory sweep's stricter N criterion: **22/34** batching runs correct (46.5–80.3%). Pooled false-detection rate, 30 controls plus the blind off runs: **1/36** (0.1–14.5%).
- Since then the runner has a **sleep guard** (lid open; power-log and clock-gap checks before and after every run; an affected set is stopped and reported as aborted). It is **unit-tested but not yet verified against a real sleep**. A second blind set is optional future work.

## Possible extensions

- Replay real exchange data, for example NASDAQ TotalView-ITCH sample files, through a parser that converts to this event format
- Support multiple instruments, with one book per symbol sharded across cores
- Add self-trade prevention, iceberg/hidden orders and stop orders
