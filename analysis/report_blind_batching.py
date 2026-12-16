"""Score a blind micro-batching set and write reports/blind_batching.md.

Called by `python3 -m analysis.blind_batching score` after the checks that the
estimates were committed before unsealing. Rules: DESIGN.md section 9,
"Blind test of micro-batching".
"""

from __future__ import annotations

import json
import tarfile
from pathlib import Path

import matplotlib

matplotlib.use("Agg")
import matplotlib.pyplot as plt  # noqa: E402
import numpy as np  # noqa: E402
import pandas as pd  # noqa: E402

from analysis import blind_batching as bb  # noqa: E402
from analysis.report_baseline import AXIS, INK, INK2, SERIES, md_table, style  # noqa: E402
from analysis.report_batching import binom_ci  # noqa: E402

REPO = Path(__file__).resolve().parent.parent
CONTROL_ARCHIVES = ["runs/archive/20261213T221436Z_batching.tar.gz",
                    "runs/archive/20261214T160927Z_batching_controls.tar.gz"]


def rate(k: int, n: int) -> str:
    if n == 0:
        return "– (no runs)"
    lo, hi = binom_ci(k, n)
    return f"**{k}/{n}** = {k / n:.0%} (95% CI {lo:.1%}–{hi:.1%})"


def phase_target(unsealed: Path, label: str, seed: int, n_us: int, span_utc_us) -> float | None:
    """N x the UTC/steady rate over the span the phase estimator saw (the confirmatory target)."""
    b = pd.read_csv(unsealed / "runs" / f"baseline_s{seed}_{label}" / "truth" / "batches.csv")
    t0, t1 = (x * 1000 for x in span_utc_us)
    s = b[(b["utc_start_ns"] >= t0) & (b["utc_start_ns"] <= t1)]
    if len(s) < 2:
        return None
    return n_us * (s["utc_start_ns"].iloc[-1] - s["utc_start_ns"].iloc[0]) / (s["t_start_ns"].iloc[-1] - s["t_start_ns"].iloc[0])


def control_decisions() -> list[tuple[str, dict]]:
    out = []
    for arc in CONTROL_ARCHIVES:
        with tarfile.open(REPO / arc) as t:
            for m in sorted(t.getmembers(), key=lambda m: m.name):
                parts = m.name.split("/")
                if len(parts) == 3 and parts[1] == "estimates" and parts[2].startswith("off_"):
                    e = json.load(t.extractfile(m))["e0_run"]
                    out.append((f"{parts[0]}/{parts[2][:-5]}", bb.decide(e["phase"], e["sawtooth"])))
    return out


def fmt(x, d=2):
    return "" if x is None else f"{x:.{d}f}"


