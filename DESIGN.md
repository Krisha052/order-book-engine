# Exchange Reverse-Engineering Lab: Design

Status: milestone 1 (design only, no code yet).

This document is **internal**. It describes how the exchange is built, including the hidden behaviors. The public interface is in [PROTOCOL.md](PROTOCOL.md), which a participant (and the probe and analysis code) is allowed to know. Nothing in the analysis may depend on anything in this document beyond what PROTOCOL.md states.

---

## 1. Goal

Build a small networked exchange around the existing matching engine, give it undocumented behaviors that a real venue might have, and then rediscover those behaviors **from outside**, using only what a participant observes: its own send and receive times, the exchange's acks, fills and timestamps, and the public market data.

The project is in two halves that must stay separate:

| Exchange side (knows the truth) | Participant side (knows only PROTOCOL.md) |
|---|---|
| Gateway, matching engine, hidden behaviors, ground-truth log | Probe client, experiment logs, statistical analysis |

The ground-truth log exists only to **score** the analysis afterwards. The analysis never reads it.

## 2. Architecture

```
                      ┌──────────────────────────── obexchange (one process) ────────────────────────────┐
                      │                                                                                   │
 probe session A ─TCP─┤  ┌────────────── I/O thread ──────────────┐        ┌────────── engine thread ─────────┐ │
 probe session B ─TCP─┤  │ recv() spin loop over sockets           │        │ drain inbound ring → pending      │ │
 probe session C ─TCP─┤  │ frame + decode + validate session/seq   │ inbound│ [a] batch collector (window N µs)  │ │
                      │  │ stamp t_gw_in                           │  SPSC  │ [d] order batch by tie-break rule  │ │
                      │  │ [c] per-session rate throttle           ├───────►│ [b] spin delay(queue depth)        │ │
                      │  │                                         │  ring  │ stamp exchange_ts                  │ │
                      │  │ encode + write order-entry responses    │◄───────┤ ExchangeCore → ob::OrderBook       │ │
 subscribers ◄──UDP───┤  │ encode + send market data packets       │outbound│ build Ack/Fill/CancelAck/MD events │ │
                      │  └─────────────────────────────────────────┘  SPSC  └────────────────────────────────────┘ │
                      │                                                ring                    │                  │
                      │                                                       truth log (memory → CSV at exit)     │
                      └───────────────────────────────────────────────────────────────────────────────────────────┘

 obprobe (separate process)                           analysis (Python)
 ┌──────────────────────────────────────┐            ┌──────────────────────────────────────────┐
 │ sender thread: scripted experiment,   │  CSV logs  │ one module per behavior:                  │
 │   timed sends on N sessions           ├───────────►│ hypothesis → experiment → evidence →      │
 │ receiver thread: poll all sockets +   │            │ estimate + confidence → report (.md+.png) │
 │   UDP feed, stamp every read          │            └──────────────────────────────────────────┘
 │ in-memory log → CSV at end            │                 ▲ blind mode: scored against sealed
 └──────────────────────────────────────┘                 │ config + truth log by a separate scorer
```

Components and where they will live:

| Component | Files (planned) | Role |
|---|---|---|
| Engine (existing, unchanged) | `include/orderbook/`, `src/` | Price-time matching |
| Protocol codec | `include/exchange/protocol.hpp`, `src/exchange/protocol.cpp` | Encode and decode every PROTOCOL.md message. Shared by the exchange and the probe |
| `ExchangeCore` | `src/exchange/core.cpp` | Pure logic: sessions, order table, ID mapping, calls into `OrderBook`, produces outbound messages. No sockets, no clocks |
| Hidden-behavior policies | `src/exchange/policies.cpp` | Batching, delay, throttle, tie-break. Pure functions of (state, time), driven by config |
| Runtime | `src/exchange/runtime.cpp`, `apps/exchange.cpp` | Threads, sockets, real clocks, rings, truth log |
| Probe | `apps/probe.cpp`, `src/probe/` | Experiments, timestamped logging |
| Analysis | `analysis/` | Python package, one module and one report per behavior |

## 3. Wrapping the engine without changing it

`ob::OrderBook` is used only through its public API (`add_limit`, `add_market`, `cancel`, `modify`, `trades`, `volume_at`). No file under `include/orderbook/` or `src/` changes, and the existing 26 tests keep running under ASan/UBSan exactly as now.

`ExchangeCore` adds what an exchange needs and the engine doesn't have:

- **ID mapping.** The engine has one global `OrderId` space. The gateway assigns `exchange_order_id` from a counter and keeps an order table: `exchange_order_id → {session, client_order_id, side, price, remaining qty}`, plus `(session, client_order_id) → exchange_order_id`. Because the gateway hands out IDs, the engine's `DuplicateId` reject can never fire. Duplicate *client* order IDs are caught by the gateway before the engine is called.
- **Fills.** After each engine call, `trades()` lists `{taker, maker, price, qty}`. The core looks up both IDs in the order table, sends a Fill to each owner with `leaves_qty` from the table (the engine doesn't report the maker's remaining quantity, so the table tracks it), then calls `clear_trades()`.
- **Market data.** The core knows which price levels an event could have changed: the order's price, a modify's old and new price, and every trade price on the opposite side. After the event it reads `volume_at` for each of them and emits a BookUpdate where the value changed. This needs no engine changes and costs a few lookups per event.
- **Session teardown.** Cancel on disconnect walks the session's live orders in the order table and cancels each in the engine.

Keeping `ExchangeCore` free of sockets and real time matters for testing: every hidden behavior can be unit tested with a fake clock and scripted input, deterministically, under ASan/UBSan (section 10).

## 4. Threading model

**Exchange: two threads, both spinning.**

1. **I/O thread.** Busy loop: a non-blocking `recv()` on every open session socket (new connections and market data subscriptions are checked every 1,024 passes), then read, frame, decode, apply the throttle, and push to the inbound ring. Then drain the outbound ring and write. It also releases throttle-delayed messages when their time comes.
2. **Engine thread.** Busy loop: drain the inbound ring into a local pending queue, decide what to process now (batching), apply the delay, call `ExchangeCore`, push the outbound messages.

The two are connected by two lock-free single-producer single-consumer rings (fixed capacity, power of two, acquire/release atomics on head and tail).

Why this shape:

