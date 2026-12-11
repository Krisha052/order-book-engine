"""Score batching estimates against the truth. The only batching code that
reads the exchange's config and truth log; analysis.batching never does.

For each condition (an E0 run and a pairs run against the same exchange
config) it reports:
- whether each estimator's detection matches the config;
- N error and interval coverage. E1 works in exchange_ts (UTC) units, so its
  target is the true window length measured in UTC: N times the UTC/steady
  rate over the run, taken from batches.csv. E2 and E3 work on the probe's
  steady clock, the same clock the exchange's windows use, so their target is
  the configured N;
- phase: E1's cluster phase against the boundaries' UTC phase (expected a
  little positive: messages are stamped just after the boundary); E2's
  send-time phase against the boundaries' steady phase. The E2 offset is the
  time from the probe's send() to the engine's dequeue, since a message sent
  that long before a boundary is the last one to make it.
"""

from __future__ import annotations

import json
from pathlib import Path

import numpy as np
import pandas as pd


def wrap(x: float, period: float) -> float:
    """x wrapped into [-period/2, period/2)."""
    return float((x + period / 2) % period - period / 2)


def batch_truth(run_dir: Path, n_us: int) -> dict:
    b = pd.read_csv(Path(run_dir) / "truth" / "batches.csv")
    rate = float(np.polyfit(b["t_start_ns"].to_numpy(np.float64) - b["t_start_ns"].iloc[0],
                            b["utc_start_ns"].to_numpy(np.float64) - b["utc_start_ns"].iloc[0], 1)[0])
    boundary_utc_us = (b["utc_start_ns"] - (b["t_start_ns"] - b["boundary_ns"]) * rate) / 1000.0
    return {"batches": int(len(b)), "overruns": int(b["overrun"].sum()), "utc_rate": rate,
            "n_utc_us": n_us * rate, "origin_ns": int(b["origin_ns"].iloc[0]),
            "start_late_us_p50": float(((b["t_start_ns"] - b["boundary_ns"]) / 1000.0).median()),
            "start_late_us_p99": float(((b["t_start_ns"] - b["boundary_ns"]) / 1000.0).quantile(0.99)),
            "boundary_utc_us": boundary_utc_us.to_numpy()}


def score(e0_run: Path, pairs_run: Path, est: dict, repo: Path) -> dict:
    truth = config_truth_from(repo, e0_run)
    enabled, n = truth["enabled"], truth["interval_us"]
    e1, e2, e3 = est["e0_run"]["phase"], est["e0_run"]["sawtooth"], est["pairs_run"]["pair"] if "pairs_run" in est else None
    out = {"enabled": enabled, "n_us": n, "phase": {"correct": e1["detected"] == enabled},
           "sawtooth": {"correct": e2["detected"] == enabled}}
    e3b = est["pairs_run"].get("pair_gap200") if "pairs_run" in est else None
    if e3 is not None:
        out["pair"] = {"correct": e3["detected"] == enabled}
    if e3b is not None:
        out["pair_gap200"] = {"correct": e3b["detected"] == enabled}
    if not enabled:
        return out
    bt = batch_truth(e0_run, n)
    out["truth"] = {k: v for k, v in bt.items() if k != "boundary_utc_us"}
    if e1["detected"]:
        lo, hi = e1["n_ci_us"]
        p = e1["n_hat_us"]
        # Target: the average window length in exchange_ts units over the span the
        # estimator saw = N x (UTC change / steady change) between the batches at its ends.
        b = pd.read_csv(Path(e0_run) / "truth" / "batches.csv")
        t0, t1 = (x * 1000 for x in e1["t_span_utc_us"])
        span = b[(b["utc_start_ns"] >= t0) & (b["utc_start_ns"] <= t1)]
        rate = ((span["utc_start_ns"].iloc[-1] - span["utc_start_ns"].iloc[0])
                / (span["t_start_ns"].iloc[-1] - span["t_start_ns"].iloc[0]))
        target = n * rate
        # Phase target: boundaries in the first block, folded at the period the
        # estimator used there (its phase is defined in that block).
        bu = bt["boundary_utc_us"]
        blk = bu[(bu >= e1["phase_ref_utc_us"]) & (bu < e1["phase_ref_utc_us"] + e1["phase_block_us"])]
        x = (blk - e1["phase_ref_utc_us"]) * (2 * np.pi / p)
        true_phase = float((np.angle(np.exp(1j * x).sum()) % (2 * np.pi)) * p / (2 * np.pi))
        out["phase"].update({"n_hat_us": p, "target_us": float(target), "rel_err": (p - target) / target,
                             "covers": bool(lo <= target <= hi), "drift_ppm_true": (rate - 1) * 1e6,
                             "drift_ppm_est": e1["drift_ppm"],
                             "phase_err_us": wrap(e1["phase_us"] - true_phase, p)})
    if e2["detected"]:
        true_phase = (bt["origin_ns"] - e2["phase_ref_steady_ns"]) / 1000.0 % n
        out["sawtooth"].update({"n_hat_us": e2["n_hat_us"], "exact": e2["n_hat_us"] == n, "slope": e2["slope"],
                          "slope_ci": e2["slope_ci"], "phase_offset_us": wrap(true_phase - e2["phase_us"], n)})
    for key, e in (("pair", e3), ("pair_gap200", e3b)):
        if e is not None and e["detected"]:
            lo, hi = e["n_ci_us"]
            out[key].update({"n_hat_us": e["n_hat_us"], "rel_err": (e["n_hat_us"] - n) / n,
                             "covers": bool(lo <= n <= hi)})
    return out


def config_truth_from(repo: Path, run_dir: Path) -> dict:
    meta = json.loads((Path(run_dir) / "meta.json").read_text())
    cfg = Path(meta["exchange_config"])
    text = (cfg if cfg.is_absolute() else Path(repo) / cfg).read_text()
    enabled, interval = False, None
    for line in text.splitlines():
        line = line.split("#", 1)[0].strip()
        if "=" not in line:
            continue
        k, v = (x.strip() for x in line.split("=", 1))
        if k == "batch.enabled":
            enabled = v == "true"
        elif k == "batch.interval_us":
            interval = int(v)
    return {"enabled": enabled, "interval_us": interval if enabled else None}
