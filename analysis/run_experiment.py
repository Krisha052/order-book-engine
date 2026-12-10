"""Run an experiment end to end: start the exchange, run the probe, stop the
exchange, collect the truth log, write meta.json and reconcile.

    python3 -m analysis.run_experiment --exp baseline --seeds 1,2,3,4,5

Each seed gets a fresh exchange process. Output layout:

    runs/<set_id>/<run_id>/   orders.csv, md.csv, schedule.csv, clock.csv,
                              probe_summary.txt, probe_meta.json, meta.json,
                              reconcile.txt, exchange.out, truth/...
    runs/latest_<exp>         path of the newest set (used by `make report`)

Standard library only, so it runs without the analysis virtualenv.
"""

from __future__ import annotations

import argparse
import datetime as dt
import hashlib
import json
import os
import platform
import re
import shlex
import shutil
import signal
import subprocess
import sys
import time
from pathlib import Path

from analysis import reconcile

REPO = Path(__file__).resolve().parent.parent

EXPERIMENTS = {
    # experiment -> (exchange config, probe --experiment name)
    "baseline": ("configs/baseline.conf", "baseline"),
    "pairs": ("configs/baseline.conf", "pairs"),
}


def sh(cmd: list[str]) -> str:
    try:
        return subprocess.run(cmd, cwd=REPO, capture_output=True, text=True, check=False).stdout.strip()
    except OSError:
        return ""


def cpu_name() -> str:
    if sys.platform == "darwin":
        return sh(["sysctl", "-n", "machdep.cpu.brand_string"])
    try:
        for line in Path("/proc/cpuinfo").read_text().splitlines():
            if line.lower().startswith(("model name", "cpu model")):
                return line.split(":", 1)[1].strip()
    except OSError:
        pass
    return platform.processor()


def rel(p) -> str:
    """Path relative to the repo when inside it, so logged commands don't embed home directories."""
    p = Path(p)
    try:
        return str(p.resolve().relative_to(REPO))
    except ValueError:
        return str(p)


def power_source() -> str:
    if sys.platform == "darwin":
        first = sh(["pmset", "-g", "batt"]).splitlines()
        m = re.search(r"'(.+?)'", first[0]) if first else None
        return m.group(1) if m else "unknown"
    try:
        for ps in Path("/sys/class/power_supply").glob("*/online"):
            return "AC Power" if ps.read_text().strip() == "1" else "Battery Power"
    except OSError:
        pass
    return "unknown"


def low_power_mode() -> str:
    """macOS Low Power Mode lowers CPU performance on purpose; record it."""
    if sys.platform == "darwin":
        m = re.search(r"lowpowermode\s+(\d)", sh(["pmset", "-g"]))
        return {"0": "off", "1": "on"}.get(m.group(1), "unknown") if m else "unknown"
    return "n/a"


def prevent_sleep():
    """Hold a sleep-prevention assertion for as long as this process lives.
    A machine that idle-sleeps mid-run freezes both processes while the
    clocks keep running (this happened: see DESIGN.md section 8)."""
    if sys.platform == "darwin" and shutil.which("caffeinate"):
        return subprocess.Popen(["caffeinate", "-i", "-w", str(os.getpid())])
    return None


def sha256(path: Path) -> str:
    return hashlib.sha256(path.read_bytes()).hexdigest()


def start_exchange(exchange: str, config: Path, truth_dir: Path, log_path: Path, extra: list[str]):
    cmd = [exchange, "--order-port", "0", "--md-port", "0", "--config", rel(config),
           "--truth-dir", rel(truth_dir)] + extra
    log = open(log_path, "w")
    proc = subprocess.Popen(cmd, cwd=REPO, stdout=log, stderr=subprocess.STDOUT)
    deadline = time.time() + 10
    while time.time() < deadline:
        text = log_path.read_text()
        m = re.search(r"OBX ready order_port=(\d+) md_port=(\d+)", text)
        if m:
            return proc, cmd, int(m.group(1)), int(m.group(2))
        if proc.poll() is not None:
            break
        time.sleep(0.05)
    proc.kill()
    raise SystemExit(f"exchange did not start; see {log_path}:\n{log_path.read_text()}")


def stop_exchange(proc) -> int:
    proc.send_signal(signal.SIGINT)
    try:
        return proc.wait(timeout=30)
    except subprocess.TimeoutExpired:
        proc.kill()
        return -9