def write(set_dir: Path, manifest: dict, truth: list[dict], checks: dict, unsealed: Path) -> int:
    est = json.loads((set_dir / "estimates.json").read_text())["runs"]
    seeds = dict(zip(manifest["labels"], manifest["probe_seeds"]))
    rows = []
    aborted = manifest.get("aborted")
    interrupted = (aborted or {}).get("interrupted_label")
    for t in truth:
        lab = t["label"]
        if lab not in est:          # not run, or incomplete, in an aborted set
            continue
        r = est[lab]
        d = r["decision"]
        failed = "FAIL" in r["reconcile"].values() or "error" in r or lab == interrupted
        row = {"label": lab, "enabled": t["enabled"], "n": t["n_us"], "failed": failed, "called": d["batching"],
               "n_hat": d["n_hat_us"], "r": r, "d": d}
        row["correct"] = bb.correct(t, d, failed)
        row["correct_excl"] = None if failed else bb.correct(t, d, False)
        row["rel_err"] = (d["n_hat_us"] - t["n_us"]) / t["n_us"] if (t["enabled"] and d["batching"]) else None
        # earlier (confirmatory) criterion
        if not t["enabled"]:
            row["earlier"] = (not failed) and not d["batching"]
        elif failed or not d["batching"]:
            row["earlier"] = False
        else:
            tgt = phase_target(unsealed, lab, seeds[lab], t["n_us"], r["phase"]["t_span_utc_us"])
            lo, hi = r["phase"]["n_ci_us"]
            row["target"] = tgt
            row["earlier"] = tgt is not None and lo <= tgt <= hi and r["sawtooth"]["n_hat_us"] == t["n_us"]
        rows.append(row)

    on = [x for x in rows if x["enabled"]]
    off = [x for x in rows if not x["enabled"]]
    on_ok = [x for x in on if not x["failed"]]
    off_ok = [x for x in off if not x["failed"]]
    n_failed = sum(x["failed"] for x in rows)

    def called(rs, failed_counts_as):
        return sum((failed_counts_as if x["failed"] else x["called"]) for x in rs)

    def within(rs):
        return sum((not x["failed"]) and x["called"] and abs(x["rel_err"]) <= bb.TOL for x in rs)

    vm = [json.loads((set_dir / "visible" / x["label"] / k / "meta.json").read_text())
          for x in rows for k in ("e0", "pairs")]
    md = ["# Blind test of micro-batching" + (": ABORTED\n" if aborted else "\n")]
    if aborted:
        md.append(f"**ABORTED by the sleep guard at {aborted['detected_utc']}** (check "
                  + (f"after run `{aborted['after_run']}`" if aborted["after_run"] else f"before run `{aborted['before_run']}`")
                  + "). Reasons:\n")
        md.extend(f"- {x}" for x in aborted["reasons"])
        md.append(f"\n{len(est)} of {len(manifest.get('planned_labels', est))} planned conditions completed and are "
                  "shown below"
                  + (f"; `{manifest['incomplete_label']}` was incomplete and is not estimated" if manifest.get("incomplete_label") else "")
                  + (f"; `{interrupted}` counts as failed" if interrupted else "")
                  + ". Rates are for the record only: **an aborted set is not a blind result** (DESIGN.md section 9, "
                  "sleep guard). It is not discarded and its seed is never reused.\n")
    md.append(f"Set `blind/{manifest['set']}`: {len(rows)} runs, each one E0 run and one pairs run against a fresh "
              "exchange whose config was drawn at random and sealed. The estimates "
              "(`estimates.json`) were committed before the configs and truth logs were decrypted. Rules: "
              "DESIGN.md section 9, *Blind test of micro-batching*.\n")
    md.append("Commands: `make blind-batching` (draw, seal, run), `make blind-estimate`, commit "
              "`estimates.json`, `make blind-score` (this report).\n")
    md.append("**Provenance.** Run code " + ", ".join(sorted({f"`{m['git_commit'][:7]}`" + (" dirty" if m["git_dirty"] else "")
                                                         for m in vm}))
              + "; power " + ", ".join(sorted({m["power_source"] for m in vm}))
              + "; Low Power Mode " + ", ".join(sorted({m["low_power_mode"] for m in vm}))
              + "; sleep prevented " + ", ".join(sorted({str(m["sleep_prevented"]) for m in vm}))
              + f". Probe seeds {manifest['probe_seeds'][0]}–{manifest['probe_seeds'][-1]}.\n")
    md.append("**Reveal checks** (all must pass before scoring):\n")
    md.extend(f"- {k}: {'yes' if v else '**NO**'}" for k, v in checks.items())
    md.append(f"\nThe seed and key are in `blind/{manifest['set']}/reveal.json`.\n")
    md.append(f"**Draw:** {len(on)} batching runs, {len(off)} batching off; {n_failed} run(s) failed reconciliation "
              "or exited with an error.\n")

    md.append("## 1. Primary results\n")
    md.append("Failed runs count as incorrect: as batching not called for batching runs, as a false detection for "
              "off runs. Intervals are exact (Clopper-Pearson) 95%.\n")
    md.append(md_table(["Measure", "Result"], [
        ["Sensitivity: batching called / batching runs", rate(called(on, False), len(on))],
        ["Called **and** N̂ within 10% of N / batching runs", rate(within(on), len(on))],
        ["False detections: batching called / off runs", rate(called(off, True), len(off))],
        ["Accuracy: correct / all runs", rate(sum(x["correct"] for x in rows), len(rows))],
    ]) + "\n")

    md.append("## 2. Secondary results (predeclared)\n")
    md.append("### 2a. Excluding runs that failed\n")
    md.append(md_table(["Measure", "Result"], [
        ["Sensitivity", rate(called(on_ok, False), len(on_ok))],
        ["Called and within 10%", rate(within(on_ok), len(on_ok))],
        ["False detections", rate(called(off_ok, False), len(off_ok))],
        ["Accuracy", rate(sum(bool(x["correct_excl"]) for x in rows if not x["failed"]), len(on_ok) + len(off_ok))],
    ]) + "\n")
    md.append("### 2b. Under the confirmatory sweep's criterion\n")
    md.append("A batching run is correct if batching was called, the phase 95% interval covers the target (N × "
              "the UTC/steady rate over the span measured, from the truth log) and the sawtooth estimate equals N "
              "exactly. This is stricter about N than the 10% tolerance; off runs are scored as in the primary "
              "results.\n")
    md.append(md_table(["Measure", "Result"], [
        ["Batching runs correct", rate(sum(x["earlier"] for x in on), len(on))],
        ["All runs correct", rate(sum(x["earlier"] for x in rows), len(rows))],
    ]) + "\n")
    ctl = control_decisions()
    k_ctl = sum(d["batching"] for _, d in ctl)
    k_off = called(off, True)
    md.append("### 2c. Pooled false-detection rate\n")
    md.append("The blind decision rule applied to the 30 earlier batching-off controls (their cached estimates, "
              "from the archives below) and pooled with the blind off runs.\n")
    md.append(md_table(["Source", "Result"], [
        ["Earlier controls (" + ", ".join(f"`{a}`" for a in CONTROL_ARCHIVES) + ")", rate(k_ctl, len(ctl))],
        ["Blind off runs (failed counted as false detections)", rate(k_off, len(off))],
        ["**Pooled**", rate(k_ctl + k_off, len(ctl) + len(off))],
    ]) + "\n")
    fired = [lab for lab, d in ctl if d["batching"]]
    if fired:
        md.append("Earlier controls where the blind rule calls batching: " + ", ".join(f"`{f}`" for f in fired) + "\n")

    md.append("## 3. Every run\n")
    md.append("N̂ is the phase estimate (exchange_ts µs). *Error* is (N̂ − N)/N. pair is shown for every run but "
              "decides nothing; DESIGN treats it as a check only for N ≥ 500 µs. A phase or sawtooth value in "
              "brackets was significant but above the 2,200 µs cutoff, so it counts as no detection.\n")
    trs = []
    for x in rows:
        r = x["r"]

        def est_cell(name):
            e = r.get(name) or {}
            if not e.get("detected"):
                return "–"
            v = f"{e['n_hat_us']:.2f}" if name == "phase" else f"{e['n_hat_us']}"
            return f"({v})" if float(e["n_hat_us"]) > bb.CUTOFF_US else v

        def pair_cell(name):
            e = r.get(name) or {}
            return f"{e['n_hat_us']:.0f}" if e.get("detected") else "–"

        trs.append([x["label"], str(x["n"]) if x["enabled"] else "off",
                    "/".join(r["reconcile"].values()) + (" (error)" if "error" in r else ""),
                    est_cell("phase"), est_cell("sawtooth"),
                    "" if x["d"].get("agree") is None else ("yes" if x["d"]["agree"] else "**no**"),
                    pair_cell("pair"), pair_cell("pair_gap200"),
                    "yes" if x["called"] else "no",
                    "" if x["rel_err"] is None else f"{x['rel_err']:+.4%}",
                    "yes" if x["correct"] else "**no**",
                    "yes" if x["earlier"] else "no"])
    md.append(md_table(["Run", "True N (µs)", "Reconcile e0/pairs", "phase N̂", "sawtooth N̂", "Agree ≤10%",
                        "pair N̂", "pair 200 N̂", "Batching called", "Error", "Correct (primary)",
                        "Correct (earlier criterion)"], trs) + "\n")
    errs = [abs(x["rel_err"]) for x in on if x["rel_err"] is not None]
    if errs:
        md.append(f"Absolute N errors over the {len(errs)} batching runs where batching was called: median "
                  f"{np.median(errs):.4%}, largest {max(errs):.4%}.\n")
    errors = [(x["label"], x["r"]["error"]) for x in rows if "error" in x["r"]]
    if errors:
        md.append("Runs the analysis could not process:\n")
        md.extend(f"- {lab}: `{e}`" for lab, e in errors)
        md.append("")

    # figure
    img = REPO / "reports" / "img"
    img.mkdir(parents=True, exist_ok=True)
    fig, ax = plt.subplots(figsize=(6.4, 4.6), dpi=110)
    style(ax)
    g = np.geomspace(8, 2500, 50)
    ax.fill_between(g, g * (1 - bb.TOL), g * (1 + bb.TOL), color=AXIS, alpha=0.35, linewidth=0, label="±10% of N")
    ax.plot(g, g, color=AXIS, linewidth=1)
    hit = [(x["n"], x["n_hat"]) for x in on if x["called"] and not x["failed"]]
    miss = [x["n"] for x in on if not x["called"] or x["failed"]]
    if hit:
        ax.scatter(*zip(*hit), s=30, color=SERIES[0], edgecolor="white", linewidth=0.8, zorder=3,
                   label="batching run, called")
    if miss:
        ax.scatter(miss, [9] * len(miss), marker="x", s=36, color=SERIES[1], zorder=3,
                   label="batching run, not called (shown at bottom)")
    ax.set_xscale("log")
    ax.set_yscale("log")
    ax.set_xlim(8, 2500)
    ax.set_ylim(8, 2500)
    ax.set_xlabel("true N (µs, revealed after scoring)")
    ax.set_ylabel("estimated N̂ (µs)")
    fp = called(off, True)
    ax.set_title(f"Blind runs: estimate against truth ({fp} of {len(off)} off runs called batching)",
                 fontsize=10, loc="left", color=INK)
    ax.legend(frameon=False, fontsize=8, labelcolor=INK2, loc="upper left")
    fig.tight_layout()
    stem = "blind_batching_smoke" if manifest.get("smoke") else "blind_batching"
    fig.savefig(img / f"{stem}.png")
    plt.close(fig)
    md.insert(md.index("## 3. Every run\n"), f"![Estimate against truth](img/{stem}.png)\n")

    out = REPO / "reports" / f"{stem}.md"
    out.write_text("\n".join(md) + "\n")
    print(f"wrote {out}")
    return 0
