"""E0 baseline report: latency of an idle exchange with every hidden behavior off.

    python -m analysis.report_baseline runs/<set_dir> [--out reports]

Writes reports/baseline.md and reports/img/baseline_*.png. Every number in
the report is computed here from the run directories; nothing is typed in.
"""

from __future__ import annotations

import argparse
import shlex
import sys
from pathlib import Path

import matplotlib

matplotlib.use("Agg")
import matplotlib.pyplot as plt  # noqa: E402
import numpy as np  # noqa: E402
import pandas as pd  # noqa: E402

from analysis import common  # noqa: E402

REPO = Path(__file__).resolve().parent.parent

# Chart styling: validated categorical palette (light surface), recessive chrome.
SERIES = ["#257de0", "#f47230", "#00b894", "#f2a600", "#ee7fac", "#008a17", "#6a4ce2", "#ec4647"]
INK, INK2, GRID, AXIS = "#191919", "#666666", "#e7e7e7", "#c2c2c2"

PERIODS_US = np.arange(5, 2001)  # candidate batch periods for the control scan
ALPHA = 0.01                     # family-wise level for the periodicity scan


def style(ax):
    ax.set_facecolor("white")
    ax.grid(True, color=GRID, linewidth=0.8)
    ax.set_axisbelow(True)
    for side in ("top", "right"):
        ax.spines[side].set_visible(False)
    for side in ("left", "bottom"):
        ax.spines[side].set_color(AXIS)
    ax.tick_params(colors=INK2, labelsize=9)
    ax.xaxis.label.set_color(INK2)
    ax.yaxis.label.set_color(INK2)
    ax.title.set_color(INK)


def us(ns) -> str:
    return f"{ns / 1000:.2f}"


def pct_row(values_ns):
    v = np.asarray(values_ns)
    return [str(v.size)] + [us(common.percentile(v, q)) for q in common.QUANTILES] + [us(v.max())]


def md_table(header, rows):
    out = ["| " + " | ".join(header) + " |", "|" + "|".join("---" for _ in header) + "|"]
    out += ["| " + " | ".join(str(c) for c in r) + " |" for r in rows]
    return "\n".join(out)


