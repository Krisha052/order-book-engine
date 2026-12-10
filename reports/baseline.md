# E0 baseline: latency of an idle exchange

Every hidden behavior is off. One 1-lot buy order at a time is sent at random (Poisson) times and cancelled a fixed time later, so the exchange is almost always idle. This report is the reference for every later milestone: later analyses must *not* fire on this data.

## How this was produced

- Runs: `python3 -m analysis.run_experiment --exp baseline --seeds 1,2,3,4,5` (one fresh exchange per seed)
- Report: `make report EXP=baseline RUNSET=runs/20261210T213426Z_baseline`
- Example exchange command: `bin/obexchange --order-port 0 --md-port 0 --config configs/baseline.conf --truth-dir runs/20261210T213426Z_baseline/baseline_s1/truth --max-orders 200000`
- Example probe command: `bin/obprobe --experiment baseline --order-port 55177 --md-port 63512 --out runs/20261210T213426Z_baseline/baseline_s1 --run-id baseline_s1 --seed 1`
- Git commit: 1975d21045e4e6fb91e28e57635e287b7d940c63
- Machine: Apple M1, macOS-15.7.7-arm64-arm-64bit; compiler: Apple clang version 17.0.0 (clang-1700.0.13.5)
- Power: AC Power; Low Power Mode: off; sleep prevented during runs: yes
- Exchange config: `configs/baseline.conf` (SHA-256 `84c2048cc60dc864…`)
- Probe: 20000 trials per run, mean gap 2000.0 µs, cancel offset 200.0 µs, 4 sessions, first 500 trials excluded as warm-up
- Runs: 5 (seed 1, seed 2, seed 3, seed 4, seed 5), started 2026-12-10T21:34:26+00:00 to 2026-12-10T21:37:25+00:00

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
| seed 1 | 19500 | 55.92 | 144.62 | 3437.96 | 19296.21 | 49964.67 |
| seed 2 | 19500 | 53.33 | 249.38 | 36817.12 | 155026.92 | 235333.33 |
| seed 3 | 19500 | 53.71 | 120.42 | 2202.67 | 19564.25 | 38214.42 |
| seed 4 | 19500 | 68.67 | 1653.08 | 41540.58 | 87681.08 | 99858.17 |
| seed 5 | 19500 | 56.00 | 1274.83 | 6532.50 | 22547.42 | 57984.67 |
| **pooled** | 97500 | 56.71 | 336.54 | 11528.75 | 83819.46 | 235333.33 |

**Send → CancelAck (µs)**

| Run | n | p50 | p90 | p99 | p99.9 | max |
|---|---|---|---|---|---|---|
| seed 1 | 19500 | 46.71 | 102.88 | 3416.46 | 19105.21 | 50078.79 |
| seed 2 | 19500 | 47.33 | 198.75 | 34624.29 | 155025.54 | 235275.88 |
| seed 3 | 19500 | 46.96 | 87.96 | 2243.83 | 20761.88 | 38218.17 |
| seed 4 | 19500 | 51.38 | 1626.00 | 41674.17 | 87687.62 | 99835.67 |
| seed 5 | 19500 | 47.50 | 1329.71 | 6610.12 | 22545.08 | 44107.79 |
| **pooled** | 97500 | 47.79 | 296.08 | 11519.12 | 83728.96 | 235275.88 |

### Run-to-run variation

95% percentile-bootstrap confidence intervals within each run (2,000 resamples, fixed seed), compared with the spread between runs:

| Run | Ack p50 | 95% CI | Ack p99 | 95% CI |
|---|---|---|---|---|
| seed 1 | 55.92 | 55.50 – 56.25 | 3437.96 | 3027.12 – 3824.46 |
| seed 2 | 53.33 | 53.04 – 53.67 | 36817.12 | 23029.92 – 48390.54 |
| seed 3 | 53.71 | 53.29 – 54.04 | 2202.67 | 1715.62 – 2578.96 |
| seed 4 | 68.67 | 67.96 – 69.62 | 41540.58 | 40101.67 – 44169.42 |
| seed 5 | 56.00 | 55.67 – 56.29 | 6532.50 | 6246.88 – 6886.29 |

- **p50**: runs range from 53.33 to 68.67 µs (spread 15.33 µs); median within-run CI width 0.75 µs. The intervals do **not** all overlap: runs differ by more than within-run sampling noise explains, so a single run's CI understates the real uncertainty. Later milestones must compare effects with the between-run spread, not only with a within-run CI.
- **p99**: runs range from 2202.67 to 41540.58 µs (spread 39337.92 µs); median within-run CI width 863.33 µs. The intervals do **not** all overlap: runs differ by more than within-run sampling noise explains, so a single run's CI understates the real uncertainty. Later milestones must compare effects with the between-run spread, not only with a within-run CI.

![Round-trip tail per run](img/baseline_rtt_ccdf.png)

*Each line shows, for a round-trip time x, the fraction of orders slower than x. Lines that lie on top of each other mean the runs agree; the table above has the values.*

