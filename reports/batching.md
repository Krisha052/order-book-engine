# Milestone 4: micro-batching (behavior (a)), confirmatory sweep

Can a participant who sees only its own messages tell that the exchange processes orders in micro-batches, and measure the batch interval N? Three estimators, each using only the probe's logs, were run against exchanges batching at eight intervals and against exchanges with batching off. Scoring against the exchange's config and truth log is done by separate code (`analysis/score_batching.py`). Methods and the confirmatory rules: DESIGN.md section 9. The first, exploratory sweep and what went wrong in it: `batching_exploratory.md`.

## Setup and provenance

- Runs: `python3 -m analysis.batching_sweep --first-seed 401` → `runs/20261213T221436Z_batching/`
- Report: `make report EXP=batching RUNSET=runs/20261213T221436Z_batching CTRLSET=runs/20261210T213426Z_baseline`
- Code: commit `2740501`, commit `2740501` (dirty)
- Machine: Apple M1, macOS-15.7.7-arm64-arm-64bit; power: AC Power; Low Power Mode: off; sleep prevented: true
- 30 conditions, 60 runs, 2026-12-13T22:14:39+00:00 to 2026-12-13T22:49:45+00:00 UTC, in a shuffled order. Each condition is one E0 run (20,000 trials, first 500 excluded) and one pairs run (20 gaps from 1 µs to 4 ms × 200 pairs, first 50 pairs excluded), each against a fresh exchange. The probe skips any order more than 10 µs overdue (and its cancel) instead of sending it late. Replicate r uses the same seed for every N.
- Every run reconciled against the truth log, including the check that each message was dequeued inside its batch's window and processed after its boundary: yes.

## 1. Summary

Hits next to false detections. For each configured N: detected / runs, and how many of those had N right. *Right* means: **phase**, the 95% interval covers the true average window length in `exchange_ts` units (N times the UTC/steady rate over the span measured); **sawtooth**, the 1 µs grid estimate equals N; **pair**, the 95% interval covers N. The last rows are the batching-off controls: false detections, with an exact 95% interval for the false-detection rate.

| N (µs) | Runs | phase (exchange_ts) | sawtooth (round trip) | pair (same batch) | pair, 200 µs min gap (secondary) |
|---|---|---|---|---|---|
| 10 | 3 | 3/3 detected, 3 right | 3/3 detected, 3 right | 3/3 detected, 1 right | 0/3 detected, 0 right |
| 20 | 3 | 3/3 detected, 3 right | 3/3 detected, 3 right | 3/3 detected, 0 right | 0/3 detected, 0 right |
| 50 | 3 | 3/3 detected, 3 right | 3/3 detected, 3 right | 3/3 detected, 0 right | 0/3 detected, 0 right |
| 100 | 3 | 3/3 detected, 3 right | 3/3 detected, 3 right | 3/3 detected, 2 right | 0/3 detected, 0 right |
| 200 | 3 | 3/3 detected, 3 right | 3/3 detected, 3 right | 3/3 detected, 2 right | 0/3 detected, 0 right |
| 500 | 3 | 3/3 detected, 3 right | 3/3 detected, 3 right | 3/3 detected, 2 right | 3/3 detected, 3 right |
| 1000 | 3 | 3/3 detected, 3 right | 3/3 detected, 3 right | 3/3 detected, 2 right | 3/3 detected, 3 right |
| 2000 | 3 | 3/3 detected, 3 right | 3/3 detected, 3 right | 3/3 detected, 3 right | 3/3 detected, 3 right |
| all batching runs | 24 | **24/24 detected, 24 right** | **24/24 detected, 24 right** | **24/24 detected, 12 right** | **9/24 detected, 9 right** |
| off (control) | 6 | **0/6 false** (rate 95% CI 0%–46%) | **0/6 false** (rate 95% CI 0%–46%) | **1/6 false** (rate 95% CI 0%–64%) | **1/6 false** (rate 95% CI 0%–64%) |
| off: baseline-report E0 runs (extra) | 5 | **0/5 false** (95% CI 0%–52%) | **1/5 false** (95% CI 1%–72%) | – (no pairs run) | – (no pairs run) |

