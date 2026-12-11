"""Detect micro-batching (behavior (a)) and estimate its interval N from the
probe's own logs. Reads only orders.csv, schedule.csv and probe_meta.json:
never the exchange's truth log or config. Scoring against the truth is done
separately by analysis.score_batching.

Three estimators, each usable alone (keys in estimates.json: phase,
sawtooth, pair; the functions keep the short names e1, e2, e3):

E1 (phase)  Phase clustering of exchange_ts (E0 run). With batching, messages are
    processed just after window boundaries, so exchange_ts modulo N clusters.
    exchange_ts is UTC while the windows run on the exchange's steady clock,
    and the two drift apart (about -15 ppm on the development Mac), so the
    Rayleigh test runs on short segments and their Z values are summed.
    Detection: Bonferroni over every candidate period. The drift is then
    estimated from how the cluster's phase moves between segments, giving N in
    exchange_ts units, and the phase.

E2 (sawtooth)  Round-trip sawtooth (E0 run, probe clock only). An order waits until the
    next boundary, so the round trip rises one-for-one with (boundary - send
    time) and drops at each boundary. Rank-based Fourier test over candidate
    periods; then the phase and the slope of round trip against modelled wait.

E3 (pair)  Pairs a gap delta apart from two sessions (pairs run). Both orders land in
    the same batch with probability 1 - delta/N for delta < N. A pair counts
    as "same batch" when the exchange saw it compressed: exchange_ts
    difference under half the send gap. (Different batches are at least
    floor(delta/N) * N >= delta/2 apart.) Fitted by maximum likelihood, with
    a background rate p0; permutation test for detection.

    python3 -m analysis.batching runs/<set>/<e0_run> [runs/<set>/<pairs_run>] [--out estimates.json]
"""

from __future__ import annotations

import argparse
import json
import math
import sys
from pathlib import Path

import numpy as np
import pandas as pd

ALPHA = 0.01                # family-wise false-detection rate for each estimator
PERIODS_US = np.arange(5, 5001)  # candidate N for E1 and E2 (whole microseconds)
SEG_MAX_US = 1_000_000      # E1 segment length: min(1 s, SEG_PERIODS * N)
SEG_PERIODS = 2000          # keeps the drift within a segment under N/30 at 15 ppm
FUNDAMENTAL_FRACTION = 0.5  # largest significant period with at least this share of the peak effect
# E3 rules, chosen from development runs (seed 7, not part of the sweep) after a
# fixed 10 us "same batch" threshold and a 20 us minimum gap failed there:
SAME_BATCH_FRACTION = 0.5   # same batch: exchange_ts difference < this * measured send gap
PAIR_MIN_GAP_US = 50.0      # below this the exchange often sees pairs compressed even without batching
# Confirmatory rules (DESIGN.md section 9), fixed before the confirmatory sweep:
LATE_US = 10.0              # an order sent more than this after its planned time is dropped
MERGE_US = 5                # timestamps (or sends) within this of the previous kept one are merged
DRIFT_BLOCK_US = 2_000_000  # drift is estimated per block of this length
DRIFT_SEG_PERIODS = 200     # short segments for the drift: unambiguous up to 1 / (2 * 200) = 2500 ppm
PAIR_MIN_GAP_SECONDARY_US = 200.0  # secondary pair analysis (chosen on exploratory data)
N_GRID_E3 = np.exp(np.linspace(np.log(5.0), np.log(20000.0), 1500))
P0_GRID = np.linspace(0.0, 0.3, 61)


# ------------------------------------------------------------------ statistics

def gamma_sf_int(k: int, s: float) -> float:
    """P(Gamma(k, 1) >= s) for integer k >= 1, i.e. P(Poisson(s) <= k - 1)."""
    if s <= 0:
        return 1.0
    i = np.arange(k)
    logs = -s + i * math.log(s) - np.array([math.lgamma(j + 1) for j in i])
    m = logs.max()
    return float(min(1.0, math.exp(m) * np.exp(logs - m).sum()))


def pick_fundamental(periods, significant, effect):
    """Largest significant period whose effect is at least FUNDAMENTAL_FRACTION
    of the largest effect. Divisors of N cluster as well as N itself (and, for
    a sawtooth, with less power); multiples of N do not, so the fundamental
    is the largest strongly clustered period."""
    idx = np.flatnonzero(significant)
    if idx.size == 0:
        return None
    top = effect[idx].max()
    keep = idx[effect[idx] >= FUNDAMENTAL_FRACTION * top]
    return int(periods[keep.max()])


# ------------------------------------------------------------------ E1: exchange_ts phase

