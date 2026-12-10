"""Milestone 4 report: detecting micro-batching and estimating N.

    python -m analysis.report_batching runs/<set>_batching [--extra-controls runs/<baseline set>] [--out reports]

Estimates come from analysis.batching (probe files only) and are cached as
<set>/estimates/<label>.json; scores come from analysis.score_batching (the
only code here that reads configs and truth logs). Every number in the report
is computed from the run directories.
"""

from __future__ import annotations

import argparse
import json
import shlex
import sys
from collections import defaultdict
from pathlib import Path

import matplotlib

matplotlib.use("Agg")
import matplotlib.pyplot as plt  # noqa: E402
import numpy as np  # noqa: E402

from analysis import batching, score_batching  # noqa: E402
from analysis.report_baseline import AXIS, INK, INK2, SERIES, md_table, style  # noqa: E402

REPO = Path(__file__).resolve().parent.parent
EST_NAMES = [("phase", "phase (exchange_ts)"), ("sawtooth", "sawtooth (round trip)"), ("pair", "pair (same batch)")]


def conditions(set_dir: Path):
    """label -> {'e0': run_dir, 'pairs': run_dir, 'meta': meta of the E0 run}."""
    out = defaultdict(dict)
    for d in sorted(p for p in set_dir.iterdir() if (p / "meta.json").exists()):
        m = json.loads((d / "meta.json").read_text())
        key = "e0" if m["experiment"] == "baseline" else "pairs"
        out[m["label"]][key] = d
        if key == "e0":
            out[m["label"]]["meta"] = m
    return dict(out)


def cached_estimates(set_dir: Path, label: str, cond: dict) -> dict:
    path = set_dir / "estimates" / f"{label}.json"
    if path.exists():
        return json.loads(path.read_text())
    est = {"e0_run": batching.from_e0_run(cond["e0"])}
    if "pairs" in cond:
        est["pairs_run"] = batching.from_pairs_run(cond["pairs"])
    path.parent.mkdir(exist_ok=True)
    path.write_text(json.dumps(est, indent=2) + "\n")
    return est


def sort_key(label: str):
    n = label.split("_")[0]
    return (n == "off", int(n[1:]) if n != "off" else 0, label)


def yes(b) -> str:
    return "yes" if b else "**no**"


def fmt_ci(ci, digits=1) -> str:
    return f"[{ci[0]:.{digits}f}, {ci[1]:.{digits}f}]"