The extra controls are the 5 E0 runs of the baseline report (`runs/20261210T213426Z_baseline`, batching off). They were made with the older probe, which sent overdue orders late instead of skipping them; the analysis's late-send rule drops those orders.

**Detection floor** (smallest N from which every replicate at that N and every larger N is detected and right):

- phase (exchange_ts): 10 µs
- sawtooth (round trip): 10 µs
- pair (same batch): 2000 µs (failures at: 10, 20, 50, 100, 200, 500, 1000 µs)
- pair, 200 µs min gap (secondary): 500 µs (failures at: 10, 20, 50, 100, 200 µs)

## 2. Every run

### phase: clustering of `exchange_ts`

N̂ and its interval are in `exchange_ts` (UTC) µs; the target is N × the end-to-end UTC/steady rate over the span measured. Drift: the estimator's average against the truth log's; block range: lowest and highest 2 s block drift the estimator found.

| Condition | Detected | N̂ | 95% CI | Target | Covers | Drift ppm est / true | Block drift range (ppm) | p (or min p) |
|---|---|---|---|---|---|---|---|---|
| N10_r1 | yes | 9.99997 | [9.99991, 10.00002] | 9.99999 | yes | -2.89 / -0.75 | -26.2 to 40.2 | 0 |
| N10_r2 | yes | 10.00001 | [9.99995, 10.00007] | 9.99999 | yes | 1.07 / -0.76 | -36.1 to 21.5 | 0 |
| N10_r3 | yes | 9.99987 | [9.99981, 9.99994] | 9.99986 | yes | -12.60 / -14.13 | -42.8 to 19.5 | 0 |
| N20_r1 | yes | 20.01615 | [20.00901, 20.02356] | 20.01708 | yes | 807.48 / 853.96 | -32.0 to 2408.8 | 0 |
| N20_r2 | yes | 19.99995 | [19.99992, 19.99999] | 19.99999 | yes | -2.28 / -0.61 | -9.1 to 7.9 | 0 |
| N20_r3 | yes | 19.99967 | [19.99958, 19.99974] | 19.99972 | yes | -16.39 / -14.16 | -42.4 to -0.1 | 0 |
| N50_r1 | yes | 49.99931 | [49.99924, 49.99938] | 49.99929 | yes | -13.73 / -14.13 | -21.8 to -9.8 | 0 |
| N50_r2 | yes | 49.99998 | [49.99993, 50.00003] | 49.99996 | yes | -0.39 / -0.79 | -5.0 to 7.2 | 0 |
| N50_r3 | yes | 49.99930 | [49.99925, 49.99935] | 49.99929 | yes | -13.94 / -14.16 | -20.3 to -10.5 | 0 |
| N100_r1 | yes | 99.99992 | [99.99989, 99.99996] | 99.99992 | yes | -0.78 / -0.75 | -2.6 to 1.0 | 0 |
| N100_r2 | yes | 99.99993 | [99.99991, 99.99995] | 99.99992 | yes | -0.70 / -0.79 | -1.4 to 0.5 | 0 |
| N100_r3 | yes | 99.99993 | [99.99988, 99.99997] | 99.99992 | yes | -0.74 / -0.77 | -3.0 to 1.1 | 0 |
| N200_r1 | yes | 199.99686 | [199.99637, 199.99727] | 199.99717 | yes | -15.72 / -14.16 | -33.0 to -7.3 | 0 |
| N200_r2 | yes | 199.99987 | [199.99981, 199.99993] | 199.99985 | yes | -0.67 / -0.76 | -1.8 to 1.4 | 0 |
| N200_r3 | yes | 199.99981 | [199.99975, 199.99985] | 199.99985 | yes | -0.97 / -0.77 | -2.4 to 0.3 | 0 |
| N500_r1 | yes | 499.99951 | [499.99938, 499.99964] | 499.99961 | yes | -0.97 / -0.78 | -2.4 to 0.2 | 0 |
| N500_r2 | yes | 499.99970 | [499.99953, 499.99999] | 499.99962 | yes | -0.60 / -0.76 | -1.9 to 3.7 | 0 |
| N500_r3 | yes | 499.99962 | [499.99955, 499.99969] | 499.99962 | yes | -0.76 / -0.77 | -1.4 to -0.3 | 0 |
| N1000_r1 | yes | 999.99902 | [999.99865, 999.99933] | 999.99922 | yes | -0.98 / -0.78 | -4.1 to 0.0 | 0 |
| N1000_r2 | yes | 999.99888 | [999.99822, 999.99927] | 999.99921 | yes | -1.12 / -0.79 | -6.8 to -0.5 | 0 |
| N1000_r3 | yes | 999.99925 | [999.99886, 999.99962] | 999.99923 | yes | -0.75 / -0.77 | -2.6 to 1.3 | 0 |
| N2000_r1 | yes | 1999.97151 | [1999.96484, 1999.97837] | 1999.97169 | yes | -513.99 / -14.16 | -527.8 to -468.5 | 0 |
| N2000_r2 | yes | 1999.99854 | [1999.99489, 2000.00260] | 1999.99850 | yes | -500.48 / -0.75 | -509.9 to -483.5 | 0 |
| N2000_r3 | yes | 1999.97185 | [1999.96500, 1999.97888] | 1999.97173 | yes | -513.82 / -14.13 | -533.9 to -487.0 | 0 |
| off_r1 | no |  |  |  |  |  |  | 0.00029 |
| off_r2 | no |  |  |  |  |  |  | 0.00068 |
| off_r3 | no |  |  |  |  |  |  | 0.00069 |
| off_r4 | no |  |  |  |  |  |  | 0.00025 |
| off_r5 | no |  |  |  |  |  |  | 0.00046 |
| off_r6 | no |  |  |  |  |  |  | 2.6e-05 |

