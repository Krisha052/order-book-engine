# Blind test of micro-batching

Set `blind/20261216T035936Z_batching`: 40 runs, each one E0 run and one pairs run against a fresh exchange whose config was drawn at random and sealed. The estimates (`estimates.json`) were committed before the configs and truth logs were decrypted. Rules: DESIGN.md section 9, *Blind test of micro-batching*.

Commands: `make blind-batching` (draw, seal, run), `make blind-estimate`, commit `estimates.json`, `make blind-score` (this report).

**Provenance.** Run code `f04cad1`; power AC Power; Low Power Mode off; sleep prevented True. Probe seeds 601–640.

**Reveal checks** (all must pass before scoring):

- seed matches committed hash: yes
- sealed_configs.enc matches committed hash: yes
- sealed_runs.tar.gz.enc matches committed hash: yes
- seed re-draw reproduces every sealed config: yes

The seed and key are in `blind/20261216T035936Z_batching/reveal.json`.

**Draw:** 34 batching runs, 6 batching off; 8 run(s) failed reconciliation or exited with an error.

## 1. Primary results

Failed runs count as incorrect: as batching not called for batching runs, as a false detection for off runs. Intervals are exact (Clopper-Pearson) 95%.

| Measure | Result |
|---|---|
| Sensitivity: batching called / batching runs | **27/34** = 79% (95% CI 62.1%–91.3%) |
| Called **and** N̂ within 10% of N / batching runs | **27/34** = 79% (95% CI 62.1%–91.3%) |
| False detections: batching called / off runs | **1/6** = 17% (95% CI 0.4%–64.1%) |
| Accuracy: correct / all runs | **32/40** = 80% (95% CI 64.4%–90.9%) |

## 2. Secondary results (predeclared)

### 2a. Excluding runs that failed

| Measure | Result |
|---|---|
| Sensitivity | **27/27** = 100% (95% CI 87.2%–100.0%) |
| Called and within 10% | **27/27** = 100% (95% CI 87.2%–100.0%) |
| False detections | **0/5** = 0% (95% CI 0.0%–52.2%) |
| Accuracy | **32/32** = 100% (95% CI 89.1%–100.0%) |

### 2b. Under the confirmatory sweep's criterion

A batching run is correct if batching was called, the phase 95% interval covers the target (N × the UTC/steady rate over the span measured, from the truth log) and the sawtooth estimate equals N exactly. This is stricter about N than the 10% tolerance; off runs are scored as in the primary results.

| Measure | Result |
|---|---|
| Batching runs correct | **22/34** = 65% (95% CI 46.5%–80.3%) |
| All runs correct | **27/40** = 68% (95% CI 50.9%–81.4%) |

### 2c. Pooled false-detection rate

The blind decision rule applied to the 30 earlier batching-off controls (their cached estimates, from the archives below) and pooled with the blind off runs.

| Source | Result |
|---|---|
| Earlier controls (`runs/archive/20261213T221436Z_batching.tar.gz`, `runs/archive/20261214T160927Z_batching_controls.tar.gz`) | **0/30** = 0% (95% CI 0.0%–11.6%) |
| Blind off runs (failed counted as false detections) | **1/6** = 17% (95% CI 0.4%–64.1%) |
| **Pooled** | **1/36** = 3% (95% CI 0.1%–14.5%) |

![Estimate against truth](img/blind_batching.png)

## 3. Every run

N̂ is the phase estimate (exchange_ts µs). *Error* is (N̂ − N)/N. pair is shown for every run but decides nothing; DESIGN treats it as a check only for N ≥ 500 µs. A phase or sawtooth value in brackets was significant but above the 2,200 µs cutoff, so it counts as no detection.