def segment_sums(t_us, n_us):
    """Per-segment sums of exp(2 pi i t / N) for candidate n_us, with segment
    length min(SEG_MAX_US, SEG_PERIODS * N). Returns (C, counts) for the
    non-empty segments, in time order, and their segment indices."""
    t = np.asarray(t_us, dtype=np.int64)
    t = t - t.min()
    L = min(SEG_MAX_US, SEG_PERIODS * int(n_us))
    seg = t // L
    ph = (t % n_us).astype(np.float64) * (2 * np.pi / n_us)
    m = int(seg.max()) + 1
    c = np.bincount(seg, np.cos(ph), m) + 1j * np.bincount(seg, np.sin(ph), m)
    cnt = np.bincount(seg, minlength=m)
    nz = cnt > 0
    return c[nz], cnt[nz], np.flatnonzero(nz), L


def e1_scan(t_us, periods=PERIODS_US):
    n = len(t_us)
    stat = np.empty(len(periods))
    pval = np.empty(len(periods))
    effect = np.empty(len(periods))
    for j, p in enumerate(periods):
        c, cnt, _, _ = segment_sums(t_us, int(p))
        z = (np.abs(c) ** 2 / cnt).sum()
        k = len(cnt)
        stat[j] = z
        pval[j] = gamma_sf_int(k, z)
        effect[j] = (z - k) / n
    return stat, pval, effect


def merge_close(t, gap):
    """Sorted t with every value within `gap` of the previous kept value dropped."""
    t = np.sort(np.asarray(t, dtype=np.int64))
    if t.size == 0:
        return t
    keep = [0]
    for i in range(1, t.size):
        if t[i] - t[keep[-1]] > gap:
            keep.append(i)
    return t[np.array(keep)]


def e1_drift_blocks(t_us, n_us, n_boot=1000, seed=12345):
    """Drift that may vary within the run. In each DRIFT_BLOCK_US block, the
    phase advance between consecutive short segments (length
    min(SEG_MAX_US, DRIFT_SEG_PERIODS * N)) gives that block's eps. The run's
    eps is the time-weighted mean over blocks (= the average window length);
    the interval is a bootstrap over blocks. Returns (eps, ci, per-block eps,
    first block's eps)."""
    t = np.asarray(t_us, dtype=np.int64)
    t0 = int(t.min())
    L = min(SEG_MAX_US, DRIFT_SEG_PERIODS * int(n_us))
    seg = (t - t0) // L
    ph = (t % n_us).astype(np.float64) * (2 * np.pi / n_us)
    m = int(seg.max()) + 1
    c = np.bincount(seg, np.cos(ph), m) + 1j * np.bincount(seg, np.sin(ph), m)
    prod = c[1:] * np.conj(c[:-1])                      # advance from segment s-1 to s
    blk = (np.arange(1, m) * L) // DRIFT_BLOCK_US
    nb = int(blk.max()) + 1
    sums = np.bincount(blk, prod.real, nb) + 1j * np.bincount(blk, prod.imag, nb)
    ok = np.abs(sums) > 0
    to_eps = n_us / (2 * np.pi * L)
    eps_b = np.angle(sums[ok]) * to_eps
    w = np.bincount(blk, minlength=nb)[ok].astype(float)  # segment pairs per block ~ time covered
    eps = float(np.average(eps_b, weights=w))
    rng = np.random.default_rng(seed)
    boots = []
    for _ in range(n_boot):
        i = rng.integers(0, len(eps_b), len(eps_b))
        boots.append(np.average(eps_b[i], weights=w[i]))
    return eps, (float(np.quantile(boots, 0.025)), float(np.quantile(boots, 0.975))), eps_b, float(eps_b[0])


def e1_phase(t_us, period_us, t_ref_us):
    """Cluster phase in [0, period): timestamps fall near t_ref + phase + k * period."""
    x = (np.asarray(t_us, dtype=np.float64) - t_ref_us) * (2 * np.pi / period_us)
    ang = np.angle(np.exp(1j * x).sum())
    return float((ang % (2 * np.pi)) * period_us / (2 * np.pi))