### sawtooth: round trip against send phase

N̂ on a 1 µs grid. Slope: median round trip against modelled wait to the next boundary (1 = the round trip rises one-for-one with the wait). Phase offset: true boundary phase minus the estimated one, on the probe's clock; it estimates the time from `send()` to the engine taking the message, and wraps when that exceeds N.

| Condition | Detected | N̂ (µs) | Slope [95% CI] | Phase offset (µs) | p (or min p) |
|---|---|---|---|---|---|
| N10_r1 | yes | 10 | 0.720 [0.629, 0.789] | -2.8 | 1.4e-143 |
| N10_r2 | yes | 10 | 0.930 [0.862, 1.011] | -2.8 | 6.6e-289 |
| N10_r3 | yes | 10 | 0.421 [0.243, 0.554] | -2.2 | 3.6e-28 |
| N20_r1 | yes | 20 | -0.342 [-0.397, -0.277] | -2.3 | 1.8e-09 |
| N20_r2 | yes | 20 | 1.005 [0.893, 1.057] | -2.9 | 0 |
| N20_r3 | yes | 20 | 0.321 [0.223, 0.453] | -2.6 | 1.8e-78 |
| N50_r1 | yes | 50 | 0.774 [0.737, 0.934] | 17.7 | 0 |
| N50_r2 | yes | 50 | 1.018 [1.011, 1.029] | 17.4 | 0 |
| N50_r3 | yes | 50 | 0.968 [0.773, 0.995] | 17.6 | 0 |
| N100_r1 | yes | 100 | 0.998 [0.994, 1.003] | 17.1 | 0 |
| N100_r2 | yes | 100 | 1.006 [0.993, 1.015] | 20.4 | 0 |
| N100_r3 | yes | 100 | 0.998 [0.994, 1.003] | 17.2 | 0 |
| N200_r1 | yes | 200 | 0.721 [0.707, 0.737] | 21.3 | 0 |
| N200_r2 | yes | 200 | 0.999 [0.996, 1.002] | 17.5 | 0 |
| N200_r3 | yes | 200 | 1.000 [0.998, 1.003] | 17.4 | 0 |
| N500_r1 | yes | 500 | 1.007 [1.005, 1.008] | 17.5 | 0 |
| N500_r2 | yes | 500 | 1.002 [1.001, 1.004] | 19.7 | 0 |
| N500_r3 | yes | 500 | 1.004 [1.003, 1.006] | 19.5 | 0 |
| N1000_r1 | yes | 1000 | 1.003 [1.002, 1.004] | 16.5 | 0 |
| N1000_r2 | yes | 1000 | 1.001 [1.000, 1.003] | 17.1 | 0 |
| N1000_r3 | yes | 1000 | 1.001 [1.000, 1.003] | 18.4 | 0 |
| N2000_r1 | yes | 2000 | 1.001 [1.000, 1.003] | 21.7 | 0 |
| N2000_r2 | yes | 2000 | 1.001 [1.000, 1.002] | 18.5 | 0 |
| N2000_r3 | yes | 2000 | 1.001 [0.999, 1.002] | 20.4 | 0 |
| off_r1 | no |  |  |  | 0.00058 |
| off_r2 | no |  |  |  | 4.4e-05 |
| off_r3 | no |  |  |  | 5.8e-05 |
| off_r4 | no |  |  |  | 0.00062 |
| off_r5 | no |  |  |  | 6.2e-05 |
| off_r6 | no |  |  |  | 1.8e-05 |