| Run | True N (µs) | Reconcile e0/pairs | phase N̂ | sawtooth N̂ | Agree ≤10% | pair N̂ | pair 200 N̂ | Batching called | Error | Correct (primary) | Correct (earlier criterion) |
|---|---|---|---|---|---|---|---|---|---|---|---|
| B01 | 491 | PASS/PASS | 491.00 | 491 | yes | 491 | 491 | yes | +0.0002% | yes | yes |
| B02 | 178 | PASS/PASS | 178.00 | 178 | yes | 195 | – | yes | +0.0002% | yes | yes |
| B03 | 379 | PASS/PASS | 379.00 | 379 | yes | 418 | 428 | yes | +0.0001% | yes | no |
| B04 | 52 | PASS/PASS | 52.00 | 52 | yes | 61 | – | yes | +0.0004% | yes | yes |
| B05 | 253 | PASS/PASS | 253.00 | 253 | yes | 249 | – | yes | +0.0015% | yes | yes |
| B06 | 1087 | PASS/PASS | 1087.06 | 1087 | yes | 1019 | 1089 | yes | +0.0052% | yes | yes |
| B07 | 400 | PASS/PASS | 400.00 | 400 | yes | 389 | 391 | yes | +0.0007% | yes | yes |
| B08 | off | PASS/PASS | – | – |  | 52 | – | no |  | yes | yes |
| B09 | 34 | PASS/PASS | 34.00 | 34 | yes | 52 | – | yes | +0.0007% | yes | yes |
| B10 | 1860 | PASS/PASS | 1860.02 | 1860 | yes | 1863 | 1873 | yes | +0.0008% | yes | yes |
| B11 | 54 | PASS/PASS | 54.00 | 54 | yes | 61 | – | yes | +0.0007% | yes | no |
| B12 | 394 | PASS/PASS | 394.00 | 394 | yes | 374 | 372 | yes | +0.0007% | yes | yes |
| B13 | 656 | PASS/PASS | 656.00 | 656 | yes | 684 | 673 | yes | +0.0006% | yes | no |
| B14 | 385 | PASS/PASS | 385.00 | 385 | yes | 387 | 381 | yes | +0.0007% | yes | yes |
| B15 | 1423 | PASS/PASS | 1423.01 | 1423 | yes | 1351 | 1359 | yes | +0.0007% | yes | yes |
| B16 | 429 | PASS/PASS | 429.00 | 429 | yes | 449 | 449 | yes | +0.0007% | yes | yes |
| B17 | 1903 | PASS/PASS | 1903.02 | 1903 | yes | 1873 | 1883 | yes | +0.0008% | yes | yes |
| B18 | 50 | PASS/PASS | 50.00 | 50 | yes | 60 | – | yes | +0.0007% | yes | yes |
| B19 | off | PASS/PASS | – | – |  | – | – | no |  | yes | yes |
| B20 | 16 | PASS/PASS | 16.00 | 16 | yes | 53 | 297 | yes | +0.0008% | yes | yes |
| B21 | 50 | PASS/PASS | 50.00 | 50 | yes | 58 | – | yes | +0.0007% | yes | yes |
| B22 | 22 | PASS/PASS | 22.00 | 22 | yes | 62 | – | yes | +0.0002% | yes | no |
| B23 | 1070 | PASS/PASS | 1070.01 | 1070 | yes | 1089 | 1089 | yes | +0.0007% | yes | yes |
| B24 | off | PASS/PASS | – | – |  | 54 | – | no |  | yes | yes |
| B25 | off | PASS/PASS | – | – |  | 55 | – | no |  | yes | yes |
| B26 | 18 | PASS/PASS | 18.00 | 18 | yes | 87 | – | yes | +0.0005% | yes | no |
| B27 | 354 | PASS/PASS | 354.07 | 354 | yes | 376 | 368 | yes | +0.0207% | yes | yes |
| B28 | 165 | PASS/FAIL | 165.00 | 165 | yes | 194 | – | yes | +0.0019% | **no** | no |
| B29 | 152 | FAIL/PASS | 152.06 | – |  | 172 | 300 | no |  | **no** | no |
| B30 | 1121 | PASS/PASS | 1120.97 | 1121 | yes | 1101 | 1101 | yes | -0.0028% | yes | yes |
| B31 | off | PASS/PASS | – | – |  | – | – | no |  | yes | yes |
| B32 | 36 | PASS/PASS | 36.00 | 36 | yes | 52 | – | yes | +0.0009% | yes | yes |
| B33 | 31 | PASS/PASS | 31.00 | 31 | yes | 52 | – | yes | +0.0009% | yes | yes |
| B34 | 41 | FAIL/PASS | 41.00 | 41 | yes | 54 | – | yes | +0.0009% | **no** | no |
| B35 | 51 | PASS/PASS | 51.00 | 51 | yes | 57 | – | yes | +0.0009% | yes | yes |
| B36 | 93 | FAIL/PASS (error) | – | – |  | – | – | no |  | **no** | no |
| B37 | 21 | FAIL/PASS | 21.00 | 21 | yes | 54 | – | yes | +0.0006% | **no** | no |
| B38 | 1681 | FAIL/PASS | 1681.02 | 1681 | yes | 1668 | 1658 | yes | +0.0011% | **no** | no |
| B39 | off | FAIL/PASS | – | – |  | 52 | – | no |  | **no** | no |
| B40 | 1566 | FAIL/PASS | 1565.97 | 1566 | yes | 1578 | 1658 | yes | -0.0022% | **no** | no |

Absolute N errors over the 32 batching runs where batching was called: median 0.0007%, largest 0.0207%.

Runs the analysis could not process:

- B36: `ValueError: zero-size array to reduction operation minimum which has no identity`

