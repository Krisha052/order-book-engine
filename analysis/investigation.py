"""Section 7 of the baseline report: the time-boxed investigation of the
probe-send -> gateway-read median. Produced by analysis.investigate_gateway.

Decision rule (fixed when this section was written, after a first look at the
per-condition medians): a change "reduces" a metric if it is lower than the
control in every paired round (same seed, same schedule). With 5 rounds the
chance of that under "no effect" is 1/32, about 0.03 (one-sided sign test).
"""

from __future__ import annotations

from pathlib import Path

import matplotlib.pyplot as plt
import numpy as np
import pandas as pd

from analysis import common

HYPOTHESES = [
    ("poll-cached", "H1: rebuilding the poll list every loop costs time",
     "exchange `--io-mode poll-cached`: the `pollfd` list is kept and rebuilt only when a connection opens, "
     "closes or changes state"),
    ("spin-recv", "H2: the `poll()` call itself is the cost",
     "exchange `--io-mode spin`: no `poll()`; the loop calls `recv(MSG_DONTWAIT)` on each open connection "
     "(new connections and subscriptions are checked every 1,024 passes)"),
    ("sender-sleep", "H3: four spinning threads on four performance cores compete",
     "probe `--sender-wait sleep`: the sender sleeps until 300 µs before each send, so three threads spin "
     "instead of four most of the time"),
    ("lpm-on", "H4: macOS Low Power Mode slows everything",
     "control configuration with Low Power Mode switched **on** (a separate block, not interleaved)"),
]
S1, S4, S5 = common.STAGES[0][0], common.STAGES[3][0], common.STAGES[4][0]


def kv(path: Path) -> dict:
    return dict(t.split("=", 1) for t in path.read_text().split() if "=" in t)


def per_run(set_dir: Path) -> pd.DataFrame:
    rows = []
    for d in sorted(p for p in set_dir.iterdir() if (p / "meta.json").exists()):
        r = common.load_run(d)
        t = common.trial_table(r["orders"], r["schedule"])
        t = t[~t["warmup"]]
        st = common.stage_table(t, r["truth"])
        st = st[~st["warmup"]]
        s = kv(d / "truth" / "summary.txt")
        late = np.concatenate([(t["o_pre"] - t["o_planned"]).to_numpy(), (t["x_pre"] - t["x_planned"]).to_numpy()])
        rows.append({
            "condition": r["meta"]["label"], "seed": r["meta"]["seed"], "started": r["meta"]["started_utc"],
            "low_power_mode": r["meta"].get("low_power_mode"), "reconcile_ok": "overall: PASS" in r["reconcile"],
            "git": r["meta"]["git_commit"][:7] + (" (dirty)" if r["meta"]["git_dirty"] else ""),
            "loop_us": int(s["io_loop_ns"]) / int(s["io_iterations"]) / 1000.0,
            "s1": common.percentile(st[S1], 0.5) / 1000.0,
            "s4": common.percentile(st[S4], 0.5) / 1000.0,
            "s5": common.percentile(st[S5], 0.5) / 1000.0,
            "p50": common.percentile(t["ack_rtt_ns"], 0.5) / 1000.0,
            "p99": common.percentile(t["ack_rtt_ns"], 0.99) / 1000.0,
            "late99": common.percentile(late, 0.99) / 1000.0,
            "n": len(t),
        })
    return pd.DataFrame(rows)