### pair: same-batch rate against gap (primary)

Pairs with a gap of at least 50 µs and neither order skipped or late; p is a permutation p-value (200 permutations, so the smallest possible is 0.005). p0 is the fitted background rate of compressed pairs.

| Condition | Detected | N̂ (µs) | 95% CI | Covers N | p0 | p | Pairs used |
|---|---|---|---|---|---|---|---|
| N10_r1 | yes | 51.9 | [50.8, 53.0] | **no** | 0.005 | 0.005 | 2163 |
| N10_r2 | yes | 51.6 | [5.0, 52.5] | yes | 0.005 | 0.010 | 2181 |
| N10_r3 | yes | 53.4 | [51.9, 55.2] | **no** | 0.005 | 0.005 | 2154 |
| N20_r1 | yes | 55.5 | [52.8, 58.8] | **no** | 0.030 | 0.005 | 1899 |
| N20_r2 | yes | 52.5 | [51.4, 54.1] | **no** | 0.005 | 0.005 | 2179 |
| N20_r3 | yes | 53.1 | [51.6, 54.9] | **no** | 0.005 | 0.005 | 2148 |
| N50_r1 | yes | 59.3 | [56.1, 63.0] | **no** | 0.010 | 0.005 | 2112 |
| N50_r2 | yes | 54.6 | [52.6, 56.7] | **no** | 0.005 | 0.005 | 2147 |
| N50_r3 | yes | 62.0 | [57.7, 66.6] | **no** | 0.005 | 0.005 | 2086 |
| N100_r1 | yes | 100.3 | [94.4, 122.4] | yes | 0.005 | 0.005 | 2138 |
| N100_r2 | yes | 118.4 | [109.0, 123.1] | **no** | 0.005 | 0.005 | 2176 |
| N100_r3 | yes | 99.8 | [93.9, 107.2] | yes | 0.005 | 0.005 | 2183 |
| N200_r1 | yes | 226.3 | [212.9, 239.8] | **no** | 0.035 | 0.005 | 1721 |
| N200_r2 | yes | 201.4 | [195.9, 208.2] | yes | 0.005 | 0.005 | 2164 |
| N200_r3 | yes | 201.4 | [194.9, 208.2] | yes | 0.005 | 0.005 | 2196 |
| N500_r1 | yes | 501.9 | [480.2, 526.2] | yes | 0.000 | 0.005 | 2177 |
| N500_r2 | yes | 507.5 | [486.8, 533.4] | yes | 0.000 | 0.005 | 2181 |
| N500_r3 | yes | 536.4 | [513.2, 566.9] | **no** | 0.000 | 0.005 | 2194 |
| N1000_r1 | yes | 980.4 | [922.5, 1059.4] | yes | 0.000 | 0.005 | 2164 |
| N1000_r2 | yes | 1007.9 | [932.8, 1077.1] | yes | 0.000 | 0.005 | 2182 |
| N1000_r3 | yes | 1077.1 | [1010.6, 1077.1] | **no** | 0.000 | 0.005 | 2161 |
| N2000_r1 | yes | 1947.1 | [1852.5, 2035.2] | yes | 0.000 | 0.005 | 2010 |
| N2000_r2 | yes | 2046.5 | [1947.1, 2174.9] | yes | 0.000 | 0.005 | 2169 |
| N2000_r3 | yes | 1936.3 | [1852.5, 2023.9] | yes | 0.005 | 0.005 | 1968 |
| off_r1 | yes | 51.4 | [5.0, 52.2] |  | 0.000 | 0.010 | 2194 |
| off_r2 | no |  |  |  | 0.005 | 1.000 | 2180 |
| off_r3 | no |  |  |  | 0.005 | 1.000 | 2148 |
| off_r4 | no |  |  |  | 0.005 | 1.000 | 2192 |
| off_r5 | no |  |  |  | 0.005 | 0.015 | 2153 |
| off_r6 | no |  |  |  | 0.005 | 0.035 | 2136 |

