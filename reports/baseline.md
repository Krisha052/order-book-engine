# E0 baseline: latency of an idle exchange

Every hidden behavior is off. One 1-lot buy order at a time is sent at random (Poisson) times and cancelled a fixed time later, so the exchange is almost always idle. This report is the reference for every later milestone: later analyses must *not* fire on this data.

## How this was produced

- Runs: `python3 -m analysis.run_experiment --exp baseline --seeds 1,2,3,4,5` (one fresh exchange per seed)
- Report: `make report EXP=baseline RUNSET=runs/20261210T205448Z_baseline`
- Example exchange command: `bin/obexchange --order-port 0 --md-port 0 --config configs/baseline.conf --truth-dir runs/20261210T205448Z_baseline/baseline_s1/truth --max-orders 200000`
- Example probe command: `bin/obprobe --experiment baseline --order-port 54763 --md-port 61700 --out runs/20261210T205448Z_baseline/baseline_s1 --run-id baseline_s1 --seed 1`
- Git commit: 3eb1093251ab8e3a3a9452ecf1c81828522e4891
- Machine: Apple M1, macOS-15.7.7-arm64-arm-64bit; compiler: Apple clang version 17.0.0 (clang-1700.0.13.5)
- Power: AC Power; Low Power Mode: off; sleep prevented during runs: yes
- Exchange config: `configs/baseline.conf` (SHA-256 `84c2048cc60dc864…`)
- Probe: 20000 trials per run, mean gap 2000.0 µs, cancel offset 200.0 µs, 4 sessions, first 500 trials excluded as warm-up
- Runs: 5 (seed 1, seed 2, seed 3, seed 4, seed 5), started 2026-12-10T20:54:48+00:00 to 2026-12-10T20:57:44+00:00

Times are in microseconds (µs). Percentiles are nearest-rank (each is an observed value). Round-trip times use only the probe's clock.

## 1. Reconciliation with the exchange's internal log

Each run's probe log is checked against the exchange's truth log (`analysis/reconcile.py`).

| Run | Checks passed | Failed checks |
|---|---|---|
| seed 1 | 16/16 | none |
| seed 2 | 16/16 | none |
| seed 3 | 16/16 | none |
| seed 4 | 16/16 | none |
| seed 5 | 16/16 | none |

## 2. Round-trip time

Send to Ack: from just before the NewOrder `send()` call to just after the `recv()` that returned the Ack. Send to CancelAck likewise for the cancel.

**Send → Ack (µs)**

| Run | n | p50 | p90 | p99 | p99.9 | max |
|---|---|---|---|---|---|---|
| seed 1 | 19500 | 98.21 | 191.54 | 3473.42 | 61341.92 | 86672.33 |
| seed 2 | 19500 | 87.29 | 124.58 | 531.17 | 3305.04 | 12185.62 |
| seed 3 | 19500 | 102.96 | 489.71 | 26680.67 | 92004.04 | 142379.79 |
| seed 4 | 19500 | 96.67 | 184.29 | 2798.83 | 8541.46 | 29382.33 |
| seed 5 | 19500 | 92.29 | 141.50 | 902.17 | 6015.92 | 14435.29 |
| **pooled** | 97500 | 95.00 | 174.79 | 4354.92 | 54568.58 | 142379.79 |

**Send → CancelAck (µs)**

| Run | n | p50 | p90 | p99 | p99.9 | max |
|---|---|---|---|---|---|---|
| seed 1 | 19500 | 91.71 | 158.83 | 3264.33 | 61339.17 | 86546.71 |
| seed 2 | 19500 | 84.62 | 119.00 | 466.67 | 3339.00 | 11986.42 |
| seed 3 | 19500 | 96.21 | 452.42 | 26559.67 | 92018.58 | 142199.88 |
| seed 4 | 19500 | 90.42 | 157.79 | 2804.33 | 8570.88 | 28824.29 |
| seed 5 | 19500 | 88.33 | 128.71 | 857.58 | 5898.88 | 14235.38 |
| **pooled** | 97500 | 90.08 | 150.08 | 4172.12 | 54451.04 | 142199.88 |

### Run-to-run variation

95% percentile-bootstrap confidence intervals within each run (2,000 resamples, fixed seed), compared with the spread between runs:

