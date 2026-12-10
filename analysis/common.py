"""Shared loading and statistics for the analysis reports.

Conventions:
- Percentiles use the nearest-rank definition: the p-th percentile is the
  smallest sample with at least p of the samples at or below it. Every
  reported percentile is therefore an actually observed value.
- Times are integer nanoseconds of the probe's steady clock unless a column
  name says otherwise.
"""

from __future__ import annotations

import json
from pathlib import Path

import numpy as np
import pandas as pd

QUANTILES = [0.5, 0.9, 0.99, 0.999]


# ------------------------------------------------------------------ statistics

def percentile(values, q: float) -> float:
    v = np.asarray(values)
    if v.size == 0:
        return float("nan")
    return float(np.percentile(v, q * 100.0, method="inverted_cdf"))


def bootstrap_ci(values, q: float, n_boot: int = 2000, seed: int = 12345, level: float = 0.95):
    """Percentile-bootstrap confidence interval for the q-th percentile."""
    v = np.asarray(values)
    rng = np.random.default_rng(seed)
    stats = np.empty(n_boot)
    chunk = max(1, 4_000_000 // max(1, v.size))
    i = 0
    while i < n_boot:
        k = min(chunk, n_boot - i)
        idx = rng.integers(0, v.size, size=(k, v.size))
        stats[i:i + k] = np.percentile(v[idx], q * 100.0, axis=1, method="inverted_cdf")
        i += k
    a = (1.0 - level) / 2.0
    return float(np.quantile(stats, a)), float(np.quantile(stats, 1.0 - a))


def rayleigh_scan(ts_us, periods_us):
    """Rayleigh test of phase concentration of integer timestamps modulo each
    candidate period. Returns (Z, p) arrays: Z = n * Rbar^2 and the p-value
    under uniform phases (Zar's approximation, accurate for large n)."""
    ts = np.asarray(ts_us, dtype=np.int64)
    ts = ts - ts.min()
    periods = np.asarray(periods_us, dtype=np.int64)
    n = ts.size
    z = np.empty(periods.size)
    step = max(1, 4_000_000 // max(1, n))
    for i in range(0, periods.size, step):
        p = periods[i:i + step]
        ph = (ts[None, :] % p[:, None]).astype(np.float64) * (2 * np.pi) / p[:, None]
        c = np.cos(ph).sum(axis=1)
        s = np.sin(ph).sum(axis=1)
        z[i:i + step] = (c * c + s * s) / n
    rn = np.sqrt(z * n)
    pval = np.exp(np.sqrt(1 + 4 * n + 4 * (n * n - rn * rn)) - (1 + 2 * n))
    return z, np.clip(pval, 0.0, 1.0)


# ------------------------------------------------------------------ loading

def load_run(run_dir: Path) -> dict:
    run_dir = Path(run_dir)
    run = {
        "dir": run_dir,
        "meta": json.loads((run_dir / "meta.json").read_text()),
        "orders": pd.read_csv(run_dir / "orders.csv", dtype={"arm": str}),
        "schedule": pd.read_csv(run_dir / "schedule.csv", dtype={"arm": str}),
        "clock": pd.read_csv(run_dir / "clock.csv"),
        "reconcile": (run_dir / "reconcile.txt").read_text() if (run_dir / "reconcile.txt").exists() else "",
    }
    tdir = run_dir / "truth"
    if tdir.exists():
        run["truth"] = {name: pd.read_csv(tdir / f"{name}.csv")
                        for name in ("gateway_in", "engine", "gateway_out")}
    return run


def trial_table(orders: pd.DataFrame, schedule: pd.DataFrame) -> pd.DataFrame:
    """One row per trial: send and response times of its order and its cancel.

    Columns: trial, session_id, warmup, o_planned, o_pre, o_post, o_seq,
    a_recv, a_ts, a_read, x_planned, x_pre, x_seq, c_recv, c_ts, c_read,
    ack_rtt_ns, cancel_rtt_ns.
    """
    warm = schedule[schedule["action"] == "O"].set_index("trial")["warmup"]

    def sends(t):
        s = orders[(orders["dir"] == "send") & (orders["msg_type"] == t)]
        return s.set_index("trial")[["session_id", "planned_ns", "t_pre_ns", "t_post_ns", "client_seq"]]

    def recvs(t):
        r = orders[(orders["dir"] == "recv") & (orders["msg_type"] == t)]
        return r.set_index("trial")[["t_recv_ns", "exchange_ts_ns", "read_id"]]

    o = sends("O").rename(columns={"planned_ns": "o_planned", "t_pre_ns": "o_pre", "t_post_ns": "o_post",
                                   "client_seq": "o_seq"})
    x = sends("X").drop(columns="session_id").rename(
        columns={"planned_ns": "x_planned", "t_pre_ns": "x_pre", "t_post_ns": "x_post", "client_seq": "x_seq"})
    a = recvs("A").rename(columns={"t_recv_ns": "a_recv", "exchange_ts_ns": "a_ts", "read_id": "a_read"})
    c = recvs("C").rename(columns={"t_recv_ns": "c_recv", "exchange_ts_ns": "c_ts", "read_id": "c_read"})
    df = o.join(x).join(a).join(c)
    df.index = df.index.astype(np.int64)
    df["warmup"] = warm.reindex(df.index).astype(bool)
    for col in ("o_planned", "o_pre", "o_post", "o_seq", "x_planned", "x_pre", "x_post", "x_seq",
                "a_recv", "a_ts", "a_read", "c_recv", "c_ts", "c_read"):
        df[col] = df[col].astype(np.int64)
    df["ack_rtt_ns"] = df["a_recv"] - df["o_pre"]
    df["cancel_rtt_ns"] = df["c_recv"] - df["x_pre"]
    return df.reset_index().rename(columns={"index": "trial"})


STAGES = [
    ("probe send -> gateway read", "t_pre", "t_gw_in"),
    ("gateway -> engine start (inbound ring)", "t_gw_in", "t_engine_start"),
    ("matching", "t_engine_start", "t_engine_end"),
    ("engine -> gateway write (outbound ring, encode)", "t_engine_end", "t_gw_out"),
    ("gateway write -> probe read", "t_gw_out", "t_recv"),
]


def stage_table(trials: pd.DataFrame, truth: dict) -> pd.DataFrame:
    """Per-order timestamps along the path, joined from the internal truth log.
    Covers NewOrder -> Ack. Not usable in blind mode."""
    gi = truth["gateway_in"]
    gi = gi[gi["msg_type"] == "O"][["session_id", "client_seq", "msg_id", "t_gw_in_ns"]]
    eng = truth["engine"][["msg_id", "t_engine_start_ns", "t_engine_end_ns"]]
    go = truth["gateway_out"]
    go = go[go["msg_type"] == "A"][["msg_id", "t_gw_out_ns"]]
    df = trials[["trial", "session_id", "o_seq", "o_pre", "a_recv", "warmup"]].merge(
        gi, left_on=["session_id", "o_seq"], right_on=["session_id", "client_seq"], how="inner")
    df = df.merge(eng, on="msg_id").merge(go, on="msg_id")
    out = pd.DataFrame({
        "trial": df["trial"], "warmup": df["warmup"],
        "t_pre": df["o_pre"], "t_gw_in": df["t_gw_in_ns"], "t_engine_start": df["t_engine_start_ns"],
        "t_engine_end": df["t_engine_end_ns"], "t_gw_out": df["t_gw_out_ns"], "t_recv": df["a_recv"],
    })
    for name, a, b in STAGES:
        out[name] = out[b] - out[a]
    out["total"] = out["t_recv"] - out["t_pre"]
    return out


def clock_offset(clock: pd.DataFrame):
    """UTC minus steady clock, from (steady, utc, steady) samples. Returns
    (offset_ns at each sample, sample steady midpoints, max bracket width)."""
    mid = (clock["steady_before_ns"] + clock["steady_after_ns"]) // 2
    off = clock["utc_ns"] - mid
    width = (clock["steady_after_ns"] - clock["steady_before_ns"]).max()
    return off.to_numpy(np.int64), mid.to_numpy(np.int64), int(width)
