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