| Run | Ack p50 | 95% CI | Ack p99 | 95% CI |
|---|---|---|---|---|
| seed 1 | 98.21 | 97.75 – 98.83 | 3473.42 | 2921.29 – 4080.79 |
| seed 2 | 87.29 | 86.83 – 87.75 | 531.17 | 448.75 – 613.38 |
| seed 3 | 102.96 | 102.29 – 103.62 | 26680.67 | 22607.79 – 29235.75 |
| seed 4 | 96.67 | 96.12 – 97.25 | 2798.83 | 2391.21 – 3346.54 |
| seed 5 | 92.29 | 91.79 – 92.75 | 902.17 | 776.62 – 1049.58 |

- **p50**: runs range from 87.29 to 102.96 µs (spread 15.67 µs); median within-run CI width 1.08 µs. The intervals do **not** all overlap: runs differ by more than within-run sampling noise explains, so a single run's CI understates the real uncertainty. Later milestones must compare effects with the between-run spread, not only with a within-run CI.
- **p99**: runs range from 531.17 to 26680.67 µs (spread 26149.50 µs); median within-run CI width 955.33 µs. The intervals do **not** all overlap: runs differ by more than within-run sampling noise explains, so a single run's CI understates the real uncertainty. Later milestones must compare effects with the between-run spread, not only with a within-run CI.

![Round-trip tail per run](img/baseline_rtt_ccdf.png)

*Each line shows, for a round-trip time x, the fraction of orders slower than x. Lines that lie on top of each other mean the runs agree; the table above has the values.*