def diagnosis(set_dir: Path, conds: dict, labels, est, extra_dirs, sc_all) -> list[str]:
    """Section 7: why the controls produced false detections and the pair
    estimator was biased. Computed after the sweep, from the same runs."""
    import pandas as pd
    md = ["## 7. Diagnosis after the sweep (not part of the pre-set analysis)\n"]
    md.append("Everything in this section was computed after the results above were seen, to explain them. It "
              "changes none of the results above.\n")

    def e0_frames(d):
        o = pd.read_csv(d / "orders.csv")
        sc = pd.read_csv(d / "schedule.csv")
        w = sc[sc["action"] == "O"].set_index("trial")
        tr = w.index[~w["warmup"].astype(bool)]
        a = o[(o["dir"] == "recv") & (o["msg_type"] == "A")].set_index("trial").loc[tr]
        so = o[(o["dir"] == "send") & (o["msg_type"] == "O")].set_index("trial").loc[tr]
        return a, so

    seg_pts = []
    for l in labels:
        if l.startswith("off"):
            a, _ = e0_frames(conds[l]["e0"])
            t = a["exchange_ts_ns"].to_numpy(np.int64) // 1000
            seg_pts.append((len(t), np.median(np.bincount((t - t.min()) // batching.SEG_MAX_US))))
    ratio = np.median([n / m for n, m in seg_pts]) if seg_pts else float("nan")
    md.append("**1. Bursts, not periodicity, set off the phase and sawtooth tests on the controls.** The E0 "
              "schedule is open loop: when the probe's sender thread is preempted it sends every overdue order as "
              "soon as it resumes, so orders leave in bursts. Bursts reach the exchange together and get nearly "
              "equal `exchange_ts`. Under the null hypothesis the timestamps are independent; a burst of m "
              "messages adds about m² / (points in the segment) to a segment's Rayleigh statistic at every "
              f"candidate period, about {ratio:.0f}× more than in a whole-run scan of the same data (whole-run "
              "points over points in a 1 s segment, median over the controls). The baseline "
              "report's whole-run scan flagged no run; this milestone's segment scan flags most of the same kind "
              "of runs. For the sawtooth test the likely cause is the same kind: round trips are correlated over "
              "a stall, which breaks its independence assumption (not tested directly).\n")
    P = np.arange(5, 2001)
    th = batching.ALPHA / len(P)
    rows = []
    ctrl_dirs = [conds[l]["e0"] for l in labels if l.startswith("off")] + list(extra_dirs)
    for d in ctrl_dirs:
        a, so = e0_frames(d)
        ts = np.sort(a["exchange_ts_ns"].to_numpy()) / 1e3
        sent = so["t_pre_ns"].to_numpy() / 1e3
        order = np.argsort(sent)
        gs = np.diff(sent[order])
        ga = np.diff(a["exchange_ts_ns"].to_numpy()[order] / 1e3)
        _, p1, _ = batching.e1_scan(a["exchange_ts_ns"].to_numpy(np.int64) // 1000, P)
        _, p2, _ = batching.e2_scan(so["t_pre_ns"].to_numpy(np.int64),
                                    (a["t_recv_ns"] - so["t_pre_ns"]).to_numpy(), P)
        rows.append([d.name, f"{len(gs) * (1 - np.exp(-5 / 2000)):.0f}", str(int((gs <= 5).sum())),
                     str(int(((np.abs(ga) <= 5) & (gs >= 50)).sum())), str(int((p1 < th).sum())),
                     str(int((p2 < th).sum()))])
    md.append(md_table(["Control run (E0)", "Order pairs sent ≤ 5 µs apart, expected if independent",
                        "observed", "Acks ≤ 5 µs apart though sent ≥ 50 µs apart", "phase: significant periods "
                        "in 5–2000 µs", "sawtooth: same"], rows) + "\n")
    md.append("The last two columns re-scan only 5–2000 µs (the baseline report's range). Most false detections "
              "above were at periods of 2–5 ms, but restricting the range would not have removed them: most "
              "controls still have significant periods inside it.\n")

    lab = next((l for l in labels if l.startswith("N100_r3")), None)
    if lab:
        b = pd.read_csv(conds[lab]["e0"] / "truth" / "batches.csv")
        t = (b["t_start_ns"] - b["t_start_ns"].iloc[0]).to_numpy() / 1e9
        r = ((b["utc_start_ns"] - b["utc_start_ns"].iloc[0]) - (b["t_start_ns"] - b["t_start_ns"].iloc[0])).to_numpy() / 1e3
        first = t <= 4.0
        last = t >= t[-1] - 4.0
        rate = lambda m: np.polyfit(t[m], r[m], 1)[0]  # us per s = ppm
        others = [sc_all[l]["truth"]["utc_rate"] for l in labels if l in sc_all and "truth" in sc_all[l] and l != lab]
        others_ppm = [(x - 1) * 1e6 for x in others]
        md.append(f"**2. The one phase miss (N100_r3) ran while the system clock was being slewed.** Over that run "
                  f"UTC gained {r[-1] / 1000:.1f} ms on the steady clock, at {rate(first):.0f} ppm in the first 4 s "
                  f"and {rate(last):.0f} ppm in the last 4 s (the other batching runs' average rates: "
                  f"{min(others_ppm):.1f} to {max(others_ppm):.1f} ppm). The estimator "
                  "assumes a constant rate, so its interval is for an average rate that the scorer's straight-line "
                  "fit does not match. The window length itself was found (100 µs on the grid).\n")

    fd = [est[l]["pairs_run"]["pair"]["n_hat_us"] for l in labels
          if l.startswith("off") and est[l]["pairs_run"]["pair"]["detected"]] or [float("nan")]
    bias = [est[l]["pairs_run"]["pair"]["n_hat_us"] / int(l.split("_")[0][1:]) for l in labels
            if not l.startswith("off") and 100 <= int(l.split("_")[0][1:]) <= 500
            and est[l]["pairs_run"]["pair"]["detected"]] or [float("nan")]
    md.append("**3. The pair estimator: the exchange sees some pairs closer together than they were sent.** The "
              "model assumes the exchange receives a pair `δ` apart. When the first order is held up (a sender "
              "stall, or the gateway), the second catches up, so pairs look compressed without sharing a batch, "
              "and look like the same batch at gaps where they shouldn't. With batching off this gives false "
              f"detections at a fitted N of {min(fd):.0f}–{max(fd):.0f} µs; with batching on it pushes N̂ up "
              f"(median N̂/N over N = 100–500 µs: {np.median(bias):.2f}). Compressed share in "
              "each control's smallest gaps (from the estimates above):\n")
    rows = []
    for l in labels:
        if not l.startswith("off"):
            continue
        bins = est[l]["pairs_run"]["pair"]["bins"]
        rows.append([l] + [f"{b['same']}/{b['pairs']}" for b in bins[:4]])
    first_bins = est[labels[0]]["pairs_run"]["pair"]["bins"][:4]
    md.append(md_table(["Control"] + [f"gap {b['delta_us']:.0f} µs" for b in first_bins], rows) + "\n")
    md.append("The 50 µs minimum gap was chosen on one development control where no pair at 50 µs or more was "
              "compressed; across these six controls it was not enough.\n")
    return md


def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("set_dir")
    ap.add_argument("--extra-controls", help="an E0 run set with batching off (phase and sawtooth only)")
    ap.add_argument("--out", default=str(REPO / "reports"))
    args = ap.parse_args()
    set_dir = Path(args.set_dir).resolve()
    out_dir = Path(args.out)
    img_dir = out_dir / "img"
    img_dir.mkdir(parents=True, exist_ok=True)

    conds = conditions(set_dir)
    labels = sorted(conds, key=sort_key)
    est, sc = {}, {}
    for lab in labels:
        est[lab] = cached_estimates(set_dir, lab, conds[lab])
        sc[lab] = score_batching.score(conds[lab]["e0"], conds[lab].get("pairs"), est[lab], REPO)
    extra = []
    if args.extra_controls:
        xdir = Path(args.extra_controls).resolve()
        for d in sorted(p for p in xdir.iterdir() if (p / "meta.json").exists()):
            path = set_dir / "estimates" / f"extra_{d.name}.json"
            if path.exists():
                e = json.loads(path.read_text())
            else:
                e = {"e0_run": batching.from_e0_run(d)}
                path.write_text(json.dumps(e, indent=2) + "\n")
            extra.append((d, e, score_batching.score(d, None, e, REPO)))

    metas = [conds[l]["meta"] for l in labels] + [json.loads((p / "meta.json").read_text())
                                                   for l in labels for p in [conds[l]["pairs"]]]
    md = ["# Milestone 4: micro-batching (behavior (a))\n"]
    md.append("Can a participant who sees only its own messages tell that the exchange processes orders in "
              "micro-batches, and measure the batch interval N? Three estimators, each using only the probe's "
              "logs, were run against exchanges batching at eight intervals and against exchanges with batching "
              "off. Scoring against the exchange's config and truth log is done by separate code "
              "(`analysis/score_batching.py`). Methods: DESIGN.md section 9.\n")
    md.append("## Setup and provenance\n")
    cmd = metas[0].get("command", "")
    md.append(f"- Runs: `{cmd}` → `runs/{set_dir.name}/`")
    md.append(f"- Report: `make report EXP=batching RUNSET=runs/{set_dir.name}"
              + (f" CTRLSET=runs/{Path(args.extra_controls).resolve().name}" if args.extra_controls else "") + "`")
    gits = sorted({(m["git_commit"][:7], m["git_dirty"]) for m in metas})
    md.append("- Code: " + ", ".join(f"commit `{g}`" + (" (dirty)" if d else "") for g, d in gits))
    md.append(f"- Machine: {metas[0]['cpu']}, {metas[0]['platform']}; power: "
              + ", ".join(sorted({m['power_source'] for m in metas})) + "; Low Power Mode: "
              + ", ".join(sorted({m['low_power_mode'] for m in metas})) + "; sleep prevented: "
              + ", ".join(sorted({str(m['sleep_prevented']).lower() for m in metas})))
    started = sorted(m["started_utc"] for m in metas)
    md.append(f"- {len(labels)} conditions, {2 * len(labels)} runs, {started[0]} to {started[-1]} UTC, in a "
              "shuffled order. Each condition is one E0 run (20,000 trials, first 500 excluded) and one pairs run "
              "(20 gaps from 1 µs to 4 ms × 200 pairs, first 50 pairs excluded), each against a fresh exchange. "
              "Replicate r uses the same seed for every N.")
    rec_ok = all("overall: PASS" in (p / "reconcile.txt").read_text()
                 for l in labels for p in (conds[l]["e0"], conds[l]["pairs"]))
    md.append(f"- Every run reconciled against the truth log, including the check that each message was "
              f"dequeued inside its batch's window and processed after its boundary: {'yes' if rec_ok else 'NO'}.\n")

    # ---------------------------------------------------------------- summary
    md.append("## 1. Summary\n")
    md.append("Per configured N: in how many replicates each estimator detected batching, and how often its "
              "estimate of N was right. *Right* means: **phase**, the 95% interval covers the true window length "
              "in `exchange_ts` units (N times the UTC/steady clock rate over the run); **sawtooth**, the 1 µs "
              "grid estimate equals N; **pair**, the 95% interval covers N. For the controls the columns count "
              "false detections.\n")
    by_n = defaultdict(list)
    for lab in labels:
        by_n[lab.split("_")[0]].append(lab)
    rows = []
    for key, labs in by_n.items():
        cells = [key[1:] if key != "off" else "off (control)", str(len(labs))]
        for name, _ in EST_NAMES:
            det = sum(est[l]["e0_run" if name != "pair" else "pairs_run"][name]["detected"] for l in labs)
            if key == "off":
                cells.append(f"{det} false detections")
                continue
            if name == "phase":
                right = sum(bool(sc[l]["phase"].get("covers")) for l in labs)
            elif name == "sawtooth":
                right = sum(bool(sc[l]["sawtooth"].get("exact")) for l in labs)
            else:
                right = sum(bool(sc[l]["pair"].get("covers")) for l in labs)
            cells.append(f"{det}/{len(labs)} detected, {right} right")
        rows.append(cells)
    md.append(md_table(["N (µs)", "Runs"] + [n for _, n in EST_NAMES], rows) + "\n")
    if extra:
        fd_p = sum(e["e0_run"]["phase"]["detected"] for _, e, _ in extra)
        fd_s = sum(e["e0_run"]["sawtooth"]["detected"] for _, e, _ in extra)
        md.append(f"Extra controls: the {len(extra)} E0 runs of the baseline report (`runs/{Path(args.extra_controls).resolve().name}`, "
                  f"batching off, made before this milestone's code). False detections: phase {fd_p}, sawtooth "
                  f"{fd_s} (the pair estimator needs a pairs run).\n")

    # detection floor
    md.append("**Detection floor** (smallest N from which every replicate at that N and every larger N is "
              "detected and right):\n")
    ns = sorted(int(k[1:]) for k in by_n if k != "off")
    for name, title in EST_NAMES:
        ok_n = []
        for n in ns:
            labs = by_n[f"N{n}"]
            e_key = "e0_run" if name != "pair" else "pairs_run"
            good = all(est[l][e_key][name]["detected"] for l in labs) and all(
                bool(sc[l][name].get("covers" if name != "sawtooth" else "exact")) for l in labs)
            ok_n.append(good)
        floor = next((ns[i] for i in range(len(ns)) if all(ok_n[i:])), None)
        md.append(f"- {title}: " + (f"{floor} µs" if floor is not None else "none in the tested range")
                  + (f" (failures at: {', '.join(str(n) for n, g in zip(ns, ok_n) if not g)} µs)"
                     if not all(ok_n) else ""))
    md.append("")

    # ---------------------------------------------------------------- per-run tables
    md.append("## 2. Every run\n")
    md.append("### phase: clustering of `exchange_ts`\n")
    md.append("N̂ and its interval are in `exchange_ts` (UTC) µs; the target is N × (UTC/steady rate). The drift "
              "columns compare the estimator's clock drift with the one measured from the truth log.\n")
    rows = []
    for lab in labels:
        e, s = est[lab]["e0_run"]["phase"], sc[lab]["phase"]
        if not e["detected"]:
            rows.append([lab, "no", "", "", "", "", "", f"{e['min_p']:.2g}"])
            continue
        rows.append([lab, "yes", f"{e['n_hat_us']:.5f}", fmt_ci(e["n_ci_us"], 5),
                     f"{sc[lab]['truth']['n_utc_us']:.5f}" if "truth" in sc[lab] else "– (off)",
                     yes(s.get("covers")) if "covers" in s else "",
                     f"{e['drift_ppm']:.2f} / {s['drift_ppm_true']:.2f}" if "drift_ppm_true" in s else
                     f"{e['drift_ppm']:.2f} / –",
                     f"{e['p_value']:.2g}"])
    md.append(md_table(["Condition", "Detected", "N̂", "95% CI", "Target", "Covers", "Drift ppm est / true",
                        "p (or min p)"], rows) + "\n")

    md.append("### sawtooth: round trip against send phase\n")
    md.append("N̂ on a 1 µs grid. Slope: median round trip against modelled wait to the next boundary (1 = the "
              "round trip rises one-for-one with the wait). Phase offset: true boundary phase minus the "
              "estimated one, on the probe's clock; it estimates the time from `send()` to the engine taking "
              "the message, and wraps when that exceeds N.\n")
    rows = []
    for lab in labels:
        e, s = est[lab]["e0_run"]["sawtooth"], sc[lab]["sawtooth"]
        if not e["detected"]:
            rows.append([lab, "no", "", "", "", f"{e['min_p']:.2g}"])
            continue
        rows.append([lab, "yes", f"{e['n_hat_us']}" + ("" if s.get("exact", True) else " **(wrong)**"),
                     f"{e['slope']:.3f} {fmt_ci(e['slope_ci'], 3)}",
                     f"{s['phase_offset_us']:.1f}" if "phase_offset_us" in s else "", f"{e['p_value']:.2g}"])
    md.append(md_table(["Condition", "Detected", "N̂ (µs)", "Slope [95% CI]", "Phase offset (µs)", "p (or min p)"],
                       rows) + "\n")

    md.append("### pair: same-batch rate against gap\n")
    md.append("Pairs with a gap of at least 50 µs; p is a permutation p-value (200 permutations, so the smallest "
              "possible is 0.005). p0 is the fitted background rate of compressed pairs.\n")
    rows = []
    for lab in labels:
        e, s = est[lab]["pairs_run"]["pair"], sc[lab].get("pair", {})
        if not e["detected"]:
            rows.append([lab, "no", "", "", "", f"{e['p0']:.3f}", f"{e['p_value']:.3f}"])
            continue
        rows.append([lab, "yes", f"{e['n_hat_us']:.1f}", fmt_ci(e["n_ci_us"]),
                     yes(s.get("covers")) if "covers" in s else "", f"{e['p0']:.3f}", f"{e['p_value']:.3f}"])
    md.append(md_table(["Condition", "Detected", "N̂ (µs)", "95% CI", "Covers N", "p0", "p"], rows) + "\n")

    # ---------------------------------------------------------------- agreement and spread
    md.append("## 3. Do the estimators agree, and is the spread between runs inside the intervals?\n")
    rows = []
    for n in ns:
        labs = by_n[f"N{n}"]
        ph = [est[l]["e0_run"]["phase"].get("n_hat_us") for l in labs]
        sw = [est[l]["e0_run"]["sawtooth"].get("n_hat_us") for l in labs]
        pr = [est[l]["pairs_run"]["pair"].get("n_hat_us") for l in labs]
        ph_ok = [p for p in ph if p is not None]
        ci_w = [est[l]["e0_run"]["phase"]["n_ci_us"][1] - est[l]["e0_run"]["phase"]["n_ci_us"][0]
                for l in labs if est[l]["e0_run"]["phase"]["detected"]]
        pr_ok = [p for p in pr if p is not None]
        pr_w = [est[l]["pairs_run"]["pair"]["n_ci_us"][1] - est[l]["pairs_run"]["pair"]["n_ci_us"][0]
                for l in labs if est[l]["pairs_run"]["pair"]["detected"]]
        rows.append([str(n),
                     ", ".join(f"{p:.4f}" if p is not None else "–" for p in ph),
                     f"{np.ptp(ph_ok):.4f} / {np.median(ci_w):.4f}" if len(ph_ok) > 1 else "–",
                     ", ".join(str(p) if p is not None else "–" for p in sw),
                     ", ".join(f"{p:.0f}" if p is not None else "–" for p in pr),
                     f"{np.ptp(pr_ok):.0f} / {np.median(pr_w):.0f}" if len(pr_ok) > 1 else "–"])
    md.append(md_table(["N (µs)", "phase N̂ per run", "phase: range across runs / median CI width",
                        "sawtooth N̂ per run", "pair N̂ per run", "pair: range / median CI width"], rows) + "\n")
    md.append("The phase estimates differ between runs by the clock drift, which itself changes between runs (see "
              "the drift columns above); each run's interval is for that run's own UTC/steady rate, so a range "
              "across runs wider than one interval is expected and is not a miscalibration.\n")

    # ---------------------------------------------------------------- figures
    def pick(n, r=1):
        lab = f"N{n}_r{r}"
        return lab if lab in conds else None

    # Figure 1: accuracy per estimator
    fig, axes = plt.subplots(1, 3, figsize=(12, 3.8), dpi=110)
    for ax, (name, title) in zip(axes, EST_NAMES):
        style(ax)
        xs, ys, miss = [], [], []
        for n in ns:
            for i, l in enumerate(by_n[f"N{n}"]):
                e = est[l]["e0_run" if name != "pair" else "pairs_run"][name]
                jitter = 1 + 0.06 * (i - 1)
                if e["detected"]:
                    target = sc[l]["truth"]["n_utc_us"] if name == "phase" else n
                    xs.append(n * jitter)
                    ys.append(e["n_hat_us"] / target)
                else:
                    miss.append(n * jitter)
        ax.scatter(xs, ys, s=28, color=SERIES[0], edgecolor="white", linewidth=0.8, zorder=3, label="estimate")
        if miss:
            ax.scatter(miss, [0.25] * len(miss), marker="x", s=30, color=SERIES[1], zorder=3, label="not detected")
        ax.axhline(1, color=AXIS, linewidth=1)
        ax.set_xscale("log")
        ax.set_yscale("log")
        ax.set_ylim(0.2, 5)
        ax.set_xlabel("configured N (µs)")
        ax.set_title(title, fontsize=10, loc="left")
    axes[0].set_ylabel("N̂ / true N")
    axes[0].legend(frameon=False, fontsize=8, loc="upper left", labelcolor=INK2)
    fig.suptitle("Estimated over true N, one dot per run (not-detected runs at the bottom)", x=0.01, ha="left",
                 fontsize=11, color=INK)
    fig.tight_layout()
    fig.savefig(img_dir / "batching_accuracy.png")
    plt.close(fig)

    # Figure 2: sawtooth
    show = [n for n in (100, 500, 2000) if pick(n)]
    if show:
        fig, axes = plt.subplots(1, len(show), figsize=(4 * len(show), 3.6), dpi=110)
        axes = np.atleast_1d(axes)
        for ax, n in zip(axes, show):
            style(ax)
            e = est[pick(n)]["e0_run"]["sawtooth"]
            if not e["detected"]:
                ax.set_title(f"N = {n} µs: not detected", fontsize=10, loc="left")
                continue
            x, y = np.array(e["bin_centres_us"]), np.array(e["bin_median_rtt_us"])
            ax.plot(x, y, "o", color=SERIES[0], markersize=5, markeredgecolor="white", label="median round trip")
            c = np.nanmedian(y - x)
            ax.plot([0, n], [c, c + n], color=SERIES[1], linewidth=2, label="slope 1")
            ax.set_xlabel("modelled wait to next boundary (µs)")
            ax.set_title(f"N = {n} µs (run {pick(n)})", fontsize=10, loc="left")
        axes[0].set_ylabel("Ack round trip, median per bin (µs)")
        axes[0].legend(frameon=False, fontsize=8, labelcolor=INK2)
        fig.tight_layout()
        fig.savefig(img_dir / "batching_sawtooth.png")
        plt.close(fig)

    # Figure 3: pairs
    fig, ax = plt.subplots(figsize=(8, 4.2), dpi=110)
    style(ax)
    series = [(f"N = {n} µs", pick(n)) for n in (100, 500, 2000) if pick(n)] + [("batching off", "off_r1")]
    for i, (name, lab) in enumerate(series):
        if lab not in est:
            continue
        e = est[lab]["pairs_run"]["pair"]
        d = np.array([b["delta_us"] for b in e["bins"]])
        f = np.array([b["same"] / b["pairs"] for b in e["bins"]])
        ax.plot(d, f, "o", color=SERIES[i], markersize=5, markeredgecolor="white", label=name, zorder=3)
        if e["detected"]:
            grid = np.geomspace(d.min(), d.max(), 200)
            model = e["p0"] + (1 - e["p0"]) * np.clip(1 - grid / e["n_hat_us"], 0, 1)
            ax.plot(grid, model, color=SERIES[i], linewidth=2)
    ax.set_xscale("log")
    ax.set_xlabel("measured send gap between the two orders (µs)")
    ax.set_ylabel("share of pairs seen compressed")
    ax.set_title("Pairs: share in the same batch against gap (dots: data; lines: fitted model)", fontsize=10,
                 loc="left")
    ax.legend(frameon=False, fontsize=8, labelcolor=INK2)
    fig.tight_layout()
    fig.savefig(img_dir / "batching_pairs.png")
    plt.close(fig)

    md.append("## 4. Figures\n")
    md.append("![Accuracy](img/batching_accuracy.png)\n")
    md.append("![Sawtooth](img/batching_sawtooth.png)\n")
    md.append("Median round trip against the modelled wait (data points; one run per panel) with a line of slope 1 "
              "through them. A flat profile would mean the round trip does not depend on where in the window the "
              "order arrived.\n")
    md.append("![Pairs](img/batching_pairs.png)\n")

    # ---------------------------------------------------------------- truth-log section
    md.append("## 5. From the truth log (not available to a participant)\n")
    md.append("Read by the scorer only, to explain the results above.\n")
    rows = []
    for n in ns:
        for l in by_n[f"N{n}"]:
            t = sc[l]["truth"]
            rows.append([l, str(t["batches"]), str(t["overruns"]), f"{t['start_late_us_p50']:.2f}",
                         f"{t['start_late_us_p99']:.1f}", f"{(t['utc_rate'] - 1) * 1e6:.2f}"])
    md.append(md_table(["Condition (E0 run)", "Batches", "Overruns", "Batch start after boundary p50 (µs)",
                        "p99 (µs)", "UTC − steady drift (ppm)"], rows) + "\n")

    # ---------------------------------------------------------------- notes
    md.append("## 6. Notes and limitations\n")
    md.append("- **Rules chosen before the sweep, on development runs.** The pair estimator's two rules (same "
              "batch = `exchange_ts` difference under half the send gap; only gaps ≥ 50 µs) were chosen on "
              "development runs (seed 7, N = 20 and 500 and a control, not part of this sweep) after a fixed "
              "10 µs threshold and a 20 µs minimum gap failed there: same-batch pairs were sometimes processed "
              "tens of µs apart, and pairs sent 20–30 µs apart often reached the exchange much closer together "
              "even with batching off. The other thresholds (α = 0.01, the candidate range, the 'largest "
              "significant period with at least half the peak effect' rule) were fixed before any batching run.")
    md.append("- **The pair estimator cannot measure N below its 50 µs minimum gap.** For such N it can still "
              "see that something is batching (a few compressed pairs above the background), but its N̂ and "
              "interval are then meaningless; the tables report them as they came out.")
    md.append("- **N is assumed to be a whole number of µs** on the exchange's steady clock (the config only "
              "allows that); the phase estimator's grid relies on it before the drift refinement.")
    md.append("- **The sawtooth estimator uses the fact that the probe and the exchange share a steady clock** "
              "on this machine. Across machines it would need its own drift fit, like the phase estimator.")
    md.append("- **Clock drift is not constant.** The UTC/steady rate differs between runs (section 5); the "
              "baseline report measured −15 ppm earlier the same day. A participant can only measure it, as the "
              "phase estimator does.")
    md.extend(diagnosis(set_dir, conds, labels, est,
                        [d for d, _, _ in extra], sc))
    (out_dir / "batching.md").write_text("\n".join(md) + "\n")
    print(f"wrote {out_dir / 'batching.md'} and 3 images")
    return 0


if __name__ == "__main__":
    sys.exit(main())