def section(set_dir: Path, img_dir: Path, style, series, ink2) -> list[str]:
    df = per_run(set_dir)
    ctrl = df[df["condition"] == "control"].set_index("seed")
    md = ["## 7. Investigation: why does the message take ~33 µs to reach the gateway?\n"]
    md.append("In the original setup (exchange I/O loop on `poll()`), the largest single stage was probe `send()` → "
              f"exchange read: median {ctrl['s1'].median():.2f} µs across this investigation's control runs, far "
              "more than a loopback copy should take. This was a time-boxed investigation: four hypotheses, each "
              "tested by changing **one thing** from that setup, then one follow-up (H5).\n")
    md.append("**Outcome.** H2 was adopted: the exchange's default is now `--io-mode spin`, and `poll` and "
              "`poll-cached` remain as options. H5 was not adopted (see below): the probe's receiver stays on "
              "`poll`, with `--recv-mode spin` as an option. Sections 1–6 above were measured after this change.\n")
    md.append("**Design.** Conditions control, H1, H2 and H3 were run in 5 rounds; within a round all four use the "
              "same seed (the same schedule) and their order rotates each round. Each run is 5,000 trials (first "
              "250 excluded) against a fresh exchange, on AC power. H4 needs Low Power Mode switched by hand, so it "
              "ran afterwards as its own block of 5 runs with the same seeds; it is compared with the control runs, "
              "but time-of-run is confounded with the setting.\n")
    md.append(f"- Command: `{_cmd(set_dir)}` (then `--block lpm-on --set …` for H4)")
    md.append(f"- Code: branch `investigate/gateway-latency`, commit {', '.join(sorted(df['git'].unique()))}. "
              "That branch is merged into `main`. \"dirty\" means two Python files were uncommitted "
              "when the runs were made (the investigation driver, and the `command` field in "
              "`run_experiment.py`; for H5 also the new `--recv-mode` flag and spin default, built but not yet "
              "committed). The binaries were built from those working-tree sources, which match what was later "
              "committed.")
    md.append(f"- All {len(df)} runs reconciled against the truth log: "
              f"{'yes' if df['reconcile_ok'].all() else 'NO'}. Low Power Mode recorded as: "
              + ", ".join(f"{c} = {', '.join(sorted(g['low_power_mode'].astype(str).unique()))}"
                          for c, g in df.groupby("condition")) + "\n")
    md.append("**Decision rule** (fixed when this section was written, after a first look at the medians): a change "
              "*reduces* a metric if it is lower than the control in all 5 paired rounds. Under no effect that has "
              "probability 1/32 ≈ 0.03 (one-sided sign test).\n")

    md.append("| Hypothesis | What changed |\n|---|---|")
    for key, h, change in HYPOTHESES:
        md.append(f"| {h} | {change} |")
    md.append("")

    def fmt(g, col, digits=2):
        v = g[col]
        return f"{v.median():.{digits}f} ({v.min():.{digits}f}–{v.max():.{digits}f})"

    md.append("Median across runs (min–max across runs). µs. The stage columns use the truth log, so the same "
              "caveat as §4 applies.\n")
    md.append("| Condition | Runs | I/O loop pass (mean) | send → gateway read p50 | engine → gateway write p50 | "
              "gateway write → probe read p50 | Ack RTT p50 | Ack RTT p99 | Sender lateness p99 |")
    md.append("|---|---|---|---|---|---|---|---|---|")
    order = ["control"] + [h[0] for h in HYPOTHESES]
    for c in order:
        g = df[df["condition"] == c]
        if g.empty:
            continue
        md.append(f"| {c} | {len(g)} | {fmt(g, 'loop_us')} | {fmt(g, 's1')} | {fmt(g, 's4')} | {fmt(g, 's5')} | "
                  f"{fmt(g, 'p50')} | {fmt(g, 'p99', 0)} | {fmt(g, 'late99', 0)} |")
    md.append("")

    md.append("Paired comparison with the control (same seed): in how many of the rounds the condition was lower, "
              "and the median of the paired differences (condition − control, µs).\n")
    md.append("| Condition | send → gateway read p50 | Ack RTT p50 | Ack RTT p99 |")
    md.append("|---|---|---|---|")
    verdict = {}
    for key, _, _ in HYPOTHESES:
        g = df[df["condition"] == key].set_index("seed")
        common_seeds = g.index.intersection(ctrl.index)
        cells = []
        for col in ("s1", "p50", "p99"):
            d = g.loc[common_seeds, col] - ctrl.loc[common_seeds, col]
            lower = int((d < 0).sum())
            cells.append(f"{lower}/{len(d)} lower, median {d.median():+.2f}")
            verdict[(key, col)] = (lower, int((d > 0).sum()), len(d))
        md.append(f"| {key} | " + " | ".join(cells) + " |")
    md.append("")

    md.append("**Findings.**\n")
    for key, h, _ in HYPOTHESES:
        lo, hi, n = verdict[(key, "s1")]
        g = df[df["condition"] == key]
        gi = g.set_index("seed")
        seeds = gi.index.intersection(ctrl.index)
        med = float((gi.loc[seeds, "s1"] - ctrl.loc[seeds, "s1"]).median())
        if key == "lpm-on":  # this hypothesis predicts *higher* latency with the setting on
            word = (f"{'supported' if hi == n else 'not supported'}: with Low Power Mode on, send → gateway read "
                    f"is higher in {hi} of {n} rounds (median paired change {med:+.2f} µs)")
        elif lo == n:
            word = f"supported: send → gateway read is lower in every round (median paired change {med:+.2f} µs)"
        elif hi == n:
            word = (f"not supported: send → gateway read is higher in every round (median paired change "
                    f"{med:+.2f} µs)")
        else:
            word = f"not supported: lower in only {lo} of {n} rounds (median paired change {med:+.2f} µs)"
        extra = ""
        if key == "lpm-on":
            extra = " (block design, so time of run is confounded with the setting)"
        md.append(f"- **{h.split(':')[0]}** ({key}): {word}{extra}. Mean I/O loop pass "
                  f"{g['loop_us'].median():.2f} µs vs {ctrl['loop_us'].median():.2f} µs in the control.")
    md.extend(_h5(df))
    lo99, hi99, n99 = verdict[("spin-recv", "p99")]
    md.append(f"- **Tail:** no change reduces Ack RTT p99 by the rule above "
              + ("" if all(verdict[(k, "p99")][0] < verdict[(k, "p99")][2] for k, _, _ in HYPOTHESES)
                 else "(except where the table says otherwise) ")
              + f"(H2: lower in {lo99} of {n99} rounds). Within one condition, p99 still ranges over two orders of "
              "magnitude between runs; the tail is set by something none of these changes touch, plausibly "
              "preemption of the spinning threads (the sender-lateness tails are of the same size), but that was "
              "not tested.")
    c_loop, s_loop = ctrl["loop_us"].median(), df[df["condition"] == "spin-recv"]["loop_us"].median()
    s_d = float((df[df["condition"] == "spin-recv"].set_index("seed")["s1"] - ctrl["s1"]).median())
    md.append(f"- **Interpretation of H2.** Removing `poll()` cuts the mean I/O loop pass from {c_loop:.2f} to "
              f"{s_loop:.2f} µs, so the `poll()` call is most of a pass (inferred from the difference between the "
              f"two modes; a single `poll()` call was not timed). Send → gateway read fell by {-s_d:.2f} µs, about "
              "one whole control pass rather than half of one. That is consistent with a message that arrives "
              "during a `poll()` call not being reported until the next call, but this was not tested directly. "
              "The engine → gateway write stage shrinks too, because a reply waits for the I/O thread to come "
              "round to drain and flush it. The probe's receiver uses the same `poll(0)` loop, which may explain "
              "much of the gateway write → probe read stage; that was not tested.\n")

    # Figure: per-run medians and p99 by condition (two panels, separate measures).
    fig, axes = plt.subplots(1, 2, figsize=(8.5, 3.6), dpi=150)
    for ax, col, title, log in ((axes[0], "s1", "send → gateway read, median (µs)", False),
                                (axes[1], "p99", "Ack round trip p99 (µs, log)", True)):
        for i, c in enumerate(order):
            g = df[df["condition"] == c]
            jitter = np.linspace(-0.12, 0.12, len(g)) if len(g) > 1 else np.zeros(len(g))
            ax.scatter(i + jitter, g[col], s=30, color=series[0], edgecolor="white", linewidth=1, zorder=3)
            ax.hlines(g[col].median(), i - 0.25, i + 0.25, color=ink2, linewidth=1.5, zorder=2)
        ax.set_xticks(range(len(order)))
        ax.set_xticklabels(order, rotation=25, ha="right", fontsize=8.5, color=ink2)
        if log:
            ax.set_yscale("log")
        ax.set_title(title, fontsize=10, loc="left")
        style(ax)
    fig.suptitle("Investigation: one dot per run, bar = median across runs", fontsize=10.5, x=0.01, ha="left")
    fig.tight_layout()
    fig.savefig(img_dir / "baseline_investigation.png")
    plt.close(fig)
    md.append("![Investigation results](img/baseline_investigation.png)\n")
    md.append("*One dot per run; the bar is the median across runs. The left panel shows the stage the "
              "hypotheses target, the right panel the tail. The tables above have the values.*\n")
    return md


