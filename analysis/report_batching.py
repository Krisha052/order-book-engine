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
EST_NAMES = [("phase", "phase (exchange_ts)"), ("sawtooth", "sawtooth (round trip)"), ("pair", "pair (same batch)"),
             ("pair_gap200", "pair, 200 µs min gap (secondary)")]


def run_key(name: str) -> str:
    return "pairs_run" if name.startswith("pair") else "e0_run"


def right(name: str, s: dict) -> bool:
    return bool(s.get("exact")) if name == "sawtooth" else bool(s.get("covers"))


def binom_ci(k: int, n: int, level: float = 0.95):
    """Exact (Clopper-Pearson) interval for k successes in n trials, by bisection."""
    from math import comb

    def cdf(x, p):  # P(X <= x)
        return sum(comb(n, i) * p ** i * (1 - p) ** (n - i) for i in range(0, x + 1))

    a = (1 - level) / 2

    def solve(f):
        lo, hi = 0.0, 1.0
        for _ in range(60):
            mid = (lo + hi) / 2
            if f(mid):
                lo = mid
            else:
                hi = mid
        return (lo + hi) / 2
    lower = 0.0 if k == 0 else solve(lambda p: 1 - cdf(k - 1, p) < a)
    upper = 1.0 if k == n else solve(lambda p: cdf(k, p) > a)
    return lower, upper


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


