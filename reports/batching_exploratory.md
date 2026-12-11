# Milestone 4, exploratory sweep: micro-batching (behavior (a))

> Superseded by the confirmatory sweep in `batching.md`. Kept as the record of the first sweep, whose false detections led to the confirmatory rules in DESIGN.md section 9. Its raw runs are archived as `runs/archive/20261210T222207Z_batching.tar.gz` (not in git).

Can a participant who sees only its own messages tell that the exchange processes orders in micro-batches, and measure the batch interval N? Three estimators, each using only the probe's logs, were run against exchanges batching at eight intervals and against exchanges with batching off. Scoring against the exchange's config and truth log is done by separate code (`analysis/score_batching.py`). Methods: DESIGN.md section 9.

## Setup and provenance

- Runs: `python3 -m analysis.batching_sweep` → `runs/20261210T222207Z_batching/`
- Report: `make report EXP=batching RUNSET=runs/20261210T222207Z_batching CTRLSET=runs/20261210T213426Z_baseline`
- Code: commit `e1f8439`, commit `e1f8439` (dirty)
- Machine: Apple M1, macOS-15.7.7-arm64-arm-64bit; power: AC Power; Low Power Mode: off; sleep prevented: true
- 30 conditions, 60 runs, 2026-12-10T22:22:09+00:00 to 2026-12-10T22:57:10+00:00 UTC, in a shuffled order. Each condition is one E0 run (20,000 trials, first 500 excluded) and one pairs run (20 gaps from 1 µs to 4 ms × 200 pairs, first 50 pairs excluded), each against a fresh exchange. Replicate r uses the same seed for every N.
- Every run reconciled against the truth log, including the check that each message was dequeued inside its batch's window and processed after its boundary: yes.

## 1. Summary

Per configured N: in how many replicates each estimator detected batching, and how often its estimate of N was right. *Right* means: **phase**, the 95% interval covers the true window length in `exchange_ts` units (N times the UTC/steady clock rate over the run); **sawtooth**, the 1 µs grid estimate equals N; **pair**, the 95% interval covers N. For the controls the columns count false detections.

| N (µs) | Runs | phase (exchange_ts) | sawtooth (round trip) | pair (same batch) |
|---|---|---|---|---|
| 10 | 3 | 3/3 detected, 3 right | 3/3 detected, 3 right | 3/3 detected, 0 right |
| 20 | 3 | 3/3 detected, 3 right | 3/3 detected, 3 right | 3/3 detected, 0 right |
| 50 | 3 | 3/3 detected, 3 right | 3/3 detected, 3 right | 3/3 detected, 0 right |
| 100 | 3 | 3/3 detected, 2 right | 3/3 detected, 3 right | 3/3 detected, 0 right |
| 200 | 3 | 3/3 detected, 3 right | 3/3 detected, 3 right | 3/3 detected, 0 right |
| 500 | 3 | 3/3 detected, 3 right | 3/3 detected, 3 right | 3/3 detected, 0 right |
| 1000 | 3 | 3/3 detected, 3 right | 3/3 detected, 3 right | 3/3 detected, 3 right |
| 2000 | 3 | 3/3 detected, 3 right | 3/3 detected, 3 right | 3/3 detected, 3 right |
| off (control) | 6 | 4 false detections | 3 false detections | 4 false detections |