def _h5(df: pd.DataFrame) -> list[str]:
    a = df[df["condition"] == "recv-poll"].set_index("seed")
    b = df[df["condition"] == "recv-spin"].set_index("seed")
    seeds = a.index.intersection(b.index)
    if len(seeds) == 0:
        return []
    md = ["- **H5 (follow-up): the probe's receiver pays the same `poll()` cost.** Run after H2, as its own block "
          "of 5 paired rounds (same seeds, order alternating), with the exchange on `--io-mode spin` in both "
          "conditions; only the probe changed (`--recv-mode poll` vs `spin`). The target stage is gateway write → "
          "probe read.\n"]
    md.append("  | Seed | gateway write → probe read p50: poll / spin | send → gateway read p50: poll / spin | "
              "Ack RTT p50: poll / spin | exchange I/O loop pass: poll / spin |")
    md.append("  |---|---|---|---|---|")
    for sd in seeds:
        md.append(f"  | {sd} | {a.loc[sd, 's5']:.2f} / {b.loc[sd, 's5']:.2f} | {a.loc[sd, 's1']:.2f} / "
                  f"{b.loc[sd, 's1']:.2f} | {a.loc[sd, 'p50']:.2f} / {b.loc[sd, 'p50']:.2f} | "
                  f"{a.loc[sd, 'loop_us']:.2f} / {b.loc[sd, 'loop_us']:.2f} |")
    md.append("")
    d5 = b.loc[seeds, "s5"] - a.loc[seeds, "s5"]
    d1 = b.loc[seeds, "s1"] - a.loc[seeds, "s1"]
    dp = b.loc[seeds, "p99"] - a.loc[seeds, "p99"]
    dl = b.loc[seeds, "loop_us"] - a.loc[seeds, "loop_us"]
    worse = d5 > 0
    n = len(seeds)
    verdict = "supported" if (d5 < 0).all() else "not supported"
    md.append(f"  Result: **{verdict}**. The target stage is lower in {int((d5 < 0).sum())} of {n} rounds (median "
              f"paired change {d5.median():+.2f} µs), send → gateway read is higher in {int((d1 > 0).sum())} of "
              f"{n} (median {d1.median():+.2f} µs), and Ack RTT p99 is lower in {int((dp < 0).sum())} of {n}. "
              f"The exchange's own loop pass was slower with the spinning receiver in {int((dl > 0).sum())} of {n} "
              f"rounds, including {int((dl[worse] > 0).sum())} of the {int(worse.sum())} where the target stage got "
              "worse; competition for CPU from the receiver's extra `recv()` calls would fit that, but it was not "
              "tested.\n")
    return md


def _cmd(set_dir: Path) -> str:
    import json
    for d in sorted(set_dir.iterdir()):
        if (d / "meta.json").exists():
            return json.loads((d / "meta.json").read_text())["command"]
    return ""