def estimate_e1(t_us):
    t_us = np.asarray(t_us, dtype=np.int64)
    stat, pval, effect = e1_scan(t_us)
    thresh = ALPHA / len(PERIODS_US)
    sig = pval < thresh
    out = {"n_timestamps": int(len(t_us)), "candidates": f"{PERIODS_US[0]}-{PERIODS_US[-1]} us",
           "p_threshold": thresh, "min_p": float(pval.min()),
           "best_effect_period_us": int(PERIODS_US[np.argmax(effect)]), "n_significant": int(sig.sum())}
    n_hat = pick_fundamental(PERIODS_US, sig, effect)
    out["detected"] = n_hat is not None
    if n_hat is None:
        return out
    eps, (lo, hi), eps_b, eps_first = e1_drift_blocks(t_us, n_hat)
    period = n_hat * (1 + eps)
    t_ref = int(t_us.min())
    first = t_us[t_us < t_ref + DRIFT_BLOCK_US]
    out.update({
        "n_hat_grid_us": n_hat,
        "drift_ppm": eps * 1e6, "drift_ci_ppm": [lo * 1e6, hi * 1e6],
        "drift_block_ppm_range": [float(eps_b.min() * 1e6), float(eps_b.max() * 1e6)],
        "drift_blocks": int(len(eps_b)),
        "n_hat_us": period, "n_ci_us": [n_hat * (1 + lo), n_hat * (1 + hi)],
        "t_span_utc_us": [t_ref, int(t_us.max())],
        "phase_ref_utc_us": t_ref, "phase_block_us": DRIFT_BLOCK_US,
        "phase_us": e1_phase(first, n_hat * (1 + eps_first), t_ref),
        "p_value": float(pval[PERIODS_US == n_hat][0]),
        "effect": float(effect[PERIODS_US == n_hat][0]),
    })
    return out


# ------------------------------------------------------------------ E2: round-trip sawtooth

def e2_scan(t_ns, rtt, periods=PERIODS_US):
    """Rank-based first-harmonic test of round trip against send phase.
    u = centred ranks (variance 1/12); under no relation 12|sum u e^{i theta}|^2 / n ~ Exp(1)."""
    t = np.asarray(t_ns, dtype=np.int64)
    t = t - t.min()
    n = len(t)
    u = (pd.Series(rtt).rank(method="average").to_numpy() - 0.5) / n - 0.5
    z = np.empty(len(periods))
    for j, p in enumerate(periods):
        pn = int(p) * 1000
        ph = (t % pn).astype(np.float64) * (2 * np.pi / pn)
        s = complex((u * np.cos(ph)).sum(), (u * np.sin(ph)).sum())
        z[j] = 12 * abs(s) ** 2 / n
    return z, np.exp(-z), z / n


def e2_fit(t_ns, rtt_us, n_us, n_bins=20, n_phase=400, n_boot=500, seed=12345):
    """Phase and slope of the sawtooth at period n_us. wait(phi) = (phi - t) mod N
    is the modelled time to the next boundary; phi maximises the rank
    correlation of round trip with wait. The slope is an OLS fit of the
    per-bin median round trip on the bin centre: 1 if the round trip rises
    one-for-one with the wait."""
    t = (np.asarray(t_ns, dtype=np.int64) - int(np.min(t_ns))) % (n_us * 1000)
    t_us = t.astype(np.float64) / 1000.0
    r = pd.Series(rtt_us).rank().to_numpy()
    r = (r - r.mean()) / r.std()
    phis = np.linspace(0, n_us, n_phase, endpoint=False)
    best, best_phi = -np.inf, 0.0
    for phi in phis:
        w = (phi - t_us) % n_us
        c = np.dot((w - w.mean()) / w.std(), r) / len(r)
        if c > best:
            best, best_phi = c, phi
    w = (best_phi - t_us) % n_us
    edges = np.linspace(0, n_us, n_bins + 1)
    b = np.clip(np.digitize(w, edges) - 1, 0, n_bins - 1)
    centres = (edges[:-1] + edges[1:]) / 2
    rtt_us = np.asarray(rtt_us, dtype=np.float64)

    def slope(idx):
        med = np.array([np.median(rtt_us[idx][b[idx] == k]) if np.any(b[idx] == k) else np.nan
                        for k in range(n_bins)])
        ok = ~np.isnan(med)
        return float(np.polyfit(centres[ok], med[ok], 1)[0]), med

    s, med = slope(np.arange(len(t)))
    rng = np.random.default_rng(seed)
    boots = [slope(rng.integers(0, len(t), len(t)))[0] for _ in range(n_boot)]
    return {"phase_us": float(best_phi), "rank_corr": float(best), "slope": s,
            "slope_ci": [float(np.quantile(boots, 0.025)), float(np.quantile(boots, 0.975))],
            "bin_centres_us": centres.tolist(), "bin_median_rtt_us": med.tolist()}


