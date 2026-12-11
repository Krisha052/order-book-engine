"""Check one run's probe log against the exchange's internal truth log.

This is a correctness check of the measurement setup, not an analysis: it
reads the truth log, which no hidden-behavior analysis is allowed to do.

    python3 -m analysis.reconcile runs/<set>/<run>

Standard library only.
"""

from __future__ import annotations

import csv
import sys
from collections import Counter, defaultdict
from dataclasses import dataclass, field
from pathlib import Path


LINKS = ["probe_send>gateway_in", "gateway_in>engine_dequeue", "engine_dequeue>engine_start",
         "engine_start>engine_end", "engine_end>gateway_out", "gateway_out>probe_recv"]


@dataclass
class Result:
    checks: list[tuple[str, bool, str]] = field(default_factory=list)

    def add(self, name: str, ok: bool, detail: str = "") -> None:
        self.checks.append((name, bool(ok), detail))

    @property
    def ok(self) -> bool:
        return bool(self.checks) and all(ok for _, ok, _ in self.checks)

    def text(self) -> str:
        lines = [f"{'PASS' if ok else 'FAIL'}  {name}" + (f"  ({d})" if d else "") for name, ok, d in self.checks]
        lines.append(f"overall: {'PASS' if self.ok else 'FAIL'}")
        return "\n".join(lines) + "\n"


def read_csv(path: Path) -> list[dict[str, str]]:
    with open(path, newline="") as f:
        return list(csv.DictReader(f))


def kv_file(path: Path) -> dict[str, str]:
    out: dict[str, str] = {}
    for tok in path.read_text().split():
        if "=" in tok:
            k, v = tok.split("=", 1)
            out[k] = v
    return out