Received messages that shared a `recv()` with another message (their arrival times can't be separated): seed 1: 1781 of 40004; seed 2: 472 of 40004; seed 3: 3948 of 40004; seed 4: 1845 of 40004; seed 5: 688 of 40004.

## 3. Sender lateness

Actual send time minus planned send time, for every scheduled NewOrder and Cancel after warm-up. This is the probe's own timing error.

| Run | n | p50 | p90 | p99 | p99.9 | max | > 1 µs | > 10 µs |
|---|---|---|---|---|---|---|---|---|
| seed 1 | 39000 | 0.07 | 0.35 | 311.60 | 14156.48 | 46849.81 | 6.25% | 3.605% |
| seed 2 | 39000 | 0.07 | 0.13 | 5.43 | 731.43 | 2628.31 | 1.66% | 0.744% |
| seed 3 | 39000 | 0.08 | 5.78 | 9439.31 | 39281.94 | 47358.74 | 12.03% | 8.787% |
| seed 4 | 39000 | 0.07 | 0.28 | 225.45 | 4969.49 | 18219.94 | 5.36% | 3.156% |
| seed 5 | 39000 | 0.07 | 0.17 | 20.75 | 1458.26 | 5878.08 | 2.79% | 1.395% |

## 4. Where the time goes (truth-log check, not available in blind mode)

> **This section reads the exchange's internal truth log.** A real participant can't see it, and no hidden-behavior analysis or blind-mode run is allowed to use it. It is here only to explain the baseline. It works because the probe and the exchange read the same monotonic clock on one machine.

Send → Ack path, all 5 runs pooled (97500 orders, µs):

| Stage | p50 | p99 | p99.9 | mean |
|---|---|---|---|---|
| probe send -> gateway read | 32.62 | 1176.75 | 12661.42 | 112.31 |
| gateway -> engine start (inbound ring) | 0.17 | 165.38 | 25739.46 | 88.80 |
| matching | 0.54 | 79.75 | 2473.83 | 15.96 |
| engine -> gateway write (outbound ring, encode) | 16.00 | 500.29 | 5638.79 | 53.38 |
| gateway write -> probe read | 35.79 | 620.38 | 5377.88 | 81.66 |
| total | 95.00 | 4354.92 | 54568.58 | 352.11 |

The stages add up exactly to the round trip for 97500 of 97500 orders, and every stage is non-negative for 97500 of them. Means add up; percentiles of the parts don't add up to percentiles of the total.

The largest share of the mean round trip is **probe send -> gateway read** (32%). The two kernel loopback crossings together account for 55% of the mean; matching itself for 4.5%.

![Per-stage latency](img/baseline_stages.png)

## 5. Control for milestone 4: no periodicity in `exchange_ts`

The batching analysis will test whether Ack `exchange_ts` values (µs) bunch at a fixed phase modulo some period N. Here the same Rayleigh test is run for every integer N from 5 to 2000 µs (1996 tests) on data with batching **off**. With a Bonferroni correction at family-wise level 0.01, a period is flagged if Z > 12.20 (that is, p < α/m).

| Run | Acks | Largest Z | at N (µs) | Bonferroni p | Flagged |
|---|---|---|---|---|---|
| seed 1 | 19500 | 8.76 | 1838 | 0.312 | no |
| seed 2 | 19500 | 8.02 | 1702 | 0.655 | no |
| seed 3 | 19500 | 10.28 | 921 | 0.0686 | no |
| seed 4 | 19500 | 6.64 | 1359 | 1 | no |
| seed 5 | 19500 | 7.28 | 892 | 1 | no |

![Periodicity scan](img/baseline_periodicity.png)

No run shows a significant period: the test stays quiet on the control, as it must before it can be trusted on batched data.

## 6. Clock mapping

The probe samples (steady, UTC, steady) every 100 ms. Offset = UTC − steady midpoint. A real participant could not read the exchange's clock, but on one host both processes read the same system clocks; this checks how stable the mapping is.

| Run | Samples | Span (s) | Offset change first→last (µs) | Drift (ppm) | Offset range (µs) | Widest sample bracket (ns) |
|---|---|---|---|---|---|---|
| seed 1 | 405 | 40.4 | -606.85 | -15.0 | 606.85 | 625 |
| seed 2 | 399 | 39.8 | -598.35 | -15.1 | 598.38 | 3042 |
| seed 3 | 399 | 39.8 | -597.35 | -15.0 | 597.38 | 708 |
| seed 4 | 400 | 40.0 | -601.06 | -15.1 | 601.06 | 10167 |
| seed 5 | 405 | 40.5 | -607.40 | -15.0 | 607.40 | 541 |

UTC (`exchange_ts`) runs at a rate that differs from the steady clock by up to 15.1 ppm (least-squares slope). That is consistent with the OS slewing UTC (for example NTP), but the cause is not measured here. Over a 2,000 µs period that is 30 ns, below the 1 µs `exchange_ts` resolution, so it can't fake or hide a batch period. Differences of `exchange_ts` over seconds carry this error, though.

## 7. Investigation: why does the message take ~33 µs to reach the gateway?

The baseline's largest single stage is probe `send()` → exchange read (median 32.62 µs in §4), far more than a loopback copy should take. This was a time-boxed investigation: four hypotheses, each tested by changing **one thing** from the default setup. The default setup was not changed.

**Design.** Conditions control, H1, H2 and H3 were run in 5 rounds; within a round all four use the same seed (the same schedule) and their order rotates each round. Each run is 5,000 trials (first 250 excluded) against a fresh exchange, on AC power. H4 needs Low Power Mode switched by hand, so it ran afterwards as its own block of 5 runs with the same seeds; it is compared with the control runs, but time-of-run is confounded with the setting.

- Command: `python3 -m analysis.investigate_gateway --block main` (then `--block lpm-on --set …` for H4)
- Code: branch `investigate/gateway-latency`, commit a264744 (dirty). The variant flags exist only on that branch. "dirty" means two Python files were uncommitted when the runs were made (the investigation driver, and the `command` field in `run_experiment.py`); the C++ binaries were built from the commit's sources.
- All 25 runs reconciled against the truth log: yes. Low Power Mode recorded as: control = off, lpm-on = on, poll-cached = off, sender-sleep = off, spin-recv = off

**Decision rule** (fixed when this section was written, after a first look at the medians): a change *reduces* a metric if it is lower than the control in all 5 paired rounds. Under no effect that has probability 1/32 ≈ 0.03 (one-sided sign test).

| Hypothesis | What changed |
|---|---|
| H1: rebuilding the poll list every loop costs time | exchange `--io-mode poll-cached`: the `pollfd` list is kept and rebuilt only when a connection opens, closes or changes state |
| H2: the `poll()` call itself is the cost | exchange `--io-mode spin`: no `poll()`; the loop calls `recv(MSG_DONTWAIT)` on each open connection (new connections and subscriptions are checked every 1,024 passes) |
| H3: four spinning threads on four performance cores compete | probe `--sender-wait sleep`: the sender sleeps until 300 µs before each send, so three threads spin instead of four most of the time |
| H4: macOS Low Power Mode slows everything | control configuration with Low Power Mode switched **on** (a separate block, not interleaved) |

Median across runs (min–max across runs). µs. The stage columns use the truth log, so the same caveat as §4 applies.

| Condition | Runs | I/O loop pass (mean) | send → gateway read p50 | engine → gateway write p50 | gateway write → probe read p50 | Ack RTT p50 | Ack RTT p99 | Sender lateness p99 |
|---|---|---|---|---|---|---|---|---|
| control | 5 | 15.71 (13.15–19.02) | 33.62 (29.67–40.17) | 15.50 (15.50–17.67) | 37.42 (32.67–43.67) | 97.96 (87.21–112.25) | 5476 (212–125079) | 528 (1–20940) |
| poll-cached | 5 | 15.71 (13.13–22.11) | 34.04 (29.58–48.00) | 15.79 (15.38–19.67) | 36.71 (32.62–53.46) | 97.25 (86.38–134.25) | 1975 (178–115668) | 145 (0–35440) |
| spin-recv | 5 | 1.33 (1.32–1.67) | 19.04 (17.33–23.33) | 1.04 (0.88–1.29) | 32.08 (26.71–41.71) | 54.08 (45.75–73.21) | 11834 (684–31791) | 3458 (3–11530) |
| sender-sleep | 5 | 12.12 (11.53–19.50) | 34.08 (31.42–49.62) | 15.00 (14.67–18.62) | 38.25 (34.46–53.38) | 99.67 (91.58–137.17) | 590 (214–72099) | 1407 (1259–23905) |
| lpm-on | 5 | 26.45 (21.56–33.09) | 45.96 (41.92–61.38) | 19.12 (18.42–21.92) | 51.96 (46.75–70.25) | 130.62 (118.25–169.38) | 55741 (1725–540595) | 30486 (35–244482) |

Paired comparison with the control (same seed): in how many of the rounds the condition was lower, and the median of the paired differences (condition − control, µs).

| Condition | send → gateway read p50 | Ack RTT p50 | Ack RTT p99 |
|---|---|---|---|
| poll-cached | 2/5 lower, median +0.17 | 3/5 lower, median -1.46 | 3/5 lower, median -933.25 |
| spin-recv | 5/5 lower, median -15.79 | 5/5 lower, median -39.04 | 3/5 lower, median -426.38 |
| sender-sleep | 0/5 lower, median +1.08 | 0/5 lower, median +3.12 | 3/5 lower, median -896.79 |
| lpm-on | 0/5 lower, median +15.63 | 0/5 lower, median +39.62 | 2/5 lower, median +54629.92 |

**Findings.**

- **H1** (poll-cached): not supported: lower in only 2 of 5 rounds (median paired change +0.17 µs). Mean I/O loop pass 15.71 µs vs 15.71 µs in the control.
- **H2** (spin-recv): supported: send → gateway read is lower in every round (median paired change -15.79 µs). Mean I/O loop pass 1.33 µs vs 15.71 µs in the control.
- **H3** (sender-sleep): not supported: send → gateway read is higher in every round (median paired change +1.08 µs). Mean I/O loop pass 12.12 µs vs 15.71 µs in the control.
- **H4** (lpm-on): supported: with Low Power Mode on, send → gateway read is higher in 5 of 5 rounds (median paired change +15.63 µs) (block design, so time of run is confounded with the setting). Mean I/O loop pass 26.45 µs vs 15.71 µs in the control.
- **Tail:** no change reduces Ack RTT p99 by the rule above (H2: lower in 3 of 5 rounds). Within one condition, p99 still ranges over two orders of magnitude between runs; the tail is set by something none of these changes touch, plausibly preemption of the spinning threads (the sender-lateness tails are of the same size), but that was not tested.
- **Interpretation of H2.** Removing `poll()` cuts the mean I/O loop pass from 15.71 to 1.33 µs, so the `poll()` call is most of a pass (inferred from the difference between the two modes; a single `poll()` call was not timed). Send → gateway read fell by 15.79 µs, about one whole control pass rather than half of one. That is consistent with a message that arrives during a `poll()` call not being reported until the next call, but this was not tested directly. The engine → gateway write stage shrinks too, because a reply waits for the I/O thread to come round to drain and flush it. The probe's receiver uses the same `poll(0)` loop, which may explain much of the gateway write → probe read stage; that was not tested.

![Investigation results](img/baseline_investigation.png)

*One dot per run; the bar is the median across runs. The left panel shows the stage the hypotheses target, the right panel the tail. The tables above have the values.*

## Notes and limits

- Loopback on one machine: the probe and the exchange share 4 performance cores with 4 spinning threads, and macOS can't pin threads. The tails above include that scheduling noise.
- `exchange_ts` has 1 µs resolution on macOS; the round trips here don't depend on it.
- The first warm-up trials of each run are excluded from every statistic but kept in the logs.