def estimate_e2(t_ns, rtt_ns):
    z, pval, power = e2_scan(t_ns, rtt_ns)
    thresh = ALPHA / len(PERIODS_US)
    sig = pval < thresh
    out = {"n_trials": int(len(t_ns)), "candidates": f"{PERIODS_US[0]}-{PERIODS_US[-1]} us",
           "p_threshold": thresh, "min_p": float(pval.min()),
           "best_power_period_us": int(PERIODS_US[np.argmax(power)]), "n_significant": int(sig.sum())}
    n_hat = pick_fundamental(PERIODS_US, sig, power)
    out["detected"] = n_hat is not None
    if n_hat is None:
        return out
    fit = e2_fit(t_ns, np.asarray(rtt_ns) / 1000.0, n_hat)
    out.update({"n_hat_us": n_hat, "p_value": float(pval[PERIODS_US == n_hat][0]),
                "phase_ref_steady_ns": int(np.min(t_ns)), **fit})
    return out


# ------------------------------------------------------------------ E3: pairs

def e3_loglik(k, n, d):
    """Log-likelihood over (N grid x p0 grid) of P(same | delta) =
    p0 + (1 - p0) * max(0, 1 - delta / N), from per-bin counts."""
    core = np.clip(1 - d[None, :] / N_GRID_E3[:, None], 0, 1)                  # (N, bins)
    p = P0_GRID[None, :, None] + (1 - P0_GRID[None, :, None]) * core[:, None, :]  # (N, p0, bins)
    p = np.clip(p, 1e-9, 1 - 1e-9)
    return (k * np.log(p) + (n - k) * np.log1p(-p)).sum(axis=2)


def e3_fit(same, bin_idx, d_bins):
    nb = len(d_bins)
    k = np.bincount(bin_idx, same.astype(float), nb)
    n = np.bincount(bin_idx, minlength=nb).astype(float)
    ll = e3_loglik(k, n, d_bins)
    i, j = np.unravel_index(np.argmax(ll), ll.shape)
    p_hat = np.clip(k.sum() / n.sum(), 1e-9, 1 - 1e-9)
    ll0 = float((k.sum() * np.log(p_hat) + (n.sum() - k.sum()) * np.log1p(-p_hat)))
    # M0 (constant rate) is nested in M1 up to the p0 grid's resolution, so clamp at 0.
    return float(N_GRID_E3[i]), float(P0_GRID[j]), max(0.0, 2 * (float(ll[i, j]) - ll0)), k, n


def estimate_e3(delta_plan_ns, delta_meas_ns, dts_ns, n_perm=200, n_boot=300, seed=12345, min_gap_us=None):
    min_gap = PAIR_MIN_GAP_US if min_gap_us is None else min_gap_us
    delta_meas_us = np.asarray(delta_meas_ns) / 1000.0
    dts_us = np.abs(np.asarray(dts_ns)) / 1000.0
    keep = (delta_meas_us >= min_gap) & (np.asarray(delta_plan_ns) / 1000.0 >= min_gap)
    plan = np.asarray(delta_plan_ns)[keep]
    same = dts_us[keep] < SAME_BATCH_FRACTION * delta_meas_us[keep]
    levels, bin_idx = np.unique(plan, return_inverse=True)
    d_bins = np.array([delta_meas_us[keep][bin_idx == b].mean() for b in range(len(levels))])
    n_hat, p0, lr, k, n = e3_fit(same, bin_idx, d_bins)
    rng = np.random.default_rng(seed)
    perm = np.array([e3_fit(rng.permutation(same), bin_idx, d_bins)[2] for _ in range(n_perm)])
    p_value = (1 + int((perm >= lr).sum())) / (1 + n_perm)
    out = {"n_pairs": int(keep.sum()), "n_pairs_excluded_close": int((~keep).sum()),
           "same_batch_fraction": SAME_BATCH_FRACTION, "min_gap_us": min_gap,
           "bins": [{"delta_us": float(d), "pairs": int(nn), "same": int(kk)} for d, nn, kk in zip(d_bins, n, k)],
           "lr_stat": lr, "p_value": p_value, "p_threshold": ALPHA, "detected": bool(p_value < ALPHA),
           "n_fit_us": n_hat, "p0": p0}
    if out["detected"]:
        boots = []
        for _ in range(n_boot):
            idx = rng.integers(0, len(same), len(same))
            boots.append(e3_fit(same[idx], bin_idx[idx], d_bins)[0])
        out.update({"n_hat_us": n_hat, "n_ci_us": [float(np.quantile(boots, 0.025)),
                                                   float(np.quantile(boots, 0.975))]})
    return out


# ------------------------------------------------------------------ run-level wrappers (probe files only)