Extra controls: the 5 E0 runs of the baseline report (`runs/20261210T213426Z_baseline`, batching off, made before this milestone's code). False detections: phase 2, sawtooth 4 (the pair estimator needs a pairs run).

**Detection floor** (smallest N from which every replicate at that N and every larger N is detected and right):

- phase (exchange_ts): 200 µs (failures at: 100 µs)
- sawtooth (round trip): 10 µs
- pair (same batch): 1000 µs (failures at: 10, 20, 50, 100, 200, 500 µs)

## 2. Every run

### phase: clustering of `exchange_ts`

N̂ and its interval are in `exchange_ts` (UTC) µs; the target is N × (UTC/steady rate). The drift columns compare the estimator's clock drift with the one measured from the truth log.

| Condition | Detected | N̂ | 95% CI | Target | Covers | Drift ppm est / true | p (or min p) |
|---|---|---|---|---|---|---|---|
| N10_r1 | yes | 10.00003 | [10.00002, 10.00004] | 10.00003 | yes | 3.19 / 3.43 | 0 |
| N10_r2 | yes | 10.00007 | [10.00006, 10.00008] | 10.00007 | yes | 6.76 / 6.87 | 0 |
| N10_r3 | yes | 9.99992 | [9.99991, 9.99993] | 9.99992 | yes | -7.70 / -7.80 | 0 |
| N20_r1 | yes | 20.00007 | [20.00006, 20.00008] | 20.00007 | yes | 3.45 / 3.44 | 0 |
| N20_r2 | yes | 19.99985 | [19.99983, 19.99986] | 19.99984 | yes | -7.70 / -7.80 | 0 |
| N20_r3 | yes | 19.99984 | [19.99983, 19.99985] | 19.99984 | yes | -7.89 / -7.80 | 0 |
| N50_r1 | yes | 49.99961 | [49.99960, 49.99963] | 49.99961 | yes | -7.75 / -7.80 | 0 |
| N50_r2 | yes | 50.00017 | [50.00015, 50.00019] | 50.00017 | yes | 3.42 / 3.44 | 0 |
| N50_r3 | yes | 49.99961 | [49.99959, 49.99963] | 49.99961 | yes | -7.79 / -7.80 | 0 |
| N100_r1 | yes | 100.00034 | [100.00029, 100.00039] | 100.00035 | yes | 3.42 / 3.47 | 0 |
| N100_r2 | yes | 100.00034 | [100.00032, 100.00037] | 100.00034 | yes | 3.43 / 3.44 | 0 |
| N100_r3 | yes | 100.01486 | [100.01377, 100.01604] | 100.03287 | **no** | 148.57 / 328.73 | 0 |
| N200_r1 | yes | 199.99843 | [199.99829, 199.99857] | 199.99844 | yes | -7.86 / -7.80 | 0 |
| N200_r2 | yes | 200.00068 | [200.00059, 200.00077] | 200.00069 | yes | 3.41 / 3.43 | 0 |
| N200_r3 | yes | 200.00070 | [200.00052, 200.00090] | 200.00070 | yes | 3.50 / 3.50 | 0 |
| N500_r1 | yes | 500.00152 | [500.00100, 500.00195] | 500.00172 | yes | 3.05 / 3.43 | 0 |
| N500_r2 | yes | 500.00165 | [500.00143, 500.00184] | 500.00172 | yes | 3.31 / 3.43 | 0 |
| N500_r3 | yes | 500.00170 | [500.00156, 500.00183] | 500.00172 | yes | 3.40 / 3.44 | 0 |
| N1000_r1 | yes | 1000.00309 | [1000.00060, 1000.00582] | 1000.00344 | yes | 3.09 / 3.44 | 0 |
| N1000_r2 | yes | 1000.00323 | [1000.00090, 1000.00532] | 1000.00344 | yes | 3.23 / 3.44 | 0 |
| N1000_r3 | yes | 1000.00334 | [1000.00142, 1000.00537] | 1000.00344 | yes | 3.34 / 3.44 | 0 |
| N2000_r1 | yes | 1999.98351 | [1999.97019, 1999.99636] | 1999.98436 | yes | -507.99 / -7.82 | 0 |
| N2000_r2 | yes | 2000.00775 | [2000.00105, 2000.01529] | 2000.00687 | yes | -495.88 / 3.44 | 0 |
| N2000_r3 | yes | 1999.98649 | [1999.97747, 1999.99576] | 1999.98440 | yes | -506.50 / -7.80 | 0 |
| off_r1 | no |  |  |  |  |  | 2.7e-05 |
| off_r2 | no |  |  |  |  |  | 6.5e-05 |
| off_r3 | yes | 4986.88595 | [4985.20612, 4990.86913] | – (off) |  | 378.33 / – | 3.9e-07 |
| off_r4 | yes | 5002.16482 | [4996.33844, 5008.43565] | – (off) |  | 432.96 / – | 4.3e-07 |
| off_r5 | yes | 4782.52562 | [4780.72277, 4802.69879] | – (off) |  | -1977.12 / – | 1e-07 |
| off_r6 | yes | 4022.59735 | [4014.33461, 4029.59472] | – (off) |  | 148.52 / – | 9.1e-07 |

### sawtooth: round trip against send phase

N̂ on a 1 µs grid. Slope: median round trip against modelled wait to the next boundary (1 = the round trip rises one-for-one with the wait). Phase offset: true boundary phase minus the estimated one, on the probe's clock; it estimates the time from `send()` to the engine taking the message, and wraps when that exceeds N.

| Condition | Detected | N̂ (µs) | Slope [95% CI] | Phase offset (µs) | p (or min p) |
|---|---|---|---|---|---|
| N10_r1 | yes | 10 | 0.428 [0.357, 0.500] | -2.9 | 6.9e-87 |
| N10_r2 | yes | 10 | 0.467 [0.399, 0.551] | -2.9 | 1.5e-114 |
| N10_r3 | yes | 10 | 0.109 [-0.031, 0.271] | -3.0 | 1e-26 |
| N20_r1 | yes | 20 | 0.380 [0.259, 0.483] | -2.6 | 4.1e-91 |
| N20_r2 | yes | 20 | 0.615 [0.494, 0.706] | -2.5 | 1.6e-147 |
| N20_r3 | yes | 20 | 0.832 [0.789, 0.895] | -2.6 | 1.4e-271 |
| N50_r1 | yes | 50 | 0.983 [0.955, 0.999] | 18.0 | 0 |
| N50_r2 | yes | 50 | 0.992 [0.975, 1.006] | 17.5 | 0 |
| N50_r3 | yes | 50 | 0.462 [0.358, 0.572] | 17.5 | 3.8e-237 |
| N100_r1 | yes | 100 | 0.988 [0.971, 1.000] | 18.6 | 0 |
| N100_r2 | yes | 100 | 0.991 [0.981, 1.001] | 17.8 | 0 |
| N100_r3 | yes | 100 | 1.005 [0.996, 1.012] | 17.4 | 0 |
| N200_r1 | yes | 200 | 0.983 [0.970, 0.991] | 19.5 | 0 |
| N200_r2 | yes | 200 | 0.999 [0.994, 1.004] | 18.1 | 0 |
| N200_r3 | yes | 200 | 0.744 [0.726, 0.977] | 18.9 | 0 |
| N500_r1 | yes | 500 | 1.011 [1.009, 1.014] | 17.1 | 0 |
| N500_r2 | yes | 500 | 1.007 [1.004, 1.009] | 18.9 | 0 |
| N500_r3 | yes | 500 | 1.005 [1.003, 1.007] | 20.5 | 0 |
| N1000_r1 | yes | 1000 | 1.002 [1.000, 1.004] | 19.8 | 0 |
| N1000_r2 | yes | 1000 | 1.004 [1.002, 1.005] | 19.8 | 0 |
| N1000_r3 | yes | 1000 | 1.002 [1.001, 1.004] | 19.2 | 0 |
| N2000_r1 | yes | 2000 | 1.000 [0.999, 1.001] | 20.9 | 0 |
| N2000_r2 | yes | 2000 | 1.000 [0.999, 1.002] | 21.0 | 0 |
| N2000_r3 | yes | 2000 | 1.000 [0.999, 1.002] | 18.0 | 0 |
| off_r1 | no |  |  |  | 0.00014 |
| off_r2 | no |  |  |  | 2.6e-05 |
| off_r3 | yes | 4941 | 0.001 [0.000, 0.001] |  | 1.8e-06 |
| off_r4 | yes | 2356 | 0.002 [0.001, 0.004] |  | 1.7e-07 |
| off_r5 | yes | 3999 | 0.001 [0.001, 0.002] |  | 6e-07 |
| off_r6 | no |  |  |  | 7.7e-06 |

### pair: same-batch rate against gap

Pairs with a gap of at least 50 µs; p is a permutation p-value (200 permutations, so the smallest possible is 0.005). p0 is the fitted background rate of compressed pairs.

| Condition | Detected | N̂ (µs) | 95% CI | Covers N | p0 | p |
|---|---|---|---|---|---|---|
| N10_r1 | yes | 52.2 | [51.4, 53.7] | **no** | 0.005 | 0.005 |
| N10_r2 | yes | 97.6 | [93.9, 102.6] | **no** | 0.070 | 0.005 |
| N10_r3 | yes | 61.0 | [57.8, 64.4] | **no** | 0.025 | 0.005 |
| N20_r1 | yes | 65.5 | [62.0, 69.2] | **no** | 0.035 | 0.005 |
| N20_r2 | yes | 59.0 | [56.0, 62.2] | **no** | 0.015 | 0.005 |
| N20_r3 | yes | 80.8 | [78.6, 84.5] | **no** | 0.035 | 0.005 |
| N50_r1 | yes | 98.7 | [94.1, 103.7] | **no** | 0.030 | 0.005 |
| N50_r2 | yes | 58.7 | [55.8, 61.8] | **no** | 0.015 | 0.005 |
| N50_r3 | yes | 62.7 | [58.3, 67.4] | **no** | 0.020 | 0.005 |
| N100_r1 | yes | 126.6 | [122.4, 130.1] | **no** | 0.025 | 0.005 |
| N100_r2 | yes | 133.0 | [110.2, 136.8] | **no** | 0.015 | 0.005 |
| N100_r3 | yes | 123.8 | [115.5, 126.6] | **no** | 0.015 | 0.005 |
| N200_r1 | yes | 236.5 | [225.0, 249.3] | **no** | 0.025 | 0.005 |
| N200_r2 | yes | 259.8 | [243.1, 280.8] | **no** | 0.065 | 0.005 |
| N200_r3 | yes | 220.1 | [209.4, 232.6] | **no** | 0.040 | 0.005 |
| N500_r1 | yes | 563.8 | [536.4, 592.6] | **no** | 0.035 | 0.005 |
| N500_r2 | yes | 570.1 | [545.4, 595.9] | **no** | 0.005 | 0.005 |
| N500_r3 | yes | 524.7 | [501.9, 551.4] | **no** | 0.005 | 0.005 |
| N1000_r1 | yes | 1053.5 | [980.4, 1216.5] | yes | 0.030 | 0.005 |
| N1000_r2 | yes | 1019.1 | [948.4, 1089.1] | yes | 0.005 | 0.005 |
| N1000_r3 | yes | 1041.9 | [985.9, 1144.7] | yes | 0.040 | 0.005 |
| N2000_r1 | yes | 2023.9 | [1936.3, 2151.0] | yes | 0.010 | 0.005 |
| N2000_r2 | yes | 2012.8 | [1915.0, 2139.1] | yes | 0.005 | 0.005 |
| N2000_r3 | yes | 1947.1 | [1847.1, 2057.8] | yes | 0.035 | 0.005 |
| off_r1 | yes | 59.0 | [56.3, 61.6] |  | 0.025 | 0.005 |
| off_r2 | no |  |  |  | 0.010 | 0.020 |
| off_r3 | yes | 60.6 | [58.0, 63.7] |  | 0.010 | 0.005 |
| off_r4 | yes | 82.7 | [80.2, 85.9] |  | 0.035 | 0.005 |
| off_r5 | yes | 67.0 | [63.5, 72.6] |  | 0.035 | 0.005 |
| off_r6 | no |  |  |  | 0.025 | 0.065 |

## 3. Do the estimators agree, and is the spread between runs inside the intervals?

| N (µs) | phase N̂ per run | phase: range across runs / median CI width | sawtooth N̂ per run | pair N̂ per run | pair: range / median CI width |
|---|---|---|---|---|---|
| 10 | 10.0000, 10.0001, 9.9999 | 0.0001 / 0.0000 | 10, 10, 10 | 52, 98, 61 | 45 / 7 |
| 20 | 20.0001, 19.9998, 19.9998 | 0.0002 / 0.0000 | 20, 20, 20 | 66, 59, 81 | 22 / 6 |
| 50 | 49.9996, 50.0002, 49.9996 | 0.0006 / 0.0000 | 50, 50, 50 | 99, 59, 63 | 40 / 9 |
| 100 | 100.0003, 100.0003, 100.0149 | 0.0145 / 0.0001 | 100, 100, 100 | 127, 133, 124 | 9 / 11 |
| 200 | 199.9984, 200.0007, 200.0007 | 0.0023 / 0.0003 | 200, 200, 200 | 237, 260, 220 | 40 / 24 |
| 500 | 500.0015, 500.0017, 500.0017 | 0.0002 / 0.0004 | 500, 500, 500 | 564, 570, 525 | 45 / 50 |
| 1000 | 1000.0031, 1000.0032, 1000.0033 | 0.0002 / 0.0044 | 1000, 1000, 1000 | 1054, 1019, 1042 | 34 / 159 |
| 2000 | 1999.9835, 2000.0078, 1999.9865 | 0.0242 / 0.0183 | 2000, 2000, 2000 | 2024, 2013, 1947 | 77 / 215 |

The phase estimates differ between runs by the clock drift, which itself changes between runs (see the drift columns above); each run's interval is for that run's own UTC/steady rate, so a range across runs wider than one interval is expected and is not a miscalibration.

## 4. Figures

![Accuracy](img/batching_exploratory_accuracy.png)

![Sawtooth](img/batching_exploratory_sawtooth.png)

Median round trip against the modelled wait (data points; one run per panel) with a line of slope 1 through them. A flat profile would mean the round trip does not depend on where in the window the order arrived.

![Pairs](img/batching_exploratory_pairs.png)

## 5. From the truth log (not available to a participant)

Read by the scorer only, to explain the results above.

| Condition (E0 run) | Batches | Overruns | Batch start after boundary p50 (µs) | p99 (µs) | UTC − steady drift (ppm) |
|---|---|---|---|---|---|
| N10_r1 | 39396 | 999 | 0.04 | 0.1 | 3.43 |
| N10_r2 | 39429 | 858 | 0.04 | 0.2 | 6.87 |
| N10_r3 | 37968 | 2581 | 0.04 | 6.0 | -7.80 |
| N20_r1 | 36877 | 1292 | 0.04 | 12.6 | 3.44 |
| N20_r2 | 38930 | 557 | 0.04 | 6.9 | -7.80 |
| N20_r3 | 38019 | 968 | 0.04 | 7.6 | -7.80 |
| N50_r1 | 38034 | 325 | 0.04 | 9.1 | -7.80 |
| N50_r2 | 38402 | 240 | 0.04 | 5.4 | 3.44 |
| N50_r3 | 36123 | 1118 | 0.04 | 52.2 | -7.80 |
| N100_r1 | 36077 | 509 | 0.04 | 37.4 | 3.47 |
| N100_r2 | 37798 | 41 | 0.04 | 0.2 | 3.44 |
| N100_r3 | 37717 | 54 | 0.04 | 4.2 | 328.73 |
| N200_r1 | 33942 | 335 | 0.04 | 59.8 | -7.80 |
| N200_r2 | 34679 | 189 | 0.04 | 33.5 | 3.43 |
| N200_r3 | 31009 | 766 | 0.04 | 196.9 | 3.50 |
| N500_r1 | 22198 | 222 | 0.04 | 148.1 | 3.43 |
| N500_r2 | 22581 | 140 | 0.04 | 81.7 | 3.43 |
| N500_r3 | 23412 | 35 | 0.04 | 11.8 | 3.44 |
| N1000_r1 | 17202 | 178 | 0.04 | 352.6 | 3.44 |
| N1000_r2 | 17360 | 105 | 0.04 | 142.5 | 3.44 |
| N1000_r3 | 17414 | 96 | 0.04 | 150.0 | 3.44 |
| N2000_r1 | 12915 | 86 | 0.04 | 317.2 | -7.82 |
| N2000_r2 | 13213 | 17 | 0.04 | 79.2 | 3.44 |
| N2000_r3 | 13137 | 34 | 0.04 | 43.5 | -7.80 |

## 6. Notes and limitations

- **Rules chosen before the sweep, on development runs.** The pair estimator's two rules (same batch = `exchange_ts` difference under half the send gap; only gaps ≥ 50 µs) were chosen on development runs (seed 7, N = 20 and 500 and a control, not part of this sweep) after a fixed 10 µs threshold and a 20 µs minimum gap failed there: same-batch pairs were sometimes processed tens of µs apart, and pairs sent 20–30 µs apart often reached the exchange much closer together even with batching off. The other thresholds (α = 0.01, the candidate range, the 'largest significant period with at least half the peak effect' rule) were fixed before any batching run.
- **The pair estimator cannot measure N below its 50 µs minimum gap.** For such N it can still see that something is batching (a few compressed pairs above the background), but its N̂ and interval are then meaningless; the tables report them as they came out.
- **N is assumed to be a whole number of µs** on the exchange's steady clock (the config only allows that); the phase estimator's grid relies on it before the drift refinement.
- **The sawtooth estimator uses the fact that the probe and the exchange share a steady clock** on this machine. Across machines it would need its own drift fit, like the phase estimator.
- **Clock drift is not constant.** The UTC/steady rate differs between runs (section 5); the baseline report measured −15 ppm earlier the same day. A participant can only measure it, as the phase estimator does.
## 7. Diagnosis after the sweep (not part of the pre-set analysis)

Everything in this section was computed after the results above were seen, to explain them. It changes none of the results above.

**1. Bursts, not periodicity, set off the phase and sawtooth tests on the controls.** The E0 schedule is open loop: when the probe's sender thread is preempted it sends every overdue order as soon as it resumes, so orders leave in bursts. Bursts reach the exchange together and get nearly equal `exchange_ts`. Under the null hypothesis the timestamps are independent; a burst of m messages adds about m² / (points in the segment) to a segment's Rayleigh statistic at every candidate period, about 39× more than in a whole-run scan of the same data (whole-run points over points in a 1 s segment, median over the controls). The baseline report's whole-run scan flagged no run; this milestone's segment scan flags most of the same kind of runs. For the sawtooth test the likely cause is the same kind: round trips are correlated over a stall, which breaks its independence assumption (not tested directly).

| Control run (E0) | Order pairs sent ≤ 5 µs apart, expected if independent | observed | Acks ≤ 5 µs apart though sent ≥ 50 µs apart | phase: significant periods in 5–2000 µs | sawtooth: same |
|---|---|---|---|---|---|
| baseline_s301_off_r1 | 49 | 54 | 30 | 0 | 0 |
| baseline_s302_off_r2 | 49 | 105 | 53 | 0 | 0 |
| baseline_s303_off_r3 | 49 | 225 | 39 | 74 | 1 |
| baseline_s304_off_r4 | 49 | 217 | 101 | 20 | 3 |
| baseline_s305_off_r5 | 49 | 191 | 73 | 35 | 1 |
| baseline_s306_off_r6 | 49 | 174 | 66 | 6 | 0 |
| baseline_s1 | 49 | 82 | 54 | 0 | 0 |
| baseline_s2 | 49 | 186 | 65 | 1 | 0 |
| baseline_s3 | 49 | 45 | 42 | 0 | 0 |
| baseline_s4 | 49 | 308 | 108 | 162 | 6 |
| baseline_s5 | 49 | 84 | 76 | 0 | 0 |

The last two columns re-scan only 5–2000 µs (the baseline report's range). Most false detections above were at periods of 2–5 ms, but restricting the range would not have removed them: most controls still have significant periods inside it.

**2. The one phase miss (N100_r3) ran while the system clock was being slewed.** Over that run UTC gained 14.4 ms on the steady clock, at 882 ppm in the first 4 s and 91 ppm in the last 4 s (the other batching runs' average rates: -7.8 to 6.9 ppm). The estimator assumes a constant rate, so its interval is for an average rate that the scorer's straight-line fit does not match. The window length itself was found (100 µs on the grid).

**3. The pair estimator: the exchange sees some pairs closer together than they were sent.** The model assumes the exchange receives a pair `δ` apart. When the first order is held up (a sender stall, or the gateway), the second catches up, so pairs look compressed without sharing a batch, and look like the same batch at gaps where they shouldn't. With batching off this gives false detections at a fitted N of 59–83 µs; with batching on it pushes N̂ up (median N̂/N over N = 100–500 µs: 1.18). Compressed share in each control's smallest gaps (from the estimates above):

| Control | gap 51 µs | gap 79 µs | gap 122 µs | gap 188 µs |
|---|---|---|---|---|
| off_r1 | 17/188 | 7/193 | 8/195 | 10/197 |
| off_r2 | 6/193 | 6/197 | 4/199 | 2/197 |
| off_r3 | 16/189 | 7/196 | 4/196 | 2/196 |
| off_r4 | 27/187 | 9/188 | 11/184 | 5/186 |
| off_r5 | 26/186 | 14/192 | 3/194 | 15/191 |
| off_r6 | 13/191 | 9/193 | 4/191 | 9/193 |

The 50 µs minimum gap was chosen on one development control where no pair at 50 µs or more was compressed; across these six controls it was not enough.