### pair, secondary analysis: 200 µs minimum gap

Pairs with a gap of at least 200 µs and neither order skipped or late; p is a permutation p-value (200 permutations, so the smallest possible is 0.005). p0 is the fitted background rate of compressed pairs.

| Condition | Detected | N̂ (µs) | 95% CI | Covers N | p0 | p | Pairs used |
|---|---|---|---|---|---|---|---|
| N10_r1 | no |  |  |  | 0.005 | 1.000 | 1377 |
| N10_r2 | no |  |  |  | 0.005 | 1.000 | 1392 |
| N10_r3 | no |  |  |  | 0.005 | 1.000 | 1368 |
| N20_r1 | no |  |  |  | 0.010 | 0.169 | 1198 |
| N20_r2 | no |  |  |  | 0.000 | 1.000 | 1384 |
| N20_r3 | no |  |  |  | 0.000 | 0.100 | 1372 |
| N50_r1 | no |  |  |  | 0.005 | 1.000 | 1349 |
| N50_r2 | no |  |  |  | 0.000 | 0.100 | 1366 |
| N50_r3 | no |  |  |  | 0.005 | 1.000 | 1329 |
| N100_r1 | no |  |  |  | 0.005 | 1.000 | 1359 |
| N100_r2 | no |  |  |  | 0.005 | 1.000 | 1385 |
| N100_r3 | no |  |  |  | 0.000 | 0.129 | 1391 |
| N200_r1 | no |  |  |  | 0.030 | 0.050 | 1094 |
| N200_r2 | no |  |  |  | 0.005 | 1.000 | 1377 |
| N200_r3 | no |  |  |  | 0.005 | 1.000 | 1399 |
| N500_r1 | yes | 499.2 | [477.6, 527.6] | yes | 0.000 | 0.005 | 1386 |
| N500_r2 | yes | 504.7 | [478.8, 530.5] | yes | 0.000 | 0.005 | 1389 |
| N500_r3 | yes | 521.8 | [499.2, 548.4] | yes | 0.000 | 0.005 | 1397 |
| N1000_r1 | yes | 975.0 | [912.4, 1039.2] | yes | 0.000 | 0.005 | 1382 |
| N1000_r2 | yes | 991.3 | [922.5, 1074.3] | yes | 0.000 | 0.005 | 1392 |
| N1000_r3 | yes | 1071.2 | [993.9, 1077.1] | yes | 0.000 | 0.005 | 1371 |
| N2000_r1 | yes | 1957.9 | [1862.7, 2041.1] | yes | 0.000 | 0.005 | 1279 |
| N2000_r2 | yes | 2035.2 | [1936.3, 2145.3] | yes | 0.000 | 0.005 | 1381 |
| N2000_r3 | yes | 1968.7 | [1867.7, 2086.8] | yes | 0.005 | 0.005 | 1247 |
| off_r1 | no |  |  |  | 0.000 | 1.000 | 1396 |
| off_r2 | no |  |  |  | 0.005 | 1.000 | 1386 |
| off_r3 | no |  |  |  | 0.005 | 1.000 | 1365 |
| off_r4 | no |  |  |  | 0.000 | 1.000 | 1396 |
| off_r5 | yes | 296.7 | [5.0, 301.7] |  | 0.000 | 0.005 | 1370 |
| off_r6 | no |  |  |  | 0.000 | 1.000 | 1365 |