- **It is where the behaviors live on a real venue.** Throttles are enforced at the gateway. Queuing delay comes from the queue between gateway and matcher. Batching and tie-breaking are matcher decisions. Splitting the threads this way puts each hidden behavior in the stage where it would really sit, and gives behavior (b) a real queue whose depth the engine can measure.
- **Single-threaded matching.** The engine is single-threaded by design. One engine thread owns the book, so there are no locks on the matching path.
- **Spinning instead of blocking.** Measured on this M1 (scratch benchmark, `-O2`, 2,000 to 20,000 iterations each):

  | Wait primitive | Overshoot p50 | Overshoot p99 |
  |---|---|---|
  | `std::this_thread::sleep_for(100 µs)` | 30.8 µs | 38.6 µs |
  | `poll(…, 1 ms)` | 136 µs | 268 µs |
  | spin on `steady_clock` until target (+5 µs) | 42 ns | 42 ns (p99.9 9 µs) |

  A blocking wait adds tens to hundreds of microseconds of random error. That is the same scale as the effects the analysis has to find, so it would bury them. Spinning lands within one timer tick except when the OS preempts the thread. The cost is two cores at 100% for the exchange and two for the probe.

- **Cores.** The M1 has 4 performance and 4 efficiency cores. macOS has no thread-affinity API, so threads can't be pinned. They get the `QOS_CLASS_USER_INTERACTIVE` hint so the scheduler prefers performance cores. On Linux the runtime will optionally pin with `pthread_setaffinity_np`. Four spinning threads on a 4-performance-core machine is at the limit. Preemption noise is expected and will be measured, not assumed away.

**What the threads do in practice (milestone 2).**

- **I/O loop cost.** The original loop rebuilt the `pollfd` array and called `poll()` with a zero timeout on every pass. On macOS that pass took about 16 µs on average, and the investigation in `reports/baseline.md` §7 traced most of the ~33 µs median from probe `send()` to gateway read to it: removing `poll()` (`--io-mode spin`) cut the pass to about 1.3 µs and that stage by about 16 µs in every paired round, while keeping the `pollfd` list (`--io-mode poll-cached`) changed nothing. `spin` is now the default; `poll` and `poll-cached` remain as options. The cost of `spin` is one `recv()` system call per open connection per pass, which is fine for the few sessions used here but would not scale to hundreds (that is where `epoll`/`kqueue` would come in). Socket reads use 64 KB chunks and only happen when the inbound ring has room for a whole chunk's worth of messages, so a slow engine pushes back into the kernel socket buffer (and then onto the client's TCP window) instead of dropping anything.
- **Order tables reserved at startup.** The core's order pool, its two hash tables (exchange order ID → order, and (connection, client order ID) → exchange order ID) and the engine's own `OrderBookConfig::expected_orders` are all sized from `--max-orders` (default 1,000,000) before the engine thread starts. The tables use open addressing with a capacity fixed at construction, so a run that stays within the reservation never rehashes on the engine thread. The client order ID table keeps every accepted ID for the whole session, so the reservation counts orders *accepted over the run*, not only those live at once. Exceeding it still works, but the table doubles on the engine thread. That growth is counted and written to `events.csv` as a `G` event with the time, so an analysis can see it and rule it out (or in) as a source of a latency spike.
- **Outbound back-pressure is logged.** If the engine finds the outbound ring full it spins until there is room. Every such wait is written to `outbound_stalls.csv` (the message being processed, start and end time, duration), so milestone 5 can show from the truth log that observed delay did not come from the engine waiting on the I/O thread. In every milestone 2 run so far the count was 0.
- **Market data is part of milestone 2.** The UDP feed (book updates and trades, one packet per engine event, split at 1,400 bytes, heartbeat every second when idle) is built and tested here, because the integration test needs it to check that the published book matches the matching engine.

**Probe: two threads.** One sender thread executes the experiment schedule across all of its sessions. Because one thread sends for every session, two orders from two different sessions can go out back to back with a controlled gap, which two sender threads couldn't guarantee. One receiver thread polls every TCP socket and the UDP socket and timestamps each read.

**Alternatives considered:**

| Option | Why not |
|---|---|
| Single-threaded exchange (one event loop doing I/O and matching) | Simpler and deterministic, but the only queue is the kernel socket buffer, which the exchange can't see. Behavior (b) would have to be faked. Also less like a real gateway/matcher split |
| `epoll` / `kqueue` | Better at hundreds of connections. With fewer than 20 sockets, a `recv()` spin loop is faster still and works the same on macOS and Linux. (The first version used `poll(0)`; it was measured to cost ~16 µs per pass on macOS and replaced, see §7 of the baseline report) |
| Mutex-protected queues | Lock handoff between threads adds microseconds of jitter. A two-index SPSC ring is about 50 lines and easy to test |
| Thread per session | More threads than cores, so scheduler noise dominates |

## 5. Clocks and timestamps

There are three clock domains, and the analysis has to respect which one each number comes from.

| Domain | Clock | Resolution on M1 (measured) | Used for |
|---|---|---|---|
| Exchange published | `system_clock` (UTC, ns since epoch) | **1 µs** (`system_clock` period is 1/1,000,000 s on macOS; smallest observed step 1,000 ns) | `exchange_ts` on every outbound message |
| Exchange internal | `steady_clock` | ~41.7 ns (smallest observed step 41 ns) | Truth log, batch boundaries, spin delays, throttle windows |
| Participant | `steady_clock` in the probe | ~41.7 ns | Send and receive stamps |

Decisions:

- **`exchange_ts` uses wall-clock UTC, not the monotonic clock.** Real exchanges publish UTC. On one machine, both processes' `steady_clock` read the same hardware counter, so publishing a monotonic time would let the probe subtract it from its own stamps directly. No real participant can do that. With UTC timestamps against a monotonic local clock, the analysis has to treat them as separate domains: use differences within one domain, or estimate the offset the way NTP does, from minimum round trip times. The 1 µs resolution on macOS is a real limitation and will be stated with every result. Linux gives ns.
- **Only one exchange timestamp per message.** Some venues (Eurex ETI, for example) publish several: gateway in, matching engine in, gateway out. That would make most of the hidden behaviors almost directly visible. Publishing only the matching-engine time is a deliberate choice that makes the problem harder and closer to most venues.
- **Gateway timestamps: reserved, off.** If a behavior turns out to be undetectable with one timestamp, a config setting `publish.gateway_ts` can turn on a second published timestamp, the gateway receive time. Because that changes message layouts, it would be protocol `version = 2`, documented as an addendum to PROTOCOL.md. Version 1 stays as it is. Until it's needed, the key is accepted only as `false`. Any report that uses it will say so.
- **Where stamps are taken.**
  - `t_gw_in` (internal): right after a complete message is framed off the socket.
  - `exchange_ts`: on the engine thread, after any injected delay and immediately before the engine call. All messages caused by that one event share it.
  - Probe send: `steady_clock` read immediately before and immediately after `send()`. Both are logged, so the uncertainty of the send time is known.
  - Probe receive: one `steady_clock` read right after each `recv()` returns. Several messages from one read share that stamp, and the log records a `read_id`. TCP can merge messages into one read, so this has to be modelled, not ignored.