def _probe_frames(run_dir: Path):
    run_dir = Path(run_dir)
    orders = pd.read_csv(run_dir / "orders.csv", dtype={"arm": str})
    sched = pd.read_csv(run_dir / "schedule.csv", dtype={"arm": str})
    meta = json.loads((run_dir / "probe_meta.json").read_text())
    so = orders[(orders["dir"] == "send") & (orders["msg_type"] == "O")].set_index("trial")
    ack = orders[(orders["dir"] == "recv") & (orders["msg_type"] == "A")].set_index("trial")
    warm = sched[sched["action"] == "O"].set_index("trial")
    # usable = sent (not skipped by the probe) and not late
    late = (so["t_pre_ns"] - so["planned_ns"]) > LATE_US * 1000
    usable = pd.Series(False, index=warm.index)
    usable.loc[so.index[~late.to_numpy()]] = True
    return meta, so, ack, warm, usable


def from_e0_run(run_dir: Path) -> dict:
    meta, so, ack, warm, usable = _probe_frames(run_dir)
    trials = warm.index[~warm["warmup"].astype(bool).to_numpy() & usable.to_numpy()]
    t_pre = so.loc[trials, "t_pre_ns"].to_numpy(np.int64)
    rtt = ack.loc[trials, "t_recv_ns"].to_numpy(np.int64) - t_pre
    ts_us = merge_close(ack.loc[trials, "exchange_ts_ns"].to_numpy(np.int64) // 1000, MERGE_US)
    order = np.argsort(t_pre, kind="stable")
    kept = set(merge_close(t_pre, MERGE_US * 1000).tolist())
    idx, seen = [], set()
    for i in order:
        if t_pre[i] in kept and t_pre[i] not in seen:
            idx.append(i)
            seen.add(t_pre[i])
    idx = np.array(idx, dtype=np.int64)
    n_measured = int((~warm["warmup"].astype(bool)).sum())
    return {"run": Path(run_dir).name, "experiment": meta["experiment"],
            "orders_measured": n_measured, "orders_dropped_skipped_or_late": n_measured - len(trials),
            "acks_after_merge": int(len(ts_us)), "sends_after_merge": int(len(idx)),
            "phase": estimate_e1(ts_us), "sawtooth": estimate_e2(t_pre[idx], rtt[idx])}


def pair_table(run_dir: Path) -> pd.DataFrame:
    meta, so, ack, warm, usable = _probe_frames(run_dir)
    k = np.arange(len(warm) // 2)
    a, b = 2 * k, 2 * k + 1
    sent = np.isin(a, so.index) & np.isin(b, so.index)
    k, a, b = k[sent], a[sent], b[sent]
    return pd.DataFrame({
        "pair": k,
        "warmup": warm.loc[a, "warmup"].astype(bool).to_numpy(),
        "usable": usable.loc[a].to_numpy() & usable.loc[b].to_numpy(),
        "delta_plan_ns": warm.loc[b, "planned_ns"].to_numpy() - warm.loc[a, "planned_ns"].to_numpy(),
        "delta_meas_ns": so.loc[b, "t_pre_ns"].to_numpy() - so.loc[a, "t_pre_ns"].to_numpy(),
        "dts_ns": ack.loc[b, "exchange_ts_ns"].to_numpy() - ack.loc[a, "exchange_ts_ns"].to_numpy(),
    })


def from_pairs_run(run_dir: Path) -> dict:
    _, _, _, warm, _ = _probe_frames(run_dir)
    n_pairs = int((~warm["warmup"].astype(bool)).sum()) // 2
    p = pair_table(run_dir)
    p = p[~p["warmup"] & p["usable"]]
    args = (p["delta_plan_ns"], p["delta_meas_ns"], p["dts_ns"])
    return {"run": Path(run_dir).name, "pairs_measured": n_pairs, "pairs_dropped_skipped_or_late": n_pairs - len(p),
            "pair": estimate_e3(*args), "pair_gap200": estimate_e3(*args, min_gap_us=PAIR_MIN_GAP_SECONDARY_US)}


def main() -> int:
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("e0_run")
    ap.add_argument("pairs_run", nargs="?")
    ap.add_argument("--out", help="write estimates.json here (default: print)")
    args = ap.parse_args()
    est = {"e0_run": from_e0_run(Path(args.e0_run))}
    if args.pairs_run:
        est["pairs_run"] = from_pairs_run(Path(args.pairs_run))
    text = json.dumps(est, indent=2) + "\n"
    if args.out:
        Path(args.out).write_text(text)
    else:
        print(text, end="")
    return 0


if __name__ == "__main__":
    sys.exit(main())
