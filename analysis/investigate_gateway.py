"""Time-boxed investigation of the ~40 µs probe-send -> gateway-read median.

    python3 -m analysis.investigate_gateway --block main      # Low Power Mode off
    python3 -m analysis.investigate_gateway --block lpm-on --set runs/<set>   # Low Power Mode on

Block "main" runs four conditions, each changing one thing from the control:

    control       default exchange (--io-mode poll) and probe (--sender-wait spin)
    poll-cached   H1: exchange keeps its pollfd list instead of rebuilding it every loop
    spin-recv     H2: exchange calls recv() on each connection instead of poll()
    sender-sleep  H3: probe sender sleeps between sends, so 3 threads spin instead of 4

in --rounds rounds. Within a round every condition uses the same seed (the
same schedule), and the order of conditions rotates from round to round so a
slow drift in machine state can't favour one condition.

Block "probe-recv" (H5, run later) keeps the exchange on its new default
(--io-mode spin) and changes only the probe's receiver: poll(0) vs recv() spin.

Block "lpm-on" (H4) adds control runs with macOS Low Power Mode switched on,
to compare with the block-main control runs. It can't be interleaved, since
the setting has to be changed by hand.
"""

from __future__ import annotations

import argparse
import datetime as dt
import shlex
import sys
import time
from pathlib import Path

from analysis import run_experiment as rx

# The exchange's default I/O mode became "spin" after this block was run, so
# the original control names the old mode explicitly.
CONDITIONS = {
    "control": (["--io-mode", "poll"], []),
    "poll-cached": (["--io-mode", "poll-cached"], []),
    "spin-recv": (["--io-mode", "spin"], []),
    "sender-sleep": (["--io-mode", "poll"], ["--sender-wait", "sleep"]),
}
# Block "probe-recv" (H5): exchange on its new default (spin); only the probe's
# receiver changes.
PROBE_CONDITIONS = {
    "recv-poll": (["--io-mode", "spin"], ["--recv-mode", "poll"]),
    "recv-spin": (["--io-mode", "spin"], ["--recv-mode", "spin"]),
}


def main() -> int:
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--block", choices=["main", "lpm-on", "probe-recv"], required=True)
    ap.add_argument("--set", help="existing investigation set (required for --block lpm-on)")
    ap.add_argument("--rounds", type=int, default=5)
    ap.add_argument("--trials", type=int, default=5000)
    ap.add_argument("--warmup", type=int, default=250)
    ap.add_argument("--first-seed", type=int, default=101)
    ap.add_argument("--exchange", default="bin/obexchange")
    ap.add_argument("--probe", default="bin/obprobe")
    args = ap.parse_args()

    want = "on" if args.block == "lpm-on" else "off"
    lpm = rx.low_power_mode()
    if sys.platform == "darwin" and lpm != want:
        print(f"Low Power Mode is {lpm}; block {args.block} needs it {want}.", file=sys.stderr)
        return 2
    if args.block == "main":
        stamp = dt.datetime.now(dt.timezone.utc).strftime("%Y%m%dT%H%M%SZ")
        set_dir = rx.REPO / "runs" / f"{stamp}_gateway_investigation"
        set_dir.mkdir(parents=True)
        (rx.REPO / "runs" / "latest_gateway_investigation").write_text(str(set_dir) + "\n")
        plan = []
        names = list(CONDITIONS)
        for r in range(args.rounds):
            k = r % len(names)
            plan += [(args.first_seed + r, c) for c in names[k:] + names[:k]]
    elif args.block == "lpm-on":
        if not args.set:
            ap.error("--block lpm-on needs --set")
        set_dir = Path(args.set).resolve()
        plan = [(args.first_seed + r, "lpm-on") for r in range(args.rounds)]
    else:
        if not args.set:
            ap.error("--block probe-recv needs --set")
        set_dir = Path(args.set).resolve()
        names = list(PROBE_CONDITIONS)
        plan = []
        for r in range(args.rounds):
            order = names if r % 2 == 0 else names[::-1]
            plan += [(args.first_seed + r, c) for c in order]

    guard = rx.prevent_sleep()
    command = " ".join(shlex.quote(a) for a in ["python3", "-m", "analysis.investigate_gateway"] + sys.argv[1:])
    ok = True
    for i, (seed, cond) in enumerate(plan):
        if i:
            time.sleep(2.0)
        ex_args, pr_args = {**CONDITIONS, **PROBE_CONDITIONS}.get(cond, (["--io-mode", "poll"], []))
        ns = argparse.Namespace(
            exp="baseline", exchange=args.exchange, probe=args.probe, label=cond, command=command,
            exchange_args=" ".join(ex_args), sleep_guard=guard is not None,
            probe_args=["--trials", str(args.trials), "--warmup", str(args.warmup)] + pr_args)
        ok &= rx.run_one(ns, set_dir, seed)
    if guard is not None:
        guard.terminate()
    print(f"set: {set_dir} ({'all runs OK' if ok else 'SOME RUNS FAILED'})")
    return 0 if ok else 1


if __name__ == "__main__":
    sys.exit(main())