- **`TCP_NODELAY` on every socket**, on both sides. Nagle's algorithm holds small writes back to merge them, which is itself a hidden batching behavior and would contaminate experiment (a).

## 6. Hidden behaviors

All are off by default. With everything off, the exchange behaves exactly as PROTOCOL.md describes: a continuous FIFO matcher. Each behavior is controlled by config keys (section 7), and each has a fixed place in the pipeline:

```
socket → [c] throttle (I/O thread) → inbound ring → [a] batch collector → [d] batch ordering → [b] delay → engine
```

### (a) Micro-batching

- **Rule.** Time is cut into windows `[φ + kN, φ + (k+1)N)` on the exchange's internal clock, where `N` is `batch.interval_us` and the phase `φ` is fixed when the exchange starts. A message belongs to the window that contains the time **the engine thread took it off the inbound ring** (its dequeue time, logged as `t_dequeue`). At the window's end boundary, the engine thread processes every message it dequeued before the boundary, one after another, in dequeue order. Messages dequeued while a batch is being processed belong to the window open at that moment.
- **Why dequeue time and not `t_gw_in`** (changed in milestone 4). Using the gateway read time would need the engine to know that no message read before the boundary is still in the ring, which takes a watermark published by the I/O thread and would delay each batch by up to one I/O loop pass. Dequeue time is exact, logged, and close to `t_gw_in` (the inbound ring stage has a median below 1 µs in the baseline). The price: a message delayed in the gateway can slip into the next batch. That is arguably what a real matcher does too, and the truth log records each message's batch, so scoring is exact.
- **Overrun.** The engine thread does not dequeue while it processes a batch. If processing (or a preemption of the engine thread) runs past the next boundary, messages that waited in the ring meanwhile are dequeued afterwards and join the window that contains their dequeue time; the boundary that passed with nothing pending produces no batch. The truth log flags the batch as an overrun (`t_end > boundary + N`).
- **Implementation (milestone 4).** `include/exchange/batcher.hpp` holds the window logic with no clock inside, so unit tests drive it with fake times. The engine thread pops a message, reads the clock, processes the pending batch first if its boundary has passed, then adds the message; when the ring is empty it checks the boundary and spins. `N` is a whole number of µs on the steady clock, and the phase is the engine thread's start time, so it differs between runs. `engine.csv` gains `t_dequeue_ns` and `batch_id`, and `batches.csv` has one row per batch (boundary, start and end, the UTC time read at the start, message count, overrun). Matching itself is untouched: each message still goes through `ExchangeCore::handle` with its own `exchange_ts`.
- **What is not batched.** This is not a frequent batch auction. There is no single clearing price. Each message is applied to the continuous book in turn, but only at boundaries. The interesting consequence is the change in time priority within a batch, which (d) then exploits.
- **Footprint outside.**
  - Round trip time gains a wait that is roughly uniform on `[0, N)`, depending on where in the window the order arrives.
  - `exchange_ts` values cluster just after boundaries, so they repeat with period `N`.
  - Orders sent at different times get the same `exchange_ts` (to the µs) when they land in the same window.
- **Parameters to recover:** `N`, and as a bonus the phase `φ`.

### (b) Load-dependent queuing delay

- **Rule.** Before processing each message, the engine thread measures `d`: the number of messages already received but not yet processed, not counting this one (local pending queue plus inbound ring occupancy). It spins for `delay = base_ns + slope_ns × d`, then processes the message.
- **Why defined this way.** It is a per-message service time that rises with load, a single-server queue with state-dependent service. Waiting time builds up across a burst: message `k` waits for every earlier message's delay as well as its own. That is how queueing really feels from outside, and the analysis has to model it rather than simply read off a per-message number.
- **Footprint outside.** In a burst of `B` messages that all arrive before processing starts, consecutive `exchange_ts` gaps shrink linearly as the queue drains. Gap `k` is about `base + slope × (B − k)`. The client-side round trip of message `k` grows roughly quadratically in `k`.
- **Parameters to recover:** `slope_ns` and `base_ns`.
- **Parameter scale.** `exchange_ts` has 1 µs resolution on macOS, so test values have to make every gap worth measuring span several µs. For example, `slope_ns` should be at least 1,000 to 2,000, so that one extra queued message moves a gap by one or two timestamp ticks. Values below that are not expected to be recoverable from exchange timestamps on macOS, and milestone 5 will test that claim, not assume it.

### (c) Rate throttle

- **Rule.** Per session, applied on the I/O thread. It counts order messages (NewOrder, Cancel, Modify) admitted in the sliding window `(t − W, t]`, where `W` is `throttle.window_us`. If admitting one more would exceed `K` (`throttle.limit`):
  - `throttle.mode = reject`: the message is rejected with `reason = 99` (the generic code in PROTOCOL.md). Rejected messages don't count toward the window.
  - `throttle.mode = delay`: the message is held, and released when the oldest admitted message leaves the window. Held messages keep their order, and later messages queue behind them. A message counts when it is released, and its `t_gw_in` is its release time.
- **Why per session.** Real gateways throttle per session or per member. This also lets the probe study (b) by spreading load over several sessions to stay under the throttle, which is the experiment-design point in section 8.
- **Footprint outside.** Reject mode: in a burst of `B > K`, messages `K+1 … B` get reason-99 rejects, and acceptance resumes about `W` after the first message. Delay mode: a step in latency at message `K+1`, and released messages spaced by the window.
- **Parameters to recover:** `K`, `W` and the mode.

### (d) Tie-breaking within a batch

- **Rule.** This only has an effect when (a) is on. Without batches, processing order is arrival order by construction, and the config loader rejects (d) without (a). Within one batch, messages are grouped by session, and **each session's own messages keep their relative order**, so a cancel can never overtake the order it cancels. The batch is then processed session by session, in an order given by `tiebreak.rule`:
  - `arrival`: no regrouping, pure arrival order. This is the control.
  - `random`: a fresh uniform permutation of the sessions in each batch, from a generator seeded with `tiebreak.seed`.
  - `session_asc` / `session_desc`: by `session_id`.
- **Footprint outside.** Two sessions put orders at the same price in the same batch. Whichever session goes first has queue priority, which shows up as which one fills first when a small aggressive order later hits that level. Under `arrival` the earlier sender always wins. Under `random` each wins about half the time. Under `session_*` the winner is set by the IDs, whatever the arrival order.
- **Parameter to recover:** the rule, which is categorical.

### Interactions

The behaviors are designed to be isolated **one at a time** with dedicated experiments. In blind mode several can be on together, and some confounding is real:

- With (a) and (b) both on, batches create bursts, so (b)'s delay appears at every boundary.
- (c) in delay mode changes when messages reach the batcher.

The analysis has to cope with that, or say it couldn't. Section 9 says how the scores will report it.