def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("set_dir")
    ap.add_argument("--out", default=str(REPO / "reports"))
    ap.add_argument("--investigation", help="gateway-latency investigation set (adds section 7)")
    args = ap.parse_args()
    set_dir = Path(args.set_dir).resolve()
    out_dir = Path(args.out)
    img_dir = out_dir / "img"
    img_dir.mkdir(parents=True, exist_ok=True)

    runs = []
    for d in sorted(p for p in set_dir.iterdir() if (p / "meta.json").exists()):
        run = common.load_run(d)
        run["trials"] = common.trial_table(run["orders"], run["schedule"])
        runs.append(run)
    if not runs:
        print(f"no runs in {set_dir}", file=sys.stderr)
        return 1
    runs.sort(key=lambda r: r["meta"]["seed"])
    names = [f"seed {r['meta']['seed']}" for r in runs]
    m0 = runs[0]["meta"]
    p0 = m0.get("probe", {})

    md = []
    rel_set = set_dir.relative_to(REPO) if set_dir.is_relative_to(REPO) else set_dir
    md.append("# E0 baseline: latency of an idle exchange\n")
    md.append("Every hidden behavior is off. One 1-lot buy order at a time is sent at random (Poisson) times "
              "and cancelled a fixed time later, so the exchange is almost always idle. This report is the "
              "reference for every later milestone: later analyses must *not* fire on this data.\n")
    md.append("## How this was produced\n")
    md.append(f"- Runs: `{m0['command']}` (one fresh exchange per seed)")
    md.append(f"- Report: `make report EXP=baseline RUNSET={rel_set}`")
    md.append(f"- Example exchange command: `{m0['exchange_cmd']}`")
    md.append(f"- Example probe command: `{m0['probe_cmd']}`")
    commits = sorted({r['meta']['git_commit'] + (' (dirty)' if r['meta']['git_dirty'] else '') for r in runs})
    md.append(f"- Git commit: {', '.join(commits)}")
    md.append(f"- Machine: {m0['cpu']}, {m0['platform']}; compiler: {m0['compiler']}")
    md.append(f"- Power: {', '.join(sorted({r['meta'].get('power_source', 'unknown') for r in runs}))}; "
              f"Low Power Mode: {', '.join(sorted({r['meta'].get('low_power_mode', 'not recorded') for r in runs}))}; "
              f"sleep prevented during runs: "
              f"{'yes' if all(r['meta'].get('sleep_prevented') for r in runs) else 'NO'}")
    md.append(f"- Exchange config: `{m0['exchange_config']}` (SHA-256 `{m0['exchange_config_sha256'][:16]}…`)")
    md.append(f"- Probe: {p0.get('trials')} trials per run, mean gap {p0.get('mean_gap_us')} µs, cancel offset "
              f"{p0.get('cancel_offset_us')} µs, {p0.get('sessions')} sessions, first {p0.get('warmup')} trials "
              "excluded as warm-up")
    md.append(f"- Runs: {len(runs)} ({', '.join(names)}), started "
              f"{runs[0]['meta']['started_utc']} to {runs[-1]['meta']['started_utc']}\n")
    md.append("Times are in microseconds (µs). Percentiles are nearest-rank (each is an observed value). "
              "Round-trip times use only the probe's clock.\n")

    # ---------------------------------------------------------------- 1. reconciliation
    md.append("## 1. Reconciliation with the exchange's internal log\n")
    md.append("Each run's probe log is checked against the exchange's truth log (`analysis/reconcile.py`).\n")
    rows = []
    for name, r in zip(names, runs):
        lines = [ln for ln in r["reconcile"].splitlines() if ln[:4] in ("PASS", "FAIL")]
        failed = [ln[6:] for ln in lines if ln.startswith("FAIL")]
        rows.append([name, f"{len(lines) - len(failed)}/{len(lines)}", "; ".join(failed) or "none"])
    md.append(md_table(["Run", "Checks passed", "Failed checks"], rows) + "\n")

    # ---------------------------------------------------------------- 2. round trips
    md.append("## 2. Round-trip time\n")
    md.append("Send to Ack: from just before the NewOrder `send()` call to just after the `recv()` that returned "
              "the Ack. Send to CancelAck likewise for the cancel.\n")
    hdr = ["Run", "n", "p50", "p90", "p99", "p99.9", "max"]
    ack_all, can_all = [], []
    rows_a, rows_c, ci_rows = [], [], []
    for name, r in zip(names, runs):
        t = r["trials"][~r["trials"]["warmup"]]
        ack, can = t["ack_rtt_ns"].to_numpy(), t["cancel_rtt_ns"].to_numpy()
        ack_all.append(ack)
        can_all.append(can)
        rows_a.append([name] + pct_row(ack))
        rows_c.append([name] + pct_row(can))
        ci50 = common.bootstrap_ci(ack, 0.5)
        ci99 = common.bootstrap_ci(ack, 0.99)
        ci_rows.append([name, us(common.percentile(ack, 0.5)), f"{us(ci50[0])} – {us(ci50[1])}",
                        us(common.percentile(ack, 0.99)), f"{us(ci99[0])} – {us(ci99[1])}"])
        r["ci50"], r["ci99"] = ci50, ci99
    rows_a.append(["**pooled**"] + pct_row(np.concatenate(ack_all)))
    rows_c.append(["**pooled**"] + pct_row(np.concatenate(can_all)))
    md.append("**Send → Ack (µs)**\n")
    md.append(md_table(hdr, rows_a) + "\n")
    md.append("**Send → CancelAck (µs)**\n")
    md.append(md_table(hdr, rows_c) + "\n")

    md.append("### Run-to-run variation\n")
    md.append("95% percentile-bootstrap confidence intervals within each run (2,000 resamples, fixed seed), "
              "compared with the spread between runs:\n")
    md.append(md_table(["Run", "Ack p50", "95% CI", "Ack p99", "95% CI"], ci_rows) + "\n")
    for q, key in ((0.5, "ci50"), (0.99, "ci99")):
        est = [common.percentile(a, q) for a in ack_all]
        spread = max(est) - min(est)
        width = float(np.median([r[key][1] - r[key][0] for r in runs]))
        overlap = max(r[key][0] for r in runs) <= min(r[key][1] for r in runs)
        md.append(f"- **p{q * 100:g}**: runs range from {us(min(est))} to {us(max(est))} µs "
                  f"(spread {us(spread)} µs); median within-run CI width {us(width)} µs. "
                  + (f"All {len(runs)} intervals share a common value, so the between-run spread is consistent with "
                     "sampling noise." if overlap else
                     "The intervals do **not** all overlap: runs differ by more than within-run sampling noise "
                     "explains, so a single run's CI understates the real uncertainty. Later milestones must "
                     "compare effects with the between-run spread, not only with a within-run CI."))
    md.append("")

    # Figure: CCDF of ack RTT, one line per run.
    fig, ax = plt.subplots(figsize=(7.5, 4.2), dpi=150)
    for i, (name, a) in enumerate(zip(names, ack_all)):
        v = np.sort(a) / 1000.0
        ccdf = 1.0 - np.arange(1, v.size + 1) / v.size
        ax.step(v[:-1], ccdf[:-1], where="post", color=SERIES[i], linewidth=2 if i == 0 else 1.5, label=name)
    ax.set_xscale("log")
    ax.set_yscale("log")
    ax.set_xlabel("Send → Ack round trip (µs, log scale)")
    ax.set_ylabel("Fraction of orders slower (log scale)")
    ax.set_title("Round-trip tail, idle exchange (E0), one line per run", fontsize=11, loc="left")
    style(ax)
    ax.legend(frameon=False, fontsize=9, labelcolor=INK2)
    fig.tight_layout()
    fig.savefig(img_dir / "baseline_rtt_ccdf.png")
    plt.close(fig)
    md.append("![Round-trip tail per run](img/baseline_rtt_ccdf.png)\n")
    md.append("*Each line shows, for a round-trip time x, the fraction of orders slower than x. "
              "Lines that lie on top of each other mean the runs agree; the table above has the values.*\n")

    # Messages that arrived in the same read as another message.
    shared = []
    for name, r in zip(names, runs):
        o = r["orders"]
        rv = o[o["dir"] == "recv"]
        counts = rv.groupby("read_id").size()
        multi = counts[counts > 1].sum()
        shared.append(f"{name}: {int(multi)} of {len(rv)}")
    md.append("Received messages that shared a `recv()` with another message (their arrival times can't be "
              "separated): " + "; ".join(shared) + ".\n")

    # ---------------------------------------------------------------- 3. sender lateness
    md.append("## 3. Sender lateness\n")
    md.append("Actual send time minus planned send time, for every scheduled NewOrder and Cancel after warm-up. "
              "This is the probe's own timing error.\n")
    rows = []
    for name, r in zip(names, runs):
        t = r["trials"][~r["trials"]["warmup"]]
        late = np.concatenate([(t["o_pre"] - t["o_planned"]).to_numpy(), (t["x_pre"] - t["x_planned"]).to_numpy()])
        rows.append([name] + pct_row(late) + [f"{(late > 1000).mean() * 100:.2f}%",
                                              f"{(late > 10000).mean() * 100:.3f}%"])
    md.append(md_table(["Run", "n", "p50", "p90", "p99", "p99.9", "max", "> 1 µs", "> 10 µs"], rows) + "\n")

    # ---------------------------------------------------------------- 4. breakdown
    md.append("## 4. Where the time goes (truth-log check, not available in blind mode)\n")
    md.append("> **This section reads the exchange's internal truth log.** A real participant can't see it, and "
              "no hidden-behavior analysis or blind-mode run is allowed to use it. It is here only to explain the "
              "baseline. It works because the probe and the exchange read the same monotonic clock on one "
              "machine.\n")
    stages = [common.stage_table(r["trials"], r["truth"]) for r in runs]
    allst = pd.concat([s[~s["warmup"]] for s in stages], ignore_index=True)
    rows = []
    for name, _, _ in common.STAGES + [("total", None, None)]:
        v = allst[name].to_numpy()
        rows.append([name, us(common.percentile(v, 0.5)), us(common.percentile(v, 0.99)),
                     us(common.percentile(v, 0.999)), us(v.mean())])
    md.append(f"Send → Ack path, all {len(runs)} runs pooled ({len(allst)} orders, µs):\n")
    md.append(md_table(["Stage", "p50", "p99", "p99.9", "mean"], rows) + "\n")
    stage_sum = allst[[s[0] for s in common.STAGES]].sum(axis=1)
    md.append(f"The stages add up exactly to the round trip for {int((stage_sum == allst['total']).sum())} of "
              f"{len(allst)} orders, and every stage is non-negative for "
              f"{int((allst[[s[0] for s in common.STAGES]] >= 0).all(axis=1).sum())} of them. "
              "Means add up; percentiles of the parts don't add up to percentiles of the total.\n")
    mean_share = {n: allst[n].mean() / allst["total"].mean() for n, _, _ in common.STAGES}
    biggest = max(mean_share, key=mean_share.get)
    md.append(f"The largest share of the mean round trip is **{biggest}** "
              f"({mean_share[biggest] * 100:.0f}%). The two kernel loopback crossings together account for "
              f"{(mean_share[common.STAGES[0][0]] + mean_share[common.STAGES[4][0]]) * 100:.0f}% of the mean; "
              f"matching itself for {mean_share['matching'] * 100:.1f}%.\n")

    fig, ax = plt.subplots(figsize=(7.5, 3.6), dpi=150)
    labels = [s[0] for s in common.STAGES]
    y = np.arange(len(labels))[::-1]
    for j, (q, lab) in enumerate(((0.5, "p50"), (0.99, "p99"))):
        vals = [common.percentile(allst[n], q) / 1000 for n in labels]
        ax.scatter(vals, y, s=50, color=SERIES[j], edgecolor="white", linewidth=1.5, zorder=3, label=lab)
    ax.set_yticks(y)
    ax.set_yticklabels(labels, fontsize=9, color=INK2)
    ax.set_xscale("log")
    ax.set_xlabel("Time in stage (µs, log scale)")
    ax.set_title("Send → Ack path by stage, all runs pooled (truth log)", fontsize=11, loc="left")
    style(ax)
    ax.legend(frameon=False, fontsize=9, labelcolor=INK2, loc="lower left", bbox_to_anchor=(0.0, 1.06),
              ncol=2, borderaxespad=0)
    ax.set_title("Send → Ack path by stage, all runs pooled (truth log)", fontsize=11, loc="left", pad=26)
    fig.tight_layout()
    fig.savefig(img_dir / "baseline_stages.png")
    plt.close(fig)
    md.append("![Per-stage latency](img/baseline_stages.png)\n")

    # ---------------------------------------------------------------- 5. periodicity control
    md.append("## 5. Control for milestone 4: no periodicity in `exchange_ts`\n")
    m = PERIODS_US.size
    z_crit = float(np.log(m / ALPHA))
    md.append(f"The batching analysis will test whether Ack `exchange_ts` values (µs) bunch at a fixed phase "
              f"modulo some period N. Here the same Rayleigh test is run for every integer N from "
              f"{PERIODS_US[0]} to {PERIODS_US[-1]} µs ({m} tests) on data with batching **off**. With a "
              f"Bonferroni correction at family-wise level {ALPHA}, a period is flagged if Z > {z_crit:.2f} "
              "(that is, p < α/m).\n")
    rows, flagged = [], 0
    fig, axes = plt.subplots(len(runs), 1, figsize=(7.5, 1.3 * len(runs) + 0.9), dpi=150, sharex=True,
                             sharey=True, squeeze=False)
    axes = axes[:, 0]
    for i, (name, r) in enumerate(zip(names, runs)):
        t = r["trials"][~r["trials"]["warmup"]]
        ts_us = t["a_ts"].to_numpy(np.int64) // 1000
        z, p = common.rayleigh_scan(ts_us, PERIODS_US)
        k = int(np.argmax(z))
        adj = min(1.0, float(p[k]) * m)
        flagged += adj < ALPHA
        rows.append([name, len(ts_us), f"{z[k]:.2f}", int(PERIODS_US[k]), f"{adj:.3g}",
                     "**yes**" if adj < ALPHA else "no"])
        ax = axes[i]
        ax.plot(PERIODS_US, z, color=SERIES[0], linewidth=0.8)
        ax.axhline(z_crit, color=INK2, linewidth=1, linestyle="--")
        ax.text(0.005, 0.95, name, transform=ax.transAxes, color=INK, fontsize=9, va="top")
        style(ax)
    axes[0].text(PERIODS_US[-1], z_crit, f"flag threshold Z = {z_crit:.1f}", color=INK2, fontsize=8,
                 va="bottom", ha="right")
    axes[0].set_ylim(0, max(z_crit * 1.35, max(float(r_[2]) for r_ in rows) * 1.1))
    axes[-1].set_xlabel("Candidate period N (µs)")
    axes[len(runs) // 2].set_ylabel("Rayleigh Z")
    axes[0].set_title("Phase concentration of exchange_ts by candidate period (batching off), one panel per run",
                      fontsize=10.5, loc="left")
    fig.tight_layout()
    fig.savefig(img_dir / "baseline_periodicity.png")
    plt.close(fig)
    md.append(md_table(["Run", "Acks", "Largest Z", "at N (µs)", "Bonferroni p", "Flagged"], rows) + "\n")
    md.append("![Periodicity scan](img/baseline_periodicity.png)\n")
    md.append((f"No run shows a significant period: the test stays quiet on the control, as it must before it can "
               f"be trusted on batched data." if flagged == 0 else
               f"**{flagged} run(s) show a significant period with batching off.** The test is not yet a valid "
               f"detector: something other than batching (clock quantization, scheduler periodicity) produces "
               f"phase structure, and milestone 4 must explain it before using this test.") + "\n")

    # ---------------------------------------------------------------- 6. clocks
    md.append("## 6. Clock mapping\n")
    md.append("The probe samples (steady, UTC, steady) every 100 ms. Offset = UTC − steady midpoint. A real "
              "participant could not read the exchange's clock, but on one host both processes read the same "
              "system clocks; this checks how stable the mapping is.\n")
    rows, rates = [], []
    for name, r in zip(names, runs):
        off, mid, width = common.clock_offset(r["clock"])
        span_s = (mid[-1] - mid[0]) / 1e9
        drift = (off[-1] - off[0]) / 1000.0
        rate = np.polyfit((mid - mid[0]) / 1e9, off / 1000.0, 1)[0]  # µs per s = ppm
        rates.append(rate)
        rows.append([name, len(off), f"{span_s:.1f}", f"{drift:.2f}", f"{rate:.1f}",
                     f"{(off.max() - off.min()) / 1000:.2f}", f"{width}"])
    md.append(md_table(["Run", "Samples", "Span (s)", "Offset change first→last (µs)", "Drift (ppm)",
                        "Offset range (µs)", "Widest sample bracket (ns)"], rows) + "\n")
    worst = max(abs(x) for x in rates)
    md.append(f"UTC (`exchange_ts`) runs at a rate that differs from the steady clock by up to {worst:.1f} ppm "
              "(least-squares slope). That is consistent with the OS slewing UTC (for example NTP), but the cause is not measured here. Over a 2,000 µs period that is "
              f"{worst * 2000 / 1e6 * 1000:.0f} ns, below the 1 µs `exchange_ts` resolution, so it can't fake or "
              "hide a batch period. Differences of `exchange_ts` over seconds carry this error, though.\n")

    # ---------------------------------------------------------------- 7. investigation
    if args.investigation:
        from analysis import investigation
        md.extend(investigation.section(Path(args.investigation).resolve(), img_dir, style, SERIES, INK2))

    # ---------------------------------------------------------------- notes
    md.append("## Notes and limits\n")
    md.append("- Loopback on one machine: the probe and the exchange share 4 performance cores with 4 spinning "
              "threads, and macOS can't pin threads. The tails above include that scheduling noise.")
    md.append("- `exchange_ts` has 1 µs resolution on macOS; the round trips here don't depend on it.")
    md.append("- The first warm-up trials of each run are excluded from every statistic but kept in the logs.")

    (out_dir / "baseline.md").write_text("\n".join(md) + "\n")
    print(f"wrote {out_dir / 'baseline.md'} and {len(list(img_dir.glob('baseline_*.png')))} images")
    return 0


if __name__ == "__main__":
    sys.exit(main())