def reconcile(run_dir: Path) -> Result:
    run_dir = Path(run_dir)
    r = Result()
    summary = kv_file(run_dir / "probe_summary.txt")
    r.add("probe status ok", summary.get("status") == "ok", f"status={summary.get('status')}")

    orders = read_csv(run_dir / "orders.csv")
    schedule = read_csv(run_dir / "schedule.csv")
    sends = [o for o in orders if o["dir"] == "send" and o["msg_type"] in ("O", "X")]
    recvs = [o for o in orders if o["dir"] == "recv"]

    # 1. Every scheduled action was sent exactly once, except NewOrders the probe
    # skipped because they were overdue (logged in skipped.csv), and their cancels.
    skipped = {k["trial"] for k in read_csv(run_dir / "skipped.csv")} if (run_dir / "skipped.csv").exists() else set()
    sent_trials = {s["trial"] for s in sends if s["msg_type"] == "O"}
    r.add("skipped orders were never sent", not (skipped & sent_trials), f"{len(skipped)} skipped")
    planned = Counter((s["trial"], s["action"]) for s in schedule if s["trial"] not in skipped)
    sent = Counter((s["trial"], s["msg_type"]) for s in sends)
    r.add("every scheduled message sent exactly once (skipped orders and their cancels excepted)", planned == sent,
          f"{sum(planned.values())} scheduled and not skipped, {sum(sent.values())} sent")

    # 2. One Ack per NewOrder, one CancelAck per Cancel, nothing else.
    kinds = Counter(o["msg_type"] for o in recvs)
    resp = defaultdict(list)
    for o in recvs:
        if o["msg_type"] in ("A", "C", "J", "F"):
            resp[(o["session_id"], o["client_order_id"], o["msg_type"])].append(o)
    missing = sum(1 for s in sends if len(resp[(s["session_id"], s["client_order_id"],
                                                  "A" if s["msg_type"] == "O" else "C")]) != 1)
    r.add("exactly one Ack per order and one CancelAck per cancel", missing == 0, f"{missing} without")
    r.add("no rejects or fills", kinds["J"] == 0 and kinds["F"] == 0, f"J={kinds['J']} F={kinds['F']}")

    # 3. exchange_seq gap-free per session.
    seqs = defaultdict(list)
    for o in recvs:
        seqs[o["session_id"]].append(int(o["exchange_seq"]))
    gaps = sum(1 for v in seqs.values() if sorted(v) != list(range(1, len(v) + 1)))
    r.add("exchange_seq gap-free per session", gaps == 0, f"{len(seqs)} sessions")

    # 4. Join with the truth log.
    tdir = run_dir / "truth"
    gw_in = {}
    for g in read_csv(tdir / "gateway_in.csv"):
        if g["msg_type"] in ("O", "X"):
            key = (g["session_id"], g["client_seq"])
            gw_in.setdefault(key, []).append(g)
    engine = {e["msg_id"]: e for e in read_csv(tdir / "engine.csv")}
    gw_out = {}
    for g in read_csv(tdir / "gateway_out.csv"):
        gw_out[(g["msg_id"], g["msg_type"])] = g

    not_once = bad_outcome = no_engine = no_out = ts_mismatch = order_viol = 0
    viol_links: Counter = Counter()
    for s in sends:
        rows = gw_in.get((s["session_id"], s["client_seq"]), [])
        if len(rows) != 1 or rows[0]["msg_type"] != s["msg_type"]:
            not_once += 1
            continue
        g = rows[0]
        if g["outcome"] != "0":
            bad_outcome += 1
        e = engine.get(g["msg_id"])
        rt = "A" if s["msg_type"] == "O" else "C"
        out = gw_out.get((g["msg_id"], rt))
        if e is None:
            no_engine += 1
            continue
        if out is None:
            no_out += 1
            continue
        rv = resp[(s["session_id"], s["client_order_id"], rt)]
        if len(rv) != 1:
            continue
        rv = rv[0]
        if rv["exchange_ts_ns"] != out["exchange_ts_ns"] or rv["exchange_seq"] != out["exchange_seq"] \
                or e["exchange_ts_ns"] != out["exchange_ts_ns"]:
            ts_mismatch += 1
        chain = [int(s["t_pre_ns"]), int(g["t_gw_in_ns"]), int(e["t_dequeue_ns"]), int(e["t_engine_start_ns"]),
                 int(e["t_engine_end_ns"]), int(out["t_gw_out_ns"]), int(rv["t_recv_ns"])]
        for i, (a, b) in enumerate(zip(chain, chain[1:])):
            if a > b:
                order_viol += 1
                viol_links[LINKS[i]] += 1
    r.add("every send appears exactly once at the gateway", not_once == 0, f"{not_once} not")
    r.add("gateway forwarded every message", bad_outcome == 0, f"{bad_outcome} not")
    r.add("every message processed by the engine and answered", no_engine == 0 and no_out == 0,
          f"no_engine={no_engine} no_response={no_out}")
    r.add("probe and truth log agree on exchange_seq and exchange_ts", ts_mismatch == 0, f"{ts_mismatch} differ")
    r.add("timestamps in causal order (probe send <= gateway in <= engine dequeue <= engine <= gateway out "
          "<= probe recv)",
          order_viol == 0, f"{order_viol} violations" + (f": {dict(viol_links)}" if viol_links else ""))

    # 4b. Micro-batching (behavior (a)): every message the engine processed was
    # dequeued inside its batch's window and processed after the boundary.
    tsum = kv_file(tdir / "summary.txt")
    batching = tsum.get("batch_enabled") == "1"
    batches = {b["batch_id"]: b for b in read_csv(tdir / "batches.csv")}
    eng_rows = list(engine.values())
    if batching:
        bad_member = no_batch = 0
        for e in eng_rows:
            b = batches.get(e["batch_id"])
            if b is None:
                no_batch += 1
                continue
            boundary, n = int(b["boundary_ns"]), int(b["interval_ns"])
            if not (boundary - n <= int(e["t_dequeue_ns"]) < boundary <= int(e["t_engine_start_ns"])):
                bad_member += 1
        counted = sum(int(b["n_msgs"]) for b in batches.values())
        r.add("batching: every message dequeued inside its batch's window and processed after its boundary",
              bad_member == 0 and no_batch == 0 and counted == len(eng_rows),
              f"{len(batches)} batches, {bad_member} outside, {no_batch} without a batch, "
              f"{counted} counted vs {len(eng_rows)} processed")
    else:
        r.add("no batching: no batch records and no batch ids", not batches
              and all(e["batch_id"] == "-1" for e in eng_rows), f"{len(batches)} batches")

    # 5. Exchange health.
    stalls = read_csv(tdir / "outbound_stalls.csv")
    grows = [e for e in read_csv(tdir / "events.csv") if e["kind"] == "G"]
    r.add("no outbound stalls", len(stalls) == 0, f"{len(stalls)}")
    r.add("no order-table growth", len(grows) == 0, f"{len(grows)}")
    r.add("truth log complete", tsum.get("truth_dropped") == "0", f"truth_dropped={tsum.get('truth_dropped')}")

    # 6. No stall: the probe samples its clocks every 100 ms while idle. A gap
    # over 1 s on either clock means the machine or the probe was frozen
    # (e.g. system sleep), and the run is not a measurement of the exchange.
    clock = read_csv(run_dir / "clock.csv")
    mids = [(int(c["steady_before_ns"]) + int(c["steady_after_ns"])) // 2 for c in clock]
    utcs = [int(c["utc_ns"]) for c in clock]
    gap = max([b - a for a, b in zip(mids, mids[1:])] + [b - a for a, b in zip(utcs, utcs[1:])] + [0])
    r.add("no stall (largest gap between clock samples under 1 s)", gap < 1_000_000_000, f"{gap / 1e6:.1f} ms")

    # 7. Market data: gap-free, one book update per order and per cancel.
    md = [m for m in read_csv(run_dir / "md.csv") if m["msg_type"] != "H"]
    fs = [int(m["feed_seq"]) for m in md]
    r.add("market data gap-free", fs == list(range(fs[0], fs[0] + len(fs))) if fs else False, f"{len(fs)} messages")
    n_b = sum(1 for m in md if m["msg_type"] == "B")
    r.add("one book update per order and per cancel", n_b == len(sends), f"{n_b} updates, {len(sends)} messages")
    return r


def main() -> int:
    if len(sys.argv) != 2:
        print(__doc__)
        return 2
    res = reconcile(Path(sys.argv[1]))
    print(res.text(), end="")
    return 0 if res.ok else 1


if __name__ == "__main__":
    sys.exit(main())