def run_one(args, set_dir: Path, seed: int) -> bool:
    config_rel, probe_exp = EXPERIMENTS[args.exp]
    if args.config:
        config_rel = rel(args.config)
    config = REPO / config_rel
    run_id = f"{args.exp}_s{seed}" + (f"_{args.label}" if args.label else "")
    run_dir = set_dir / run_id
    run_dir.mkdir(parents=True)

    proc, ex_cmd, order_port, md_port = start_exchange(
        args.exchange, config, run_dir / "truth", run_dir / "exchange.out",
        ["--max-orders", "200000"] + shlex.split(args.exchange_args))
    probe_cmd = [args.probe, "--experiment", probe_exp, "--order-port", str(order_port),
                 "--md-port", str(md_port), "--out", rel(run_dir), "--run-id", run_id,
                 "--seed", str(seed)] + args.probe_args
    t_start = dt.datetime.now(dt.timezone.utc)
    probe = subprocess.run(probe_cmd, cwd=REPO, capture_output=True, text=True)
    (run_dir / "probe.out").write_text(probe.stdout + probe.stderr)
    ex_status = stop_exchange(proc)

    meta = {
        "run_id": run_id,
        "set_id": set_dir.name,
        "experiment": args.exp,
        "seed": seed,
        "label": args.label,
        "started_utc": t_start.isoformat(timespec="seconds"),
        "command": getattr(args, "command", None)
        or " ".join(shlex.quote(a) for a in ["python3", "-m", "analysis.run_experiment"] + sys.argv[1:]),
        "exchange_cmd": " ".join(shlex.quote(a) for a in ex_cmd),
        "probe_cmd": " ".join(shlex.quote(a) for a in probe_cmd),
        "exchange_config": config_rel,
        "exchange_config_sha256": sha256(config),
        "exchange_exit": ex_status,
        "probe_exit": probe.returncode,
        "git_commit": sh(["git", "rev-parse", "HEAD"]),
        "git_dirty": bool(sh(["git", "status", "--porcelain", "--untracked-files=no"])),
        "platform": platform.platform(),
        "machine": platform.machine(),
        "cpu": cpu_name(),
        "compiler": sh(["c++", "--version"]).splitlines()[0] if sh(["c++", "--version"]) else "",
        "python": platform.python_version(),
        "power_source": power_source(),
        "low_power_mode": low_power_mode(),
        "sleep_prevented": args.sleep_guard,
    }
    pm = run_dir / "probe_meta.json"
    if pm.exists():
        meta["probe"] = json.loads(pm.read_text())
    (run_dir / "meta.json").write_text(json.dumps(meta, indent=2) + "\n")

    result = reconcile.reconcile(run_dir)
    (run_dir / "reconcile.txt").write_text(result.text())
    ok = probe.returncode == 0 and ex_status == 0 and result.ok
    print(f"[{run_id}] probe_exit={probe.returncode} exchange_exit={ex_status} "
          f"reconcile={'PASS' if result.ok else 'FAIL'} -> {run_dir}")
    if not result.ok:
        print(result.text())
    if probe.returncode != 0:
        print(probe.stdout + probe.stderr)
    return ok


def main() -> int:
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--exp", required=True, choices=sorted(EXPERIMENTS))
    ap.add_argument("--seeds", default="1", help="comma-separated, one fresh exchange per seed")
    ap.add_argument("--exchange", default="bin/obexchange")
    ap.add_argument("--probe", default="bin/obprobe")
    ap.add_argument("--out", default="runs")
    ap.add_argument("--config", default="", help="exchange config, overriding the experiment's default")
    ap.add_argument("--exchange-args", default="", help="extra obexchange flags, e.g. '--io-mode spin'")
    ap.add_argument("--label", default="", help="variant label, appended to run ids and kept in meta.json")
    ap.add_argument("--pause-s", type=float, default=2.0, help="idle time between runs")
    ap.add_argument("probe_args", nargs=argparse.REMAINDER,
                    help="after --, extra obprobe flags (e.g. -- --trials 1000)")
    args = ap.parse_args()
    if args.probe_args and args.probe_args[0] == "--":
        args.probe_args = args.probe_args[1:]
    seeds = [int(s) for s in args.seeds.split(",") if s.strip()]
    guard = prevent_sleep()
    args.sleep_guard = guard is not None

    stamp = dt.datetime.now(dt.timezone.utc).strftime("%Y%m%dT%H%M%SZ")
    out = (REPO / args.out) if not os.path.isabs(args.out) else Path(args.out)
    set_dir = out / f"{stamp}_{args.exp}" if not getattr(args, "set_dir", None) else Path(args.set_dir)
    set_dir.mkdir(parents=True)
    all_ok = True
    for i, seed in enumerate(seeds):
        if i:
            time.sleep(args.pause_s)
        all_ok &= run_one(args, set_dir, seed)
    if guard is not None:
        guard.terminate()
    (out / f"latest_{args.exp}").write_text(str(set_dir) + "\n")
    print(f"set: {set_dir} ({'all runs OK' if all_ok else 'SOME RUNS FAILED'})")
    return 0 if all_ok else 1


if __name__ == "__main__":
    sys.exit(main())
