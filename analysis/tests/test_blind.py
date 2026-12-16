"""Tests for the frozen blind decision rule, the draws and the scoring rule.

    make pytest
"""

from __future__ import annotations

import math
import unittest
from pathlib import Path

from analysis import blind_batching as bb


def est(det, n):
    return {"detected": det, "n_hat_us": n}


class Decision(unittest.TestCase):
    def test_both_agree(self):
        d = bb.decide(est(True, 500.02), est(True, 500))
        self.assertTrue(d["batching"])
        self.assertAlmostEqual(d["n_hat_us"], 500.02)

    def test_one_missing(self):
        self.assertFalse(bb.decide(est(True, 500), est(False, None))["batching"])
        self.assertFalse(bb.decide(est(False, None), est(True, 500))["batching"])

    def test_agreement_boundary(self):
        self.assertTrue(bb.decide(est(True, 110), est(True, 100))["batching"])       # 10 <= 0.1*100
        self.assertFalse(bb.decide(est(True, 110.01), est(True, 100))["batching"])
        self.assertFalse(bb.decide(est(True, 100), est(True, 110.01))["batching"])  # symmetric

    def test_cutoff(self):
        self.assertTrue(bb.decide(est(True, 2200), est(True, 2200))["batching"])
        d = bb.decide(est(True, 2200.5), est(True, 2200))
        self.assertFalse(d["batching"])
        self.assertFalse(d["phase_detects"])

    def test_pair_ignored(self):
        self.assertEqual(set(bb.decide.__code__.co_varnames[:2]), {"phase", "sawtooth"})


class Scoring(unittest.TestCase):
    def test_correct(self):
        on, off = {"enabled": True, "n_us": 100}, {"enabled": False, "n_us": None}
        yes = {"batching": True, "n_hat_us": 110.0}
        self.assertTrue(bb.correct(on, yes, False))
        self.assertFalse(bb.correct(on, {"batching": True, "n_hat_us": 110.5}, False))
        self.assertFalse(bb.correct(on, yes, True))               # failed run is incorrect
        self.assertTrue(bb.correct(off, {"batching": False, "n_hat_us": None}, False))
        self.assertFalse(bb.correct(off, {"batching": False, "n_hat_us": None}, True))
        self.assertFalse(bb.correct(off, yes, False))


class Draws(unittest.TestCase):
    def test_deterministic_and_in_range(self):
        seed = bytes(range(32))
        a, b = bb.draw(seed), bb.draw(seed)
        self.assertEqual(a, b)
        self.assertNotEqual(a, bb.draw(bytes(32)))
        self.assertEqual([x["label"] for x in a], [f"B{i:02d}" for i in range(1, 41)])
        for x in a:
            if x["enabled"]:
                self.assertTrue(bb.N_LO_US <= x["n_us"] <= bb.N_HI_US)
            else:
                self.assertIsNone(x["n_us"])

    def test_distribution(self):
        xs = [x for s in range(300) for x in bb.draw(s.to_bytes(32, "big"))]
        off = sum(not x["enabled"] for x in xs) / len(xs)
        self.assertAlmostEqual(off, bb.P_OFF, delta=0.02)
        logs = [math.log(x["n_us"]) for x in xs if x["enabled"]]
        mid = (math.log(bb.N_LO_US) + math.log(bb.N_HI_US)) / 2
        self.assertAlmostEqual(sum(l < mid for l in logs) / len(logs), 0.5, delta=0.02)


class Guard(unittest.TestCase):
    def test_inside(self):
        root = Path("/tmp/x/visible")
        bb.inside(root / "B01" / "e0", root)
        with self.assertRaises(SystemExit):
            bb.inside(root / ".." / "sealed", root)


if __name__ == "__main__":
    unittest.main()


class SleepGuardTests(unittest.TestCase):
    LOG = ("2026-12-15 23:32:46 -0500 Notification        \tDisplay is turned off\n"
           "2026-12-15 23:32:51 -0500 Sleep               \tEntering Sleep state due to 'Clamshell Sleep'\n"
           "2026-12-15 23:32:53 -0500 Wake Requests       \t[process=dasd request=SleepService]\n"
           "2026-12-15 23:33:22 -0500 DarkWake            \tDarkWake from Deep Idle\n"
           "2026-12-15 23:48:32 -0500 Wake                \tWake from Deep Idle\n")

    def test_pmset_parse(self):
        import datetime as dt
        since = dt.datetime(2026, 12, 16, 4, 33, 0, tzinfo=dt.timezone.utc)   # 23:33:00 -0500
        ev = bb.pmset_events(since, self.LOG)
        self.assertEqual(len(ev), 2)
        self.assertIn("DarkWake", ev[0])
        early = dt.datetime(2026, 12, 16, 4, 0, tzinfo=dt.timezone.utc)
        self.assertEqual(len(bb.pmset_events(early, self.LOG)), 3)     # 'Wake Requests' is not a wake

    def make(self, wall, mono, events=(), lid=False):
        it_w, it_m = iter(wall), iter(mono)
        return bb.SleepGuard(wall=lambda: next(it_w), mono=lambda: next(it_m),
                             events=lambda since: list(events), lid=lambda: lid)

    def test_quiet(self):
        g = self.make([0, 10, 20.5], [0, 10, 20.2])
        self.assertEqual(g.check(), [])
        self.assertEqual(g.check(), [])

    def test_clock_gap(self):
        g = self.make([0, 100], [0, 10])
        r = g.check()
        self.assertEqual(len(r), 1)
        self.assertIn("clock gap", r[0])

    def test_events_and_lid(self):
        r = self.make([0, 1], [0, 1], events=["x Sleep"], lid=True).check()
        self.assertEqual(len(r), 2)
        self.assertTrue(any("lid closed" in x for x in r))

    def test_real_machine_now(self):
        bb.SleepGuard().check()   # runs on this machine without error