### What the confirmatory rules removed

| Condition | E0: orders skipped by the probe | E0: orders dropped (skipped or late) / measured | Acks left after merging (phase) | Sends left after merging (sawtooth) | Pairs run: orders skipped | Pairs dropped / measured |
|---|---|---|---|---|---|---|
| N10_r1 | 516 | 528/19500 | 18884 | 18931 | 121 | 102/4000 |
| N10_r2 | 142 | 148/19500 | 19273 | 19317 | 61 | 49/4000 |
| N10_r3 | 811 | 805/19500 | 18602 | 18658 | 152 | 127/4000 |
| N20_r1 | 1102 | 1129/19500 | 18256 | 18335 | 977 | 703/4000 |
| N20_r2 | 319 | 333/19500 | 19049 | 19130 | 96 | 80/4000 |
| N20_r3 | 1999 | 2027/19500 | 17385 | 17445 | 162 | 138/4000 |
| N50_r1 | 801 | 816/19500 | 18452 | 18645 | 315 | 236/4000 |
| N50_r2 | 135 | 138/19500 | 19108 | 19329 | 186 | 144/4000 |
| N50_r3 | 503 | 517/19500 | 18727 | 18949 | 446 | 326/4000 |
| N100_r1 | 181 | 191/19500 | 18853 | 19268 | 170 | 138/4000 |
| N100_r2 | 248 | 252/19500 | 18787 | 19216 | 101 | 80/4000 |
| N100_r3 | 127 | 136/19500 | 18900 | 19322 | 58 | 47/4000 |
| N200_r1 | 3510 | 3568/19500 | 15465 | 15904 | 1654 | 1169/4000 |
| N200_r2 | 195 | 203/19500 | 18432 | 19268 | 110 | 91/4000 |
| N200_r3 | 194 | 201/19500 | 18460 | 19255 | 24 | 22/4000 |
| N500_r1 | 210 | 216/19500 | 17199 | 19237 | 86 | 75/4000 |
| N500_r2 | 193 | 179/19500 | 17251 | 19288 | 53 | 46/4000 |
| N500_r3 | 71 | 81/19500 | 17184 | 19376 | 31 | 29/4000 |
| N1000_r1 | 201 | 212/19500 | 15489 | 19240 | 130 | 93/4000 |
| N1000_r2 | 166 | 170/19500 | 15486 | 19296 | 83 | 70/4000 |
| N1000_r3 | 160 | 171/19500 | 15532 | 19284 | 161 | 129/4000 |
| N2000_r1 | 943 | 964/19500 | 13943 | 18498 | 636 | 507/4000 |
| N2000_r2 | 180 | 188/19500 | 13059 | 19273 | 67 | 59/4000 |
| N2000_r3 | 930 | 962/19500 | 14063 | 18507 | 743 | 540/4000 |
| off_r1 | 65 | 72/19500 | 19310 | 19384 | 23 | 25/4000 |
| off_r2 | 184 | 191/19500 | 19196 | 19281 | 76 | 67/4000 |
| off_r3 | 326 | 338/19500 | 19041 | 19119 | 223 | 181/4000 |
| off_r4 | 200 | 209/19500 | 19173 | 19242 | 30 | 28/4000 |
| off_r5 | 251 | 249/19500 | 19132 | 19208 | 168 | 147/4000 |
| off_r6 | 39 | 38/19500 | 19355 | 19425 | 221 | 182/4000 |

## 3. Do the estimators agree, and is the spread between runs inside the intervals?