Received messages that shared a `recv()` with another message (their arrival times can't be separated): seed 1: 2337 of 40004; seed 2: 3541 of 40004; seed 3: 1698 of 40004; seed 4: 7248 of 40004; seed 5: 5947 of 40004.

## 3. Sender lateness

Actual send time minus planned send time, for every scheduled NewOrder and Cancel after warm-up. This is the probe's own timing error.

| Run | n | p50 | p90 | p99 | p99.9 | max | > 1 µs | > 10 µs |
|---|---|---|---|---|---|---|---|---|
| seed 1 | 39000 | 0.11 | 0.28 | 350.30 | 18790.58 | 42869.21 | 5.76% | 3.821% |
| seed 2 | 39000 | 0.11 | 0.59 | 4058.65 | 45282.92 | 83106.18 | 9.05% | 6.854% |
| seed 3 | 39000 | 0.11 | 0.29 | 378.60 | 12590.57 | 37270.97 | 5.06% | 3.251% |
| seed 4 | 39000 | 0.11 | 28.14 | 12754.33 | 57850.58 | 97584.03 | 14.13% | 11.631% |
| seed 5 | 39000 | 0.10 | 0.19 | 1370.82 | 13123.75 | 34502.83 | 3.96% | 2.915% |

## 4. Where the time goes (truth-log check, not available in blind mode)

> **This section reads the exchange's internal truth log.** A real participant can't see it, and no hidden-behavior analysis or blind-mode run is allowed to use it. It is here only to explain the baseline. It works because the probe and the exchange read the same monotonic clock on one machine.

Send → Ack path, all 5 runs pooled (97500 orders, µs):

| Stage | p50 | p99 | p99.9 | mean |
|---|---|---|---|---|
| probe send -> gateway read | 19.17 | 1267.83 | 16393.21 | 107.27 |
| gateway -> engine start (inbound ring) | 0.12 | 4418.25 | 49772.04 | 293.47 |
| matching | 0.62 | 191.42 | 5455.08 | 28.72 |
| engine -> gateway write (outbound ring, encode) | 1.04 | 283.29 | 8910.58 | 33.55 |
| gateway write -> probe read | 33.29 | 4540.62 | 19863.50 | 239.51 |
| total | 56.71 | 11528.75 | 83819.46 | 702.52 |

The stages add up exactly to the round trip for 97500 of 97500 orders, and every stage is non-negative for 97500 of them. Means add up; percentiles of the parts don't add up to percentiles of the total.

The largest share of the mean round trip is **gateway -> engine start (inbound ring)** (42%). The two kernel loopback crossings together account for 49% of the mean; matching itself for 4.1%.

![Per-stage latency](img/baseline_stages.png)

## 5. Control for milestone 4: no periodicity in `exchange_ts`

The batching analysis will test whether Ack `exchange_ts` values (µs) bunch at a fixed phase modulo some period N. Here the same Rayleigh test is run for every integer N from 5 to 2000 µs (1996 tests) on data with batching **off**. With a Bonferroni correction at family-wise level 0.01, a period is flagged if Z > 12.20 (that is, p < α/m).

| Run | Acks | Largest Z | at N (µs) | Bonferroni p | Flagged |
|---|---|---|---|---|---|
| seed 1 | 19500 | 7.00 | 818 | 1 | no |
| seed 2 | 19500 | 8.24 | 1735 | 0.526 | no |
| seed 3 | 19500 | 12.47 | 8 | 0.00764 | **yes** |
| seed 4 | 19500 | 12.06 | 1122 | 0.0115 | no |
| seed 5 | 19500 | 7.01 | 183 | 1 | no |

![Periodicity scan](img/baseline_periodicity.png)

**1 run(s) show a significant period with batching off.** The test is not yet a valid detector: something other than batching (clock quantization, scheduler periodicity) produces phase structure, and milestone 4 must explain it before using this test.

## 6. Clock mapping

The probe samples (steady, UTC, steady) every 100 ms. Offset = UTC − steady midpoint. A real participant could not read the exchange's clock, but on one host both processes read the same system clocks; this checks how stable the mapping is.

| Run | Samples | Span (s) | Offset change first→last (µs) | Drift (ppm) | Offset range (µs) | Widest sample bracket (ns) |
|---|---|---|---|---|---|---|
| seed 1 | 405 | 40.4 | -434.38 | -10.8 | 434.42 | 7833 |
| seed 2 | 399 | 39.8 | -428.25 | -10.7 | 428.25 | 1834 |
| seed 3 | 399 | 39.8 | -428.65 | -10.8 | 428.65 | 458 |
| seed 4 | 400 | 40.0 | -430.27 | -10.7 | 430.27 | 667 |
| seed 5 | 405 | 40.5 | -435.60 | -10.8 | 435.60 | 542 |

UTC (`exchange_ts`) runs at a rate that differs from the steady clock by up to 10.8 ppm (least-squares slope). That is consistent with the OS slewing UTC (for example NTP), but the cause is not measured here. Over a 2,000 µs period that is 22 ns, below the 1 µs `exchange_ts` resolution, so it can't fake or hide a batch period. Differences of `exchange_ts` over seconds carry this error, though.

## 7. Investigation: why does the message take ~33 µs to reach the gateway?

In the original setup (exchange I/O loop on `poll()`), the largest single stage was probe `send()` → exchange read: median 33.62 µs across this investigation's control runs, far more than a loopback copy should take. This was a time-boxed investigation: four hypotheses, each tested by changing **one thing** from that setup, then one follow-up (H5).

**Outcome.** H2 was adopted: the exchange's default is now `--io-mode spin`, and `poll` and `poll-cached` remain as options. H5 was not adopted (see below): the probe's receiver stays on `poll`, with `--recv-mode spin` as an option. Sections 1–6 above were measured after this change.

**Design.** Conditions control, H1, H2 and H3 were run in 5 rounds; within a round all four use the same seed (the same schedule) and their order rotates each round. Each run is 5,000 trials (first 250 excluded) against a fresh exchange, on AC power. H4 needs Low Power Mode switched by hand, so it ran afterwards as its own block of 5 runs with the same seeds; it is compared with the control runs, but time-of-run is confounded with the setting.

- Command: `python3 -m analysis.investigate_gateway --block main` (then `--block lpm-on --set …` for H4)
- Code: branch `investigate/gateway-latency`, commit a264744 (dirty), e591346 (dirty). That branch is merged into `main`. "dirty" means two Python files were uncommitted when the runs were made (the investigation driver, and the `command` field in `run_experiment.py`; for H5 also the new `--recv-mode` flag and spin default, built but not yet committed). The binaries were built from those working-tree sources, which match what was later committed.
- All 35 runs reconciled against the truth log: yes. Low Power Mode recorded as: control = off, lpm-on = on, poll-cached = off, recv-poll = off, recv-spin = off, sender-sleep = off, spin-recv = off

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
- **H5 (follow-up): the probe's receiver pays the same `poll()` cost.** Run after H2, as its own block of 5 paired rounds (same seeds, order alternating), with the exchange on `--io-mode spin` in both conditions; only the probe changed (`--recv-mode poll` vs `spin`). The target stage is gateway write → probe read.

  | Seed | gateway write → probe read p50: poll / spin | send → gateway read p50: poll / spin | Ack RTT p50: poll / spin | exchange I/O loop pass: poll / spin |
  |---|---|---|---|---|
  | 101 | 46.00 / 54.58 | 26.08 / 41.04 | 84.92 / 146.67 | 1.28 / 2.39 |
  | 102 | 35.88 / 40.21 | 19.67 / 33.04 | 60.67 / 90.42 | 1.37 / 2.15 |
  | 103 | 38.29 / 26.08 | 21.08 / 23.33 | 67.92 / 57.12 | 1.84 / 1.75 |
  | 104 | 43.96 / 32.17 | 24.75 / 28.58 | 81.38 / 71.71 | 1.60 / 2.05 |
  | 105 | 46.92 / 29.71 | 26.58 / 26.71 | 86.33 / 65.29 | 1.69 / 1.80 |

  Result: **not supported**. The target stage is lower in 3 of 5 rounds (median paired change -11.79 µs), send → gateway read is higher in 5 of 5 (median +3.83 µs), and Ack RTT p99 is lower in 3 of 5. The exchange's own loop pass was slower with the spinning receiver in 4 of 5 rounds, including 2 of the 2 where the target stage got worse; competition for CPU from the receiver's extra `recv()` calls would fit that, but it was not tested.

- **Tail:** no change reduces Ack RTT p99 by the rule above (H2: lower in 3 of 5 rounds). Within one condition, p99 still ranges over two orders of magnitude between runs; the tail is set by something none of these changes touch, plausibly preemption of the spinning threads (the sender-lateness tails are of the same size), but that was not tested.
- **Interpretation of H2.** Removing `poll()` cuts the mean I/O loop pass from 15.71 to 1.33 µs, so the `poll()` call is most of a pass (inferred from the difference between the two modes; a single `poll()` call was not timed). Send → gateway read fell by 15.79 µs, about one whole control pass rather than half of one. That is consistent with a message that arrives during a `poll()` call not being reported until the next call, but this was not tested directly. The engine → gateway write stage shrinks too, because a reply waits for the I/O thread to come round to drain and flush it. The probe's receiver uses the same `poll(0)` loop, which may explain much of the gateway write → probe read stage; that was not tested.

![Investigation results](img/baseline_investigation.png)

*One dot per run; the bar is the median across runs. The left panel shows the stage the hypotheses target, the right panel the tail. The tables above have the values.*

## Notes and limits

- Loopback on one machine: the probe and the exchange share 4 performance cores with 4 spinning threads, and macOS can't pin threads. The tails above include that scheduling noise.
- `exchange_ts` has 1 µs resolution on macOS; the round trips here don't depend on it.
- The first warm-up trials of each run are excluded from every statistic but kept in the logs.