def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("set_dir")
    ap.add_argument("--extra-controls", help="an E0 run set with batching off (phase and sawtooth only)")
    ap.add_argument("--more-controls", action="append", default=[],
                    help="a batching-off control set from batching_sweep (repeatable); adds section 8")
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
    md = ["# Milestone 4: micro-batching (behavior (a)), confirmatory sweep\n"]
    md.append("Can a participant who sees only its own messages tell that the exchange processes orders in "
              "micro-batches, and measure the batch interval N? Three estimators, each using only the probe's "
              "logs, were run against exchanges batching at eight intervals and against exchanges with batching "
              "off. Scoring against the exchange's config and truth log is done by separate code "
              "(`analysis/score_batching.py`). Methods and the confirmatory rules: DESIGN.md section 9. The first, "
              "exploratory sweep and what went wrong in it: `batching_exploratory.md`.\n")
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
              "(20 gaps from 1 µs to 4 ms × 200 pairs, first 50 pairs excluded), each against a fresh exchange. The probe "
              "skips any order more than 10 µs overdue (and its cancel) instead of sending it late. "
              "Replicate r uses the same seed for every N.")
    rec_ok = all("overall: PASS" in (p / "reconcile.txt").read_text()
                 for l in labels for p in (conds[l]["e0"], conds[l]["pairs"]))
    md.append(f"- Every run reconciled against the truth log, including the check that each message was "
              f"dequeued inside its batch's window and processed after its boundary: {'yes' if rec_ok else 'NO'}.\n")

    # ---------------------------------------------------------------- summary
    md.append("## 1. Summary\n")
    md.append("Hits next to false detections. For each configured N: detected / runs, and how many of those had "
              "N right. *Right* means: **phase**, the 95% interval covers the true average window length in "
              "`exchange_ts` units (N times the UTC/steady rate over the span measured); **sawtooth**, the 1 µs "
              "grid estimate equals N; **pair**, the 95% interval covers N. The last rows are the batching-off "
              "controls: false detections, with an exact 95% interval for the false-detection rate.\n")
    by_n = defaultdict(list)
    for lab in labels:
        by_n[lab.split("_")[0]].append(lab)
    rows = []
    for key, labs in by_n.items():
        cells = [key[1:] if key != "off" else "off (control)", str(len(labs))]
        for name, _ in EST_NAMES:
            det = sum(est[l][run_key(name)][name]["detected"] for l in labs)
            if key == "off":
                lo, hi = binom_ci(det, len(labs))
                cells.append(f"**{det}/{len(labs)} false** (rate 95% CI {lo:.0%}–{hi:.0%})")
                continue
            ok = sum(right(name, sc[l][name]) for l in labs)
            cells.append(f"{det}/{len(labs)} detected, {ok} right")
        rows.append(cells)
    hits = ["all batching runs", str(sum(len(v) for k, v in by_n.items() if k != "off"))]
    for name, _ in EST_NAMES:
        bl = [l for k, v in by_n.items() if k != "off" for l in v]
        det = sum(est[l][run_key(name)][name]["detected"] for l in bl)
        ok = sum(right(name, sc[l][name]) for l in bl)
        hits.append(f"**{det}/{len(bl)} detected, {ok} right**")
    off_row = next(i for i, r in enumerate(rows) if r[0].startswith("off"))
    rows.insert(off_row, hits)
    if extra:
        cells = ["off: baseline-report E0 runs (extra)", str(len(extra))]
        for name, _ in EST_NAMES:
            if name.startswith("pair"):
                cells.append("– (no pairs run)")
                continue
            det = sum(e["e0_run"][name]["detected"] for _, e, _ in extra)
            lo, hi = binom_ci(det, len(extra))
            cells.append(f"**{det}/{len(extra)} false** (95% CI {lo:.0%}–{hi:.0%})")
        rows.append(cells)
    md.append(md_table(["N (µs)", "Runs"] + [n for _, n in EST_NAMES], rows) + "\n")
    if extra:
        md.append(f"The extra controls are the {len(extra)} E0 runs of the baseline report "
                  f"(`runs/{Path(args.extra_controls).resolve().name}`, batching off). They were made with the "
                  "older probe, which sent overdue orders late instead of skipping them; the analysis's late-send "
                  "rule drops those orders.\n")

    # detection floor
    md.append("**Detection floor** (smallest N from which every replicate at that N and every larger N is "
              "detected and right):\n")
    ns = sorted(int(k[1:]) for k in by_n if k != "off")
    for name, title in EST_NAMES:
        ok_n = []
        for n in ns:
            labs = by_n[f"N{n}"]
            good = all(est[l][run_key(name)][name]["detected"] for l in labs) and all(
                right(name, sc[l][name]) for l in labs)
            ok_n.append(good)
        floor = next((ns[i] for i in range(len(ns)) if all(ok_n[i:])), None)
        md.append(f"- {title}: " + (f"{floor} µs" if floor is not None else "none in the tested range")
                  + (f" (failures at: {', '.join(str(n) for n, g in zip(ns, ok_n) if not g)} µs)"
                     if not all(ok_n) else ""))
    md.append("")

    # ---------------------------------------------------------------- per-run tables
    md.append("## 2. Every run\n")
    md.append("### phase: clustering of `exchange_ts`\n")
    md.append("N̂ and its interval are in `exchange_ts` (UTC) µs; the target is N × the end-to-end UTC/steady rate "
              "over the span measured. Drift: the estimator's average against the truth log's; block range: "
              "lowest and highest 2 s block drift the estimator found.\n")
    rows = []
    for lab in labels:
        e, s = est[lab]["e0_run"]["phase"], sc[lab]["phase"]
        if not e["detected"]:
            rows.append([lab, "no", "", "", "", "", "", "", f"{e['min_p']:.2g}"])
            continue
        rows.append([lab, "yes", f"{e['n_hat_us']:.5f}", fmt_ci(e["n_ci_us"], 5),
                     f"{s['target_us']:.5f}" if "target_us" in s else "– (off)",
                     yes(s.get("covers")) if "covers" in s else "",
                     f"{e['drift_ppm']:.2f} / {s['drift_ppm_true']:.2f}" if "drift_ppm_true" in s else
                     f"{e['drift_ppm']:.2f} / –",
                     f"{e['drift_block_ppm_range'][0]:.1f} to {e['drift_block_ppm_range'][1]:.1f}",
                     f"{e['p_value']:.2g}"])
    md.append(md_table(["Condition", "Detected", "N̂", "95% CI", "Target", "Covers", "Drift ppm est / true",
                        "Block drift range (ppm)", "p (or min p)"], rows) + "\n")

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

    for key, title, gap in (("pair", "pair: same-batch rate against gap (primary)", 50),
                            ("pair_gap200", "pair, secondary analysis: 200 µs minimum gap", 200)):
        md.append(f"### {title}\n")
        md.append(f"Pairs with a gap of at least {gap} µs and neither order skipped or late; p is a permutation "
                  "p-value (200 permutations, so the smallest possible is 0.005). p0 is the fitted background rate "
                  "of compressed pairs.\n")
        rows = []
        for lab in labels:
            e, s = est[lab]["pairs_run"][key], sc[lab].get(key, {})
            if not e["detected"]:
                rows.append([lab, "no", "", "", "", f"{e['p0']:.3f}", f"{e['p_value']:.3f}", str(e["n_pairs"])])
                continue
            rows.append([lab, "yes", f"{e['n_hat_us']:.1f}", fmt_ci(e["n_ci_us"]),
                         yes(s.get("covers")) if "covers" in s else "", f"{e['p0']:.3f}", f"{e['p_value']:.3f}",
                         str(e["n_pairs"])])
        md.append(md_table(["Condition", "Detected", "N̂ (µs)", "95% CI", "Covers N", "p0", "p", "Pairs used"],
                           rows) + "\n")

    md.append("### What the confirmatory rules removed\n")
    rows = []
    for lab in labels:
        e0, pr = est[lab]["e0_run"], est[lab]["pairs_run"]
        sk = lambda d: (d / "probe_summary.txt").read_text().split("skipped_orders=")[1].split()[0]
        rows.append([lab, sk(conds[lab]["e0"]), f"{e0['orders_dropped_skipped_or_late']}/{e0['orders_measured']}",
                     str(e0["acks_after_merge"]), str(e0["sends_after_merge"]), sk(conds[lab]["pairs"]),
                     f"{pr['pairs_dropped_skipped_or_late']}/{pr['pairs_measured']}"])
    md.append(md_table(["Condition", "E0: orders skipped by the probe", "E0: orders dropped (skipped or late) / measured",
                        "Acks left after merging (phase)", "Sends left after merging (sawtooth)",
                        "Pairs run: orders skipped", "Pairs dropped / measured"], rows) + "\n")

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
    fig, axes = plt.subplots(1, 4, figsize=(15, 3.8), dpi=110)
    for ax, (name, title) in zip(axes, EST_NAMES):
        style(ax)
        xs, ys, miss = [], [], []
        for n in ns:
            for i, l in enumerate(by_n[f"N{n}"]):
                e = est[l][run_key(name)][name]
                jitter = 1 + 0.06 * (i - 1)
                if e["detected"]:
                    target = sc[l]["phase"]["target_us"] if name == "phase" else n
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
        ax.set_ylim(0.2, 8)
        if miss:
            ax.legend(frameon=False, fontsize=8, loc="upper left", labelcolor=INK2)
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
    n_dirty = sum(bool(m["git_dirty"]) for m in metas)
    if n_dirty:
        md.append(f"- **{n_dirty} of {len(metas)} runs are marked dirty.** The report generator "
                  "(`analysis/report_batching.py`, which no run executes) was being edited in the working tree "
                  "while the sweep ran; the exchange and probe binaries were built from the commit before the "
                  "sweep started.")
    md.append("- **This is the confirmatory sweep.** Its rules (DESIGN.md section 9, committed in `921a6b7` "
              "before the code and the runs) were fixed after the exploratory sweep "
              "(`batching_exploratory.md`), whose false detections they address, and none was changed after "
              "these runs. New seeds (401–406). The secondary pair analysis's 200 µs gap was chosen on the "
              "exploratory data, so its result here is its first test on fresh data.")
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
    # ---------------------------------------------------------------- role of each estimator
    md.append("## 7. Which estimators to use (decision after this sweep)\n")
    big = [l for l in labels if not l.startswith("off") and int(l.split("_")[0][1:]) >= 500]
    small = [l for l in labels if not l.startswith("off") and int(l.split("_")[0][1:]) < 500]
    r_big = sum(right("pair", sc[l]["pair"]) for l in big)
    r_small = sum(right("pair", sc[l]["pair"]) for l in small)
    r2_big = sum(right("pair_gap200", sc[l]["pair_gap200"]) for l in big)
    md.append("- **phase and sawtooth are the batching detectors** for blind mode: both detected every batching "
              "run with N right and did not fire on the controls of this sweep (section 8 adds more controls).")
    md.append(f"- **pair is a secondary check only, and only for N ≥ 500 µs.** Its model assumes the exchange "
              "receives a pair exactly as far apart as it was sent; in fact gaps sometimes shrink on the way to "
              "the engine, which inflates N̂ and produces occasional false detections. Below its minimum gap it "
              "cannot measure N at all. In this sweep the primary version had N right in "
              f"{r_small}/{len(small)} runs with N < 500 µs (some only through degenerate intervals) and "
              f"{r_big}/{len(big)} with N ≥ 500 µs; the 200 µs-gap version {r2_big}/{len(big)} with N ≥ 500 µs and "
              "no detections below 200 µs. A pair result is reported next to the main detectors but never decides "
              "a detection or an estimate. Fixing it would need a model of how gaps compress before the engine; "
              "that redesign is not planned for now.\n")

    # ---------------------------------------------------------------- pooled controls
    if args.more_controls:
        md.append("## 8. False detections across all controls\n")
        md.append("Every batching-off control run, analysed with the same frozen rules (DESIGN.md section 9). "
                  "The additional control sets were run after this report's rules and code were committed, with no "
                  "change to either; their results were not used to change anything.\n")
        sets = [(set_dir, [l for l in labels if l.startswith("off")], conds, est)]
        for extra_set in args.more_controls:
            xd = Path(extra_set).resolve()
            xc = conditions(xd)
            xl = sorted((l for l in xc if l.startswith("off")), key=sort_key)
            xe = {l: cached_estimates(xd, l, xc[l]) for l in xl}
            sets.append((xd, xl, xc, xe))
        rows, tot = [], defaultdict(int)
        n_all = 0
        for sd, ls, cs, es in sets:
            ms = [json.loads((cs[l][k] / "meta.json").read_text()) for l in ls for k in ("e0", "pairs")]
            seeds = sorted({m["seed"] for m in ms})
            prov = ", ".join(sorted({f"`{m['git_commit'][:7]}`" + (" dirty" if m["git_dirty"] else "")
                                     for m in ms})) + "; " + ", ".join(sorted({m["power_source"] for m in ms})) \
                + "; LPM " + ", ".join(sorted({m["low_power_mode"] for m in ms}))
            cells = [f"`runs/{sd.name}`", f"{seeds[0]}–{seeds[-1]}", str(len(ls)), prov]
            for name in ("phase", "sawtooth", "pair", "pair_gap200"):
                k = sum(es[l][run_key(name)][name]["detected"] for l in ls)
                tot[name] += k
                cells.append(str(k))
            n_all += len(ls)
            rows.append(cells)
        total = ["**all controls**", "", f"**{n_all}**", ""]
        for name in ("phase", "sawtooth", "pair", "pair_gap200"):
            lo, hi = binom_ci(tot[name], n_all)
            total.append(f"**{tot[name]}/{n_all}** (95% CI {lo:.1%}–{hi:.1%})")
        rows.append(total)
        md.append(md_table(["Control set", "Seeds", "Runs", "Code; power; Low Power Mode", "phase false",
                            "sawtooth false", "pair false (secondary)", "pair 200 µs false (secondary)"], rows) + "\n")
        md.append("Intervals are exact (Clopper-Pearson) 95% intervals for the per-run false-detection rate. The "
                  "design rate is at most 1% per estimator (α = 0.01 family-wise per run). The older baseline-report "
                  "runs (section 1, made with the probe that sent late orders) are not pooled here.\n")
        shares = []
        for sd, ls, cs, es in sets:
            v = [es[l]["pairs_run"]["pair"]["bins"][0] for l in ls]
            shares.append((sd.name, np.median([b["same"] / b["pairs"] for b in v]), v[0]["delta_us"]))
        md.append("The pair estimator's false-detection rate differs a lot between the two control sets. Its "
                  "weakness (section 7) is gaps that shrink before the engine, and how often that happens depends "
                  "on the machine's state: the median share of pairs seen compressed at the smallest gap used was "
                  + "; ".join(f"{sh:.1%} in `{n}` (gap about {d:.0f} µs)" for n, sh, d in shares)
                  + ". This is why pair stays a secondary check; no rule was changed.\n")
        for sd, ls, cs, es in sets[1:]:
            fired = [(l, n, es[l][run_key(n)][n]) for l in ls for n in ("phase", "sawtooth")
                     if es[l][run_key(n)][n]["detected"]]
            for l, n, e in fired:
                md.append(f"- `{sd.name}` {l}: **{n}** fired, N̂ = {e['n_hat_us']:.2f} µs, p = {e['p_value']:.2g}.")
        md.append("")

    (out_dir / "batching.md").write_text("\n".join(md) + "\n")
    print(f"wrote {out_dir / 'batching.md'} and 3 images")
    return 0


if __name__ == "__main__":
    sys.exit(main())