| N (µs) | phase N̂ per run | phase: range across runs / median CI width | sawtooth N̂ per run | pair N̂ per run | pair: range / median CI width |
|---|---|---|---|---|---|
| 10 | 10.0000, 10.0000, 9.9999 | 0.0001 / 0.0001 | 10, 10, 10 | 52, 52, 53 | 2 / 3 |
| 20 | 20.0161, 20.0000, 19.9997 | 0.0165 / 0.0002 | 20, 20, 20 | 55, 53, 53 | 3 / 3 |
| 50 | 49.9993, 50.0000, 49.9993 | 0.0007 / 0.0001 | 50, 50, 50 | 59, 55, 62 | 7 / 7 |
| 100 | 99.9999, 99.9999, 99.9999 | 0.0000 / 0.0001 | 100, 100, 100 | 100, 118, 100 | 19 / 14 |
| 200 | 199.9969, 199.9999, 199.9998 | 0.0030 / 0.0001 | 200, 200, 200 | 226, 201, 201 | 25 / 13 |
| 500 | 499.9995, 499.9997, 499.9996 | 0.0002 / 0.0003 | 500, 500, 500 | 502, 508, 536 | 34 / 47 |
| 1000 | 999.9990, 999.9989, 999.9993 | 0.0004 / 0.0008 | 1000, 1000, 1000 | 980, 1008, 1077 | 97 / 137 |
| 2000 | 1999.9715, 1999.9985, 1999.9718 | 0.0270 / 0.0135 | 2000, 2000, 2000 | 1947, 2046, 1936 | 110 / 183 |

The phase estimates differ between runs by the clock drift, which itself changes between runs (see the drift columns above); each run's interval is for that run's own UTC/steady rate, so a range across runs wider than one interval is expected and is not a miscalibration.

## 4. Figures

![Accuracy](img/batching_accuracy.png)

![Sawtooth](img/batching_sawtooth.png)

Median round trip against the modelled wait (data points; one run per panel) with a line of slope 1 through them. A flat profile would mean the round trip does not depend on where in the window the order arrived.

![Pairs](img/batching_pairs.png)

## 5. From the truth log (not available to a participant)

Read by the scorer only, to explain the results above.

| Condition (E0 run) | Batches | Overruns | Batch start after boundary p50 (µs) | p99 (µs) | UTC − steady drift (ppm) |
|---|---|---|---|---|---|
| N10_r1 | 38495 | 1069 | 0.04 | 0.2 | -0.77 |
| N10_r2 | 39317 | 442 | 0.04 | 0.1 | -0.77 |
| N10_r3 | 37786 | 2345 | 0.04 | 2.8 | -14.14 |
| N20_r1 | 36937 | 1202 | 0.04 | 10.8 | 1022.94 |
| N20_r2 | 38717 | 431 | 0.04 | 0.7 | -0.61 |
| N20_r3 | 35069 | 1840 | 0.04 | 16.2 | -14.14 |
| N50_r1 | 37079 | 275 | 0.04 | 9.2 | -14.14 |
| N50_r2 | 38628 | 67 | 0.04 | 0.1 | -0.77 |
| N50_r3 | 37697 | 162 | 0.04 | 6.8 | -14.14 |
| N100_r1 | 37587 | 71 | 0.04 | 0.2 | -0.77 |
| N100_r2 | 37535 | 63 | 0.04 | 0.2 | -0.77 |
| N100_r3 | 37697 | 70 | 0.04 | 0.2 | -0.77 |
| N200_r1 | 28159 | 768 | 0.04 | 158.2 | -14.14 |
| N200_r2 | 35583 | 29 | 0.04 | 3.1 | -0.77 |
| N200_r3 | 35605 | 51 | 0.04 | 0.2 | -0.77 |
| N500_r1 | 23259 | 29 | 0.04 | 2.6 | -0.77 |
| N500_r2 | 23223 | 18 | 0.04 | 0.2 | -0.77 |
| N500_r3 | 23502 | 2 | 0.04 | 0.2 | -0.77 |
| N1000_r1 | 17748 | 9 | 0.04 | 1.2 | -0.77 |
| N1000_r2 | 17906 | 5 | 0.04 | 0.2 | -0.77 |
| N1000_r3 | 17869 | 3 | 0.04 | 4.0 | -0.77 |
| N2000_r1 | 12835 | 13 | 0.04 | 82.9 | -14.15 |
| N2000_r2 | 13330 | 3 | 0.04 | 4.9 | -0.77 |
| N2000_r3 | 12888 | 31 | 0.04 | 66.5 | -14.14 |