## 7. Configuration

A flat `key = value` text file, with `#` comments. It needs no parser dependency in C++, is a one-liner in Python, and diffs cleanly.

```ini
# configs/example.conf
batch.enabled         = true
batch.interval_us     = 500

delay.enabled         = false
delay.base_ns         = 1000
delay.slope_ns        = 2000

throttle.enabled      = false
throttle.mode         = reject      # reject | delay
throttle.limit        = 20          # K
throttle.window_us    = 10000       # W

tiebreak.rule         = arrival     # arrival | random | session_asc | session_desc
tiebreak.seed         = 7

publish.gateway_ts    = false       # reserved for protocol v2 (section 5)
```

- Unknown keys and invalid combinations (for example, a non-`arrival` tie-break without batching) stop the exchange at startup with an error. A typo never silently turns a behavior off.
- Public parameters (ports, price band, maximum quantity) are command-line flags and are documented in PROTOCOL.md.
- The exchange prints a SHA-256 of the config file at startup. Blind mode relies on this (section 9).

## 8. Probe client

### Language: C++

C++ for the sending and receiving parts, Python for orchestration and analysis. Reasons:

1. **Timing precision has to beat the effects being measured.** Some experiments send two orders from two sessions a few microseconds apart, or bursts of 100 messages back to back. A Python loop adds jitter of roughly 1 µs per iteration, with garbage-collection and interpreter pauses that are much longer. In C++ the sender's own jitter is close to the 41 ns clock tick.
2. **One codec.** The probe links the same `protocol.hpp` encoder and decoder as the exchange. The wire format is defined and tested once.
3. **Lower measurement noise is worth more than faster authoring here.** The downside of C++ is that experiments are slower to write. To soften that, experiments are parameterized through command-line flags, and Python scripts run sweeps by calling the probe.

### Structure (built in milestone 3)