## 6. Notes and limitations

- **59 of 60 runs are marked dirty.** The report generator (`analysis/report_batching.py`, which no run executes) was being edited in the working tree while the sweep ran; the exchange and probe binaries were built from the commit before the sweep started.
- **This is the confirmatory sweep.** Its rules (DESIGN.md section 9, committed in `921a6b7` before the code and the runs) were fixed after the exploratory sweep (`batching_exploratory.md`), whose false detections they address, and none was changed after these runs. New seeds (401–406). The secondary pair analysis's 200 µs gap was chosen on the exploratory data, so its result here is its first test on fresh data.
- **The pair estimator cannot measure N below its 50 µs minimum gap.** For such N it can still see that something is batching (a few compressed pairs above the background), but its N̂ and interval are then meaningless; the tables report them as they came out.
- **N is assumed to be a whole number of µs** on the exchange's steady clock (the config only allows that); the phase estimator's grid relies on it before the drift refinement.
- **The sawtooth estimator uses the fact that the probe and the exchange share a steady clock** on this machine. Across machines it would need its own drift fit, like the phase estimator.
- **Clock drift is not constant.** The UTC/steady rate differs between runs (section 5); the baseline report measured −15 ppm earlier the same day. A participant can only measure it, as the phase estimator does.
## 7. Which estimators to use (decision after this sweep)

- **phase and sawtooth are the batching detectors** for blind mode: both detected every batching run with N right and did not fire on the controls of this sweep (section 8 adds more controls).
- **pair is a secondary check only, and only for N ≥ 500 µs.** Its model assumes the exchange receives a pair exactly as far apart as it was sent; in fact gaps sometimes shrink on the way to the engine, which inflates N̂ and produces occasional false detections. Below its minimum gap it cannot measure N at all. In this sweep the primary version had N right in 5/15 runs with N < 500 µs (some only through degenerate intervals) and 7/9 with N ≥ 500 µs; the 200 µs-gap version 9/9 with N ≥ 500 µs and no detections below 200 µs. A pair result is reported next to the main detectors but never decides a detection or an estimate. Fixing it would need a model of how gaps compress before the engine; that redesign is not planned for now.

## 8. False detections across all controls

Every batching-off control run, analysed with the same frozen rules (DESIGN.md section 9). The additional control sets were run after this report's rules and code were committed, with no change to either; their results were not used to change anything.

| Control set | Seeds | Runs | Code; power; Low Power Mode | phase false | sawtooth false | pair false (secondary) | pair 200 µs false (secondary) |
|---|---|---|---|---|---|---|---|
| `runs/20261213T221436Z_batching` | 401–406 | 6 | `2740501` dirty; AC Power; LPM off | 0 | 0 | 1 | 1 |
| `runs/20261214T160927Z_batching_controls` | 501–524 | 24 | `5204e46`; AC Power; LPM off | 0 | 1 | 22 | 2 |
| **all controls** |  | **30** |  | **0/30** (95% CI 0.0%–11.6%) | **1/30** (95% CI 0.1%–17.2%) | **23/30** (95% CI 57.7%–90.1%) | **3/30** (95% CI 2.1%–26.5%) |

Intervals are exact (Clopper-Pearson) 95% intervals for the per-run false-detection rate. The design rate is at most 1% per estimator (α = 0.01 family-wise per run). The older baseline-report runs (section 1, made with the probe that sent late orders) are not pooled here.

The pair estimator's false-detection rate differs a lot between the two control sets. Its weakness (section 7) is gaps that shrink before the engine, and how often that happens depends on the machine's state: the median share of pairs seen compressed at the smallest gap used was 1.3% in `20261213T221436Z_batching` (gap about 51 µs); 8.2% in `20261214T160927Z_batching_controls` (gap about 51 µs). This is why pair stays a secondary check; no rule was changed.

- `20261214T160927Z_batching_controls` off_r4: **sawtooth** fired, N̂ = 4878.00 µs, p = 1.7e-06.