- `obprobe --experiment <name> --seed <s> [params] --out runs/<set>/<run_id>/`. Sessions log on with chosen `session_id`s (`--session-id-base`, default 101). Experiment (d) needs to control and swap the IDs.
- **Two threads, each owning its own data.** The *sender* walks a schedule generated before the run, spinning until each planned time, then reads the clock, calls `send()` and reads it again. The *receiver* spins on `poll(0)` over every TCP socket and the market data socket and reads the clock right after each `recv()` returns. (`--recv-mode spin` calls `recv()` directly instead, like the exchange's I/O loop; it was tested and not adopted, because the evidence was mixed: baseline report §7, H5.) Each thread writes only its own pre-allocated record buffer; nothing is shared during measurement except two counters (responses received, sessions closed) that the sender reads to know when the run is complete.
- **Schedules are generated from the seed before the run.** No random draws or decisions happen in the timing loop, and the same seed gives the same schedule on every platform: the draws use `mt19937_64` (fully specified by the C++ standard) with hand-written inverse-CDF and rejection sampling, because `std::exponential_distribution` and `std::uniform_int_distribution` are implementation-defined.
- **Planned and actual send times are both logged**, so the sender's own lateness is measured, not assumed.
- **Records are fixed-size structs** in buffers sized from the schedule before the run and written as CSV only after it. A full buffer marks the run failed; it never drops rows silently.
- `analysis/run_experiment.py` runs a set: for each seed it starts a fresh exchange on free ports, runs the probe, stops the exchange with SIGINT, moves the truth log into the run directory, writes `meta.json` (commands, git commit and dirty flag, config SHA-256, machine, compiler, power source) and reconciles the run against the truth log.
- **Sleep prevention.** On macOS the run script holds a `caffeinate -i` assertion for as long as it runs. This was added after a real failure: during the first baseline set the laptop idle-slept 8.5 s into one run for 351 s (confirmed in `pmset -g log`), freezing both processes while the clocks kept running. The reconciliation now also fails any run with a gap over 1 s between the probe's clock samples, so a stalled run cannot pass silently.

### Clocks used by the analysis

The probe timestamps with `steady_clock`, the same clock as the exchange's internal truth log, so on one host the two logs are directly comparable. `exchange_ts` is UTC with 1 µs resolution on macOS. Rules:

1. Round trips use only the probe clock.
2. Timing structure inside the exchange (gaps, phases) uses only differences of `exchange_ts`.
3. One-way times mix the two clocks and are only a labelled cross-check. The probe logs `(steady, utc, steady)` every 100 ms in `clock.csv` to map between them; the baseline measured UTC drifting against the steady clock by about 16 ppm.

### E0 baseline (milestone 3)

Open loop: trial `i` starts at `t_i` with exponential gaps (mean 2 ms), sends a 1-lot buy limit order from session `i mod 4` at a uniform random price in 1000–1999, and cancels it at `t_i + 200 µs`. All orders are buys, so they never trade, and every order is cancelled, so the book stays empty and the exchange idle. 20,000 trials per run; the first 500 are marked warm-up and excluded from statistics. Five runs (seeds 1–5), each against a fresh exchange. Open loop is used because send times must not depend on the exchange's responses: they must hit random phases of any periodic process (needed by milestone 4), and a closed loop hides latency spikes by waiting them out. Results: `reports/baseline.md`.

### Experiment catalogue

Each experiment targets one behavior and has a control: the same experiment against an exchange with that behavior off.

| ID | Target | Design |
|---|---|---|
| E0 baseline | — | One order at a time at a random price far from the touch, each followed by a cancel. Send times are spaced at random (exponential gaps, seeded), so they hit random phases of any periodic process. Gives the round-trip distribution with no load. Built in milestone 3 |
| E1 batching | (a) | The E0 schedule unchanged against a batching exchange, plus the pairs schedule: two orders from two sessions a gap `δ` apart, `δ` on a log grid. Built in milestone 4 (section 9) |
| E2 depth | (b) | Bursts of `B` messages back to back, `B ∈ {1, 2, 4, …, 128}`, with long idle gaps so the queue is empty before each burst. The burst is spread round robin over several sessions so no session nears the throttle. This means E3 runs first to estimate `K` |
| E3 throttle | (c) | One session sends bursts of increasing `B`. The first anomaly (reject or latency jump) gives `K`. Then: after saturating, wait `τ` and send one message, bisecting on `τ` to find `W` |
| E4 tie-break | (d) | Sessions A and B each place 1 lot at the same quiet price (well away from the touch), with B sending `δ` after A. Then session C sends a 1-lot aggressor at that price, and whoever is filled had priority. Then both cancel. Arms: which session sends first, and which one holds the lower `session_id`, so that the session-ID rule isn't confused with send order or logon order |
| E5 race (stretch) | all | Two sessions race for the same liquidity with injected jitter, for reconstruction |

### Log schema

Each run directory `runs/<set_id>/<run_id>/` holds:

| File | Contents |
|---|---|
| `meta.json` | Commands, git commit and dirty flag, probe parameters, seed, OS, CPU, compiler, power source, exchange config path and SHA-256 |
| `schedule.csv` | `trial, arm, session_id, planned_ns, action, client_order_id, price, qty, side, warmup` (`planned_ns` relative to the run's start `t0`, which is in `probe_meta.json`) |
| `orders.csv` | One row per order-entry message sent or received, merged in time order (below) |
| `md.csv` | `read_id, local_ns, feed_seq, msg_type, exchange_ts_ns, price, qty, side, match_id`; one row per market data message (`B` book update, `T` trade, `H` heartbeat packet). `feed_seq` is the message's own sequence number |
| `clock.csv` | `steady_before_ns, utc_ns, steady_after_ns` |
| `probe_summary.txt`, `probe_meta.json` | Status, counts, buffer overflows, sender lateness; probe parameters |
| `reconcile.txt` | Result of `analysis/reconcile.py` |
| `truth/` | The exchange's internal log (`gateway_in.csv`, `engine.csv`, `gateway_out.csv`, `batches.csv`, `outbound_stalls.csv`, `events.csv`, `summary.txt`). Only reconciliation and the clearly labelled truth-log section of a report may read it; hidden-behavior analyses and blind mode may not |

`orders.csv` columns:

`run_id, experiment, trial, arm, session_id, dir, msg_type, client_seq, client_order_id, price, qty, exchange_seq, exchange_ts_ns, exchange_order_id, match_id, leaves_qty, reason, ack_type, planned_ns, t_pre_ns, t_post_ns, t_recv_ns, read_id`

- Sent rows (`dir = send`, `msg_type` L/Q/O/X/M) fill `client_seq`, `client_order_id`, `price`, `qty` where the message has them, plus `planned_ns` (absolute steady ns; empty for Logon/Logout), `t_pre_ns` and `t_post_ns` (clock just before `send()` and just after it returned).
- Received rows (`dir = recv`, `msg_type` G/A/J/F/C) fill the exchange fields the message carries, plus `t_recv_ns` (clock just after `recv()` returned) and `read_id`. `qty` is the fill quantity on F and the cancelled quantity on C; `reason` is the reject reason on J, the cancel reason on C, and the logon status on G.
- `trial` is found for received rows by matching `(session, client_order_id)` against the schedule; it is empty for Logon/Logout traffic.
- `read_id` numbers each `recv()`. Every message from one read shares it: their arrival order is known but their arrival times can't be separated.

## 9. Analysis and blind mode

### Structure

- `analysis/` is a Python package with one module per behavior. Each produces `reports/<behavior>.md` with its plots saved as PNG files in `reports/img/`, generated from run directories by a single command.
- Reports are Markdown generated by scripts rather than notebooks, so they rerun the same way, diff cleanly and work in CI. Every number in a report is computed from the run's logs, and the report header shows the command and the run's `meta.json`.
- **Run-to-run variation.** Each estimate is reported for several independent runs (separate exchange starts and probe seeds), not just one. The report shows the per-run estimates, their spread, and whether the within-run CIs agree with the spread between runs. A CI that's narrower than the run-to-run scatter means the noise model is missing something, and the report says so.
- Dependencies: pandas, NumPy, SciPy, statsmodels, matplotlib, pinned in `analysis/requirements.txt`.

### Planned methods

Each will be confirmed in its own milestone.

| Behavior | Hypothesis test | Estimate and confidence |
|---|---|---|
| (a) | Built in milestone 4: three estimators, below | |
| (b) | H0: burst inter-ack gaps don't depend on remaining depth (slope = 0) | OLS of gap on depth with robust (HC3) standard errors, giving CIs for `slope` and `base`. Residual plots to check the linear model |
| (c) | H0: acceptance doesn't depend on burst position | `K̂` from the first anomaly index across repeated bursts (reported as its distribution). `Ŵ` by bisection on recovery time, with repeated trials. Mode from the type of anomaly |
| (d) | One binomial hypothesis per rule: arrival predicts the earlier sender wins with p ≈ 1, random predicts p = 0.5, session rules predict wins by ID regardless of send order | Likelihood across the E4 arms for each rule. Report the most likely rule, its likelihood ratio against the next best, and per-arm win rates with exact (Clopper-Pearson) CIs. Only pairs inferred to be in the same batch count |

### Micro-batching estimators (milestone 4)

`analysis/batching.py` reads only the probe's files (`orders.csv`, `schedule.csv`, `probe_meta.json`) and writes `estimates.json`. `analysis/score_batching.py` is the only batching code that reads the config and the truth log. Every test uses a family-wise false-detection rate of 0.01.

- **phase** (E0 run). With batching, `exchange_ts` modulo `N` clusters just after the boundaries. Only the Ack of each E0 order is used: its cancel follows 200 µs later, so its phase is not independent. **The clock problem:** the windows run on the exchange's steady clock but `exchange_ts` is UTC, and on the development Mac the two drift apart by 7–15 ppm. Over a 40 s run that is 300–600 µs, enough to smear a 500 µs period completely. So the Rayleigh test runs on segments of `min(1 s, 2000 N)`, short enough that drift moves the phase by under `N/30`, and the segment statistics are summed. Under uniform phases the sum is about Gamma(k, 1) for `k` segments, which gives the p-value. Candidates are 5–5000 µs (whole µs), with a Bonferroni correction. Divisors of `N` cluster as strongly as `N` itself and multiples don't, so `N̂` is the largest significant candidate with at least half the strongest effect. The drift is then estimated from the phase advance between consecutive segments (the angle of `Σ C_s C̄_{s−1}`, so no unwrapping is needed). That gives `N̂` in `exchange_ts` units with a bootstrap CI over segment pairs, and the phase.
- **sawtooth** (E0 run, probe clock only). An order waits until the next boundary, so its round trip rises one-for-one with the time from arrival to that boundary and drops at each boundary. Test: the first Fourier coefficient of centred round-trip ranks against send time modulo each candidate period (`12|Σ u e^{iθ}|²/n` is Exp(1) under no relation). Then the phase is found, and the slope of the per-bin median round trip against the modelled wait (1 if the wait is the whole effect). The probe and the exchange share the steady clock here; a real participant would also have to fit a drift.
- **pair** (pairs run). Both orders of a pair land in the same batch with probability `1 − δ/N` for `δ < N`. A pair counts as same-batch when the exchange saw it compressed: `exchange_ts` difference under half the measured send gap (different batches are at least `δ/2` apart). Only gaps of 50 µs or more are used: below that, the exchange often sees pairs compressed even with batching off. `N` and a background rate are fitted by maximum likelihood; detection is a permutation test of the likelihood ratio, and the CI is a bootstrap over pairs. These two rules were chosen on development runs (seed 7, not in the sweep) after a fixed 10 µs threshold and a 20 µs minimum gap failed there.
- **Exploratory sweep and what it showed.** The first sweep (seeds 301–306, `reports/batching_exploratory.md`) gave false detections on most batching-off controls for all three estimators. The cause: when the probe's sender thread was preempted, its open-loop schedule sent every overdue order at once; those bursts reached the exchange together, and both period tests read the resulting clusters as periodicity. The pair estimator was also fooled by gaps that shrank on the way to the engine. One phase miss came from macOS slewing the system clock during a run, which broke the constant-drift assumption.

#### Confirmatory rules (fixed before the confirmatory sweep; nothing below was tuned on it)

Probe:
- **Overdue orders are skipped, not sent late.** When the sender reaches a NewOrder whose planned time passed more than 10 µs ago (`--skip-late-us 10`), it does not send it, and it also skips that order's cancel. Each skip is logged in `skipped.csv` (trial, session, planned time, the time of the decision, lateness) and counted in `probe_summary.txt`. A cancel whose order was sent is always sent, even late, so the book stays empty. Reconciliation counts a skipped order and its cancel as accounted for.

Analysis (all three use only the probe's files, as before):
- **Late sends are dropped.** An order counts as late if `t_pre − planned > 10 µs`. Late orders are excluded from all three estimators. (After the probe change none should remain; the rule also applies to older data.)
- **phase:** Ack timestamps are sorted and merged: a timestamp within 5 µs of the previous kept one is dropped, so a burst processed together counts once (and several probe orders in one batch count once, which is the same information). Detection is unchanged (segments of `min(1 s, 2000 N)`, Gamma null, Bonferroni over 5–5000 µs, α = 0.01, largest significant period with at least half the peak effect).
- **phase, drift allowed to vary:** the drift is estimated in 2 s blocks. Within a block, consecutive short segments of `min(1 s, 200 N)` give the phase advance (the angle of `Σ C_s C̄_{s−1}`), which stays unambiguous for drifts up to 2500 ppm. N̂ is N on the grid times one plus the time-weighted mean of the block drifts, i.e. the average window length in `exchange_ts` units over the run. The 95% interval is a bootstrap over blocks. The phase is measured in the first block, with that block's period. The scorer's target is the configured N times the end-to-end UTC/steady rate over the same span of `exchange_ts`, and its phase target uses the boundaries in that first block.
- **sawtooth:** sends are sorted and merged the same way (a send within 5 µs of the previous kept one is dropped). Otherwise unchanged.
- **pair:** pairs where either order was skipped or late are dropped. Otherwise unchanged: same batch = `exchange_ts` difference under half the measured gap; gaps of at least 50 µs; maximum likelihood with a background rate; permutation test.
- **pair, secondary analysis (pre-registered, but chosen on exploratory data):** the same with a 200 µs minimum gap. On the exploratory controls, with the late-pair rule applied, a 50 µs minimum still gave 6/6 false detections, and 200 µs gave 0/6. It also showed N̂ biased high by 2–8% at every minimum gap tried, so this variant is expected to fix false detections but not the bias. Both versions are reported.
- **Reporting:** for each estimator, hits (detected and N right) per N next to the false-detection count on the controls, with an exact 95% binomial interval for the false-detection rate.
- **Roles after the confirmatory sweep:** phase and sawtooth are the batching detectors for blind mode; pair is a secondary check reported only for N ≥ 500 µs and never decides a detection or an estimate.
- **More controls before blind mode:** `make batching-controls` runs 24 more batching-off conditions (seeds 501–524) with these rules unchanged; `reports/batching.md` section 8 pools them with the 6 confirmatory controls (30 in all).

- **Sweep.** `make batching-sweep`: `N ∈ {10, 20, 50, 100, 200, 500, 1000, 2000}` µs, 3 replicates each, plus 6 runs with batching off; each condition is an E0 run (20,000 trials) and a pairs run (20 gaps × 200 pairs). Seeds are the same for every `N`, and conditions run in a shuffled order. The confirmatory sweep uses seeds 401–406 (`--first-seed 401`) and the rules above. Results, including every miss and every false detection on the controls: `reports/batching.md`.

### Blind mode

1. `make blind SEED=<s>` draws a random configuration: each behavior on or off independently, parameters from set ranges, with the seed recorded. It writes the config to `blind/<s>/sealed.conf` and prints only its SHA-256.
2. The exchange starts with the sealed config. The full experiment suite runs. The analysis writes `estimates.json` with a detected or not-detected decision and an estimate and CI for each behavior, and prints its hash, which commits to the result before the reveal.
3. A separate scorer (`analysis/score_blind.py`, the only code allowed to open `sealed.conf` and the truth log) compares the two and reports, per behavior: correct detection, false positive or miss, whether the true parameter falls inside the reported CI, and the relative error.
4. This is repeated over several seeds, and **every result is reported, including misses**. A table of hits and misses is the deliverable, not a curated success story.

The parameter ranges for blind draws will be set after milestones 4 and 5 measure what this machine can detect. For example, the shortest batch interval or smallest delay slope that stands out from scheduler noise. Those detection floors will be reported as findings in their own right.

### Blind test of micro-batching (rules fixed before any blind code or run)

Amended once before any blind code was written (reconciliation failures, the 2,200 µs cutoff, the comparison with the confirmatory criterion, the pooled false-detection rate, and encryption of the whole sealed side); the amendments are marked *(amended)*.

Everything in this subsection was committed before the code that implements it and before any blind run. Nothing here may change after a blind run has started; if something has to change, the whole blind set is discarded and reported as discarded.

**Detection rule (frozen).** The estimators and all their constants are exactly those of the confirmatory rules above.
- An estimator *detects* only if its own test is significant **and** its N̂ ≤ 2,200 µs. An N̂ above 2,200 µs counts as no detection. *(amended: 2,200 µs = the largest drawn N, 2,000 µs, plus the 10% tolerance, so a true N near 2,000 µs is not penalised.)*
- **Batching is called only if phase and sawtooth both detect and their estimates agree within 10%:** |N̂_phase − N̂_sawtooth| ≤ 0.10 × min(N̂_phase, N̂_sawtooth).
- The reported N̂ is the phase estimate. (It is in `exchange_ts` µs; the UTC/steady drift is under 0.1% on this machine, far inside the 10% tolerance, so it is not converted.)
- pair (primary and 200 µs-gap versions) is computed and reported for every run, but never decides a detection or an estimate.

**Draws.**
- 40 runs, labelled B01–B40 in run order. Each run is one E0 run and one pairs run against a fresh exchange, as in the sweeps.
- A script draws a 256-bit secret seed from the operating system. From it, for each run independently: batching off with probability 0.25; otherwise N is drawn log-uniformly over [10, 2,000] µs and rounded to a whole µs (the config allows only whole µs). The number of off runs is therefore not fixed and is not known in advance.
- Only SHA-256(seed) is committed before the runs. The seed is revealed after scoring, so anyone can re-run the draw and check every N.
- Probe seeds are public and fixed: 601–640, one per run (the same seed for its E0 and pairs runs). They carry no information about N.

**Sealing.**
- Everything that reveals N goes into a sealed area: the drawn configs, the exchange's truth log (`truth/`), the exchange's own output and summary, and the reconciler's detailed output. Only the probe's files and a run's metadata with no config contents, config path or config hash go into the visible area, `blind/<set>/visible/B..`.
- The drawn configs are encrypted (AES-256, `openssl enc`) into `blind/<set>/sealed_configs.enc` with a random key kept outside the repository, in `~/.exlab/blind/<set>/` next to the seed. The rest of the sealed side (truth logs, exchange output, full run metadata, detailed reconciliation) is packed into one archive, `blind/<set>/sealed_runs.tar.gz.enc`, encrypted with the same key. *(amended: the archive is encrypted too, not only hashed: the full run metadata contains each config's SHA-256, and with only about 2,000 possible configs a hash would give N away.)* The plaintext sealed files are deleted. Before any analysis, a commit records SHA-256(seed) and the SHA-256 of both encrypted files.
- The blind analysis (`analysis/blind_estimate.py`) reads only `visible/` and refuses any path outside it. `analysis/score_blind.py` is the only code that decrypts or opens sealed files, and it refuses to run unless `blind/<set>/estimates.json` is committed in git, unmodified, at HEAD.
- Limitation, stated plainly: the key is on the same machine, so sealing stops the analysis code (and accidents) from seeing N, not a determined person. The public guarantee is the order of commits in git history: seed hash and sealed hashes → estimates → reveal (seed, key and scores), and the reveal can be checked against the committed hashes.
- Reconciliation still runs on every run, on the sealed side; only PASS or FAIL is visible. A run (its E0 or its pairs run) that fails reconciliation, or whose probe or exchange exits with an error, is not rerun. *(amended:)* In the primary results it counts as **incorrect**: for a batching run, as batching not called; for an off run, as a false detection. Rates that exclude failed runs are reported as secondary.

**Conditions.** AC power, Low Power Mode off, sleep prevented, clean working tree, binaries built from the committed code; the runner refuses to start otherwise. Nothing in the repository is edited while the blind runs are in progress.

**Sleep guard (added after the first blind set, before any code for it and before the second set).** The first set (`blind/20261216T035936Z_batching`) lost 8 of 40 runs because the lid was closed mid-set ("Clamshell Sleep"); the idle-sleep assertion does not prevent that. That set stays the record, unchanged. From the second set on:
- **The lid must be open.** The runner checks the lid state (macOS: `AppleClamshellState`; Linux: the ACPI lid state where present) at the start and before every run.
- **Sleep and wake are checked before and after every run** (each E0 run and each pairs run) by two independent tests: (a) any `Sleep`, `Wake` or `DarkWake` entry in the power-management log (`pmset -g log`) since the previous check, and (b) a clock gap: the wall clock (Linux: `CLOCK_BOOTTIME`) advancing more than 1 s further than the monotonic clock, which stops during sleep, between two checks. A closed lid at a check counts as an event too.
- **If any check finds an event, the runner stops the set at once.** What has been run is sealed as usual and the set goes through the same steps (manifest committed, estimates committed, then unsealed and scored), so the record is complete. The report is headed **ABORTED**, gives the reason and the time it was detected, and shows every completed run. A condition whose runs did not both finish is listed as incomplete and not estimated; the condition during or after which the event was found counts as failed. Rates are shown for the record only; an aborted set is not a blind result.
- **Aborted sets are never discarded, and are never rerun with the same seed.** A new attempt is a new set with a new seed.
- **Status (2026-12-16): the guard is unit-tested but not yet verified against a real sleep.** Its unit tests (`analysis/tests/test_blind.py`) cover power-log parsing on real log lines, the clock-gap test, the closed-lid test and a live check on this machine. One end-to-end attempt forced a sleep (`pmset sleepnow`) during a 2-run smoke set, but user activity woke the display within 2 s and the power log shows the machine never entered sleep; the guard correctly reported nothing, so the attempt shows no false alarm but not detection. That smoke set and its key were deleted.
- **A second blind set is optional future work.** None has been run; the first set (`blind/20261216T035936Z_batching`, `reports/blind_batching.md`) is the only blind record.

**Scoring (frozen).**
- A batching run is **correct** if batching was called and |N̂ − N| ≤ 0.10 × N. A batching-off run is **correct** if batching was not called.
- **Sensitivity:** batching runs where batching was called, over all batching runs; also reported is the stricter count of called **and** N within 10%.
- **Accuracy:** correct runs over all runs.
- **False detections:** off runs where batching was called, over all off runs.
- Every rate is given with an exact (Clopper-Pearson) 95% interval.
- **Per-run table:** for every run, truth (N or off), phase N̂ and p, sawtooth N̂ and p, pair N̂ (both versions), decision, relative error of N̂, and correct or not. Every run is reported, including misses and failures.
- **Secondary results (predeclared):**
  1. The same rates excluding runs that failed reconciliation.
  2. *(amended)* **Under the confirmatory sweep's criterion.** The 10% tolerance is *not* the criterion used to call N "right" in the confirmatory sweep. There, phase was right if its 95% interval covered the target (N × the UTC/steady rate over the span measured), and sawtooth if its 1 µs-grid estimate equalled N exactly; the phase intervals there were far narrower than 10% of N (for example ±0.0001 µs at N = 10 µs; `reports/batching.md` section 2). So the blind rule is stricter about detection (both estimators must detect and agree) but looser about N. As a secondary result, a batching run also counts as correct under the earlier criterion if batching was called, the phase interval covers the target and the sawtooth estimate equals N.
  3. *(amended)* **Pooled false-detection rate:** the blind decision rule applied to the 30 earlier controls (their estimates as cached in the archived sets `20261213T221436Z_batching` and `20261214T160927Z_batching_controls`), pooled with the blind off runs.
- With about 10 off runs, the blind false-detection interval will be wide. The 30 earlier controls (section 8 of `reports/batching.md`) stay the main evidence for the false-detection rate; the blind runs check that it holds when the analysis cannot know the truth.

**Commands.** `make blind-batching` draws, seals and runs (`analysis/blind_batching.py run`; it refuses to start without AC power, with Low Power Mode on, with the lid closed, or with a dirty tree, and runs the sleep guard between runs); then commit `blind/<set>/manifest.json` and `sealed_configs.enc`; `make blind-estimate` writes `estimates.json`, which is then committed; `make blind-score` checks the commits and hashes, unseals, re-draws from the seed, scores and writes `reports/blind_batching.md` (`analysis/report_blind_batching.py`). Unit tests: `analysis/tests/test_blind.py`.

## 10. Testing

| Level | What | How |
|---|---|---|
| Existing | 26 order book tests | Unchanged, `make test`, ASan + UBSan |
| Codec | Encode and decode every message. Golden byte vectors written by hand from PROTOCOL.md tables, so the code is checked against the spec and not only against itself. Decoding random and truncated bytes must reject cleanly | Unit + fuzz, under ASan + UBSan |
| SPSC ring | Wraparound, full and empty, two-thread stress with a checksum | Unit + stress, under ASan, TSan separately |
| `ExchangeCore` | Ack, fill and leaves-qty bookkeeping, ID mapping, sequence and session rejects, cancel on disconnect, market data levels. Fake clock and scripted input | Unit, deterministic |
| Policies | Batching windows and overrun, delay as a function of depth, throttle in both modes, every tie-break rule keeping per-session order | Unit with fake clock |
| Integration | Start `obexchange` on loopback. Scripted scenarios (logon rules, sequence and field rejects, a cross between sessions, FOK/IOC, modify, cancel on disconnect, logout), then a *lockstep* replay: a generated order flow is sent from three sessions one message at a time, waiting for all responses before the next, so the processing order is known and the same flow can be applied to a local `ob::OrderBook`. Every Ack, Reject, CancelAck and Fill must match it field by field. Also: sequence numbers have no gaps, timestamps never go backwards, every `match_id` has two fills and one market data trade, the feed has no gaps, the market data book equals the local book, and it is empty once all sessions disconnect. The script then stops the exchange with SIGINT and checks it wrote the truth log and printed nothing to stderr | `make integration` (ASan exchange), `make tsan` (TSan exchange) |
| Probe | Schedule is deterministic per seed, sorted, a cancel always follows its order, gaps pass a distribution check, the C++ draws are portable; the pairs schedule has every gap the set number of times, two different sessions per pair and both cancels after the second order; CSV writers have fixed columns and correct merge order | `make test` |
| Probe vs truth log | A short E0 run, and a short pairs run against a batching exchange, reconciled against the exchange's truth log: every message sent once, seen once at the gateway, answered once; sequence numbers and timestamps agree; times along the path are in causal order; no stalls; with batching, every message was dequeued inside its batch's window and processed after the boundary | `make integration-probe` |
| Batching | `Batcher` window rule with a fake clock (boundaries, membership by dequeue time, idle windows, a randomized check of the engine loop's pattern); the lockstep integration test against an exchange batching every 500 µs, also under TSan | `make test`, `make integration-batch`, `make tsan` |
| Analysis | Percentiles, bootstrap, trial joins and the periodicity scan on hand-built data with known answers. Batching estimators on synthetic data: `N` and a 15 ppm drift recovered, no detection without batching, the Gamma null not anti-conservative | `make pytest` |
| Thread safety | Ring stress test and the full integration run under ThreadSanitizer | `make tsan` |

Every new test target is also added to CI on `ubuntu-latest` and `macos-latest`.

## 11. Repository layout and commands (planned)

```
include/orderbook/, src/          existing engine (unchanged)
include/exchange/, src/exchange/  protocol, core, policies, runtime, ring
include/probe/, src/probe/,
apps/probe.cpp                    probe
apps/exchange.cpp                 exchange binary
tests/                            existing tests + test_exchange.cpp + test_probe.cpp + integration
configs/                          example configs, one per behavior
analysis/                         Python package, requirements.txt, score_blind.py
reports/                          generated reports (committed with their run metadata)
runs/, blind/                     run outputs (gitignored)
```

| Command | Does |
|---|---|
| `make test` | Existing tests plus exchange and probe unit tests, ASan + UBSan |
| `make integration` | Exchange plus integration client round-trip check |
| `make integration-probe` | Short E0 run (ASan exchange and probe) reconciled against the truth log |
| `make pyenv` / `make pytest` | Create `.venv` from `analysis/requirements.txt` / run the analysis unit tests |
| `make baseline-runs` | The five E0 runs (seeds 1–5) into `runs/<set>/` |
| `make batching-sweep` / `make report EXP=batching` | Milestone 4 sweep into `runs/<set>_batching/` / `reports/batching.md` |
| `python3 -m analysis.investigate_gateway --block main\|lpm-on\|probe-recv` | The gateway-latency investigation (baseline report §7) |
| `make report EXP=baseline INVSET=runs/<set>` | Adds the investigation as §7 of the baseline report |
| `make tsan` | Ring stress test and integration run under ThreadSanitizer |
| `make experiment EXP=<name> SEED=<s>` | Starts the exchange, runs the experiment, writes `runs/<set>/<run_id>/` |
| `make report EXP=baseline [RUNSET=runs/<set>]` | Generates `reports/baseline.md` from the newest set (or the one named) |
| `make blind SEED=<s>` | Blind trial end to end, scored at the end |

## 12. Known limitations (stated up front)

- **Loopback is not an exchange network.** Round trips of tens of microseconds through the kernel loopback path have none of the switch, NIC, cross-connect or kernel-bypass characteristics of a real venue. The project shows a *method* of inference, not measurements of any real exchange.
- **One machine, shared cores.** The exchange and probe compete for 4 performance cores, with no thread pinning on macOS. Scheduler preemption shows up as heavy tails (measured spin p99.9 of about 9 µs and a maximum of about 35 µs in the clock test).
- **1 µs `exchange_ts` on macOS** limits how finely batch phase and delay slope can be resolved from exchange timestamps. Linux runs will be reported separately where they differ.
- **No retransmission or recovery.** Market data gaps are detected by sequence number but not repaired. There is no retransmission request, no snapshot channel and no TCP session resume, and a reconnect starts a new session. Market data is unicast. Multicast is a stretch goal.
- **The hidden behaviors are my own design.** Real venues have different mechanisms, such as speed bumps, randomized delays and auction phases. The value of the project is the experimental and statistical method, which carries over to them.

## 13. Milestones

1. **DESIGN.md and PROTOCOL.md.** (This document.)
2. TCP gateway wrapping the engine: codec, `ExchangeCore`, runtime with rings and timestamps. Unit and integration tests.
3. Probe with E0 and logging.
4. Behavior (a) and its analysis report.
5. Behaviors (b), (c) and (d), one at a time, each with its analysis report.
6. Blind-mode evaluation and README results. *(Micro-batching: one blind set run and reported; a second set, with the sleep guard verified against a real sleep first, is optional future work.)*
7. Stretch: multicast feed and race reconstruction.
