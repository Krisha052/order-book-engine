"""Tests for analysis.batching on synthetic data with known answers.

    make pytest
"""

from __future__ import annotations

import math
import unittest

import numpy as np

from analysis import batching as B


def batched_utc_us(n_us, drift_ppm, seconds=20.0, rate_per_ms=0.5, seed=1):
    """Poisson arrivals on a steady clock, processed at the next boundary of
    period n_us (plus 0-2 us of processing), stamped in UTC that runs
    drift_ppm off the steady clock, at 1 us resolution. Returns (utc_us, arrivals_ns)."""
    rng = np.random.default_rng(seed)
    n = int(seconds * 1000 * rate_per_ms)
    arr_ns = np.cumsum(rng.exponential(1e6 / rate_per_ms, n)) + 123_456_789.0
    origin = 37_000.0
    k = np.ceil((arr_ns - origin) / (n_us * 1000.0))
    proc_ns = origin + k * n_us * 1000.0 + rng.uniform(0, 2000, n)
    utc_ns = 1.7e18 + proc_ns * (1 + drift_ppm * 1e-6)
    return (utc_ns // 1000).astype(np.int64), arr_ns.astype(np.int64)


class GammaTail(unittest.TestCase):
    def test_k1_is_exponential(self):
        for s in (0.1, 1.0, 7.5):
            self.assertAlmostEqual(B.gamma_sf_int(1, s), math.exp(-s), places=12)

    def test_k2(self):
        s = 3.0
        self.assertAlmostEqual(B.gamma_sf_int(2, s), math.exp(-s) * (1 + s), places=12)

    def test_segment_sum_null_is_not_anticonservative(self):
        # Uniform (Poisson) timestamps: at a few candidate periods, the summed
        # segment Rayleigh statistic should reject at 5% no more than ~5% of the time.
        rng = np.random.default_rng(3)
        rejects, total = 0, 0
        for _ in range(150):
            t = np.cumsum(rng.exponential(2000.0, 4000)).astype(np.int64)
            for p in (13, 200, 977):
                c, cnt, _, _ = B.segment_sums(t, p)
                z = (np.abs(c) ** 2 / cnt).sum()
                rejects += B.gamma_sf_int(len(cnt), z) < 0.05
                total += 1
        self.assertLessEqual(rejects / total, 0.08)


class EstimatorE1(unittest.TestCase):
    def test_recovers_period_and_drift(self):
        ts, _ = batched_utc_us(200, drift_ppm=-15.0)
        e = B.estimate_e1(ts)
        self.assertTrue(e["detected"])
        self.assertEqual(e["n_hat_grid_us"], 200)
        true_utc = 200 * (1 - 15e-6)
        self.assertLessEqual(e["n_ci_us"][0], true_utc)
        self.assertGreaterEqual(e["n_ci_us"][1], true_utc)
        self.assertAlmostEqual(e["drift_ppm"], -15.0, delta=1.5)

    def test_small_period_with_drift(self):
        ts, _ = batched_utc_us(10, drift_ppm=-15.0)
        e = B.estimate_e1(ts)
        self.assertTrue(e["detected"])
        self.assertEqual(e["n_hat_grid_us"], 10)

    def test_no_batching_not_detected(self):
        rng = np.random.default_rng(5)
        ts = (np.cumsum(rng.exponential(2000.0, 10000)) // 1).astype(np.int64)
        self.assertFalse(B.estimate_e1(ts)["detected"])


class EstimatorE2(unittest.TestCase):
    def test_sawtooth_detected_with_unit_slope(self):
        rng = np.random.default_rng(2)
        n = 10000
        t = np.cumsum(rng.exponential(2e6, n)).astype(np.int64)
        lat = 20_000  # send -> engine, ns
        wait = (-(t + lat - 5_000)) % 300_000  # boundaries every 300 us
        rtt = 40_000 + wait + rng.lognormal(np.log(20_000), 0.5, n)
        e = B.estimate_e2(t, rtt.astype(np.int64))
        self.assertTrue(e["detected"])
        self.assertEqual(e["n_hat_us"], 300)
        self.assertAlmostEqual(e["slope"], 1.0, delta=0.1)

    def test_no_relation_not_detected(self):
        rng = np.random.default_rng(4)
        t = np.cumsum(rng.exponential(2e6, 10000)).astype(np.int64)
        rtt = rng.lognormal(np.log(60_000), 0.6, 10000).astype(np.int64)
        self.assertFalse(B.estimate_e2(t, rtt)["detected"])


class EstimatorE3(unittest.TestCase):
    def pairs(self, n_us, p0=0.01, seed=6):
        rng = np.random.default_rng(seed)
        grid = np.array([50, 78, 121, 188, 291, 451, 698, 1080, 1671, 2585, 4000]) * 1000
        plan = np.repeat(grid, 200)
        meas = plan + rng.integers(0, 200, plan.size)
        p_same = p0 + (1 - p0) * np.clip(1 - meas / (n_us * 1000.0), 0, 1) if n_us else np.full(plan.size, p0)
        same = rng.random(plan.size) < p_same
        dts = np.where(same, rng.integers(0, 8000, plan.size), meas + rng.integers(0, 5000, plan.size))
        return plan, meas, dts

    def test_recovers_n(self):
        e = B.estimate_e3(*self.pairs(500))
        self.assertTrue(e["detected"])
        self.assertLessEqual(e["n_ci_us"][0], 500)
        self.assertGreaterEqual(e["n_ci_us"][1], 500)

    def test_background_only_not_detected(self):
        self.assertFalse(B.estimate_e3(*self.pairs(None))["detected"])

    def test_fundamental_rule(self):
        periods = np.array([100, 200, 400])
        self.assertEqual(B.pick_fundamental(periods, np.array([True, True, False]), np.array([1.0, 0.9, 0.0])), 200)
        self.assertIsNone(B.pick_fundamental(periods, np.array([False] * 3), np.zeros(3)))


class ConfirmatoryRules(unittest.TestCase):
    def test_merge_close(self):
        self.assertEqual(B.merge_close([10, 0, 3, 5, 6, 20, 26], 5).tolist(), [0, 6, 20, 26])
        self.assertEqual(B.merge_close([], 5).tolist(), [])

    def test_bursts_alone_are_not_detected_after_merging(self):
        # Poisson timestamps plus bursts of 4 messages processed together (what a
        # sender stall produced in the exploratory controls). No periodicity.
        rng = np.random.default_rng(11)
        t = np.cumsum(rng.exponential(2000.0, 18000))
        starts = rng.choice(t, 400, replace=False)
        bursts = (starts[:, None] + rng.uniform(0, 3, (400, 3))).ravel()
        ts = np.sort(np.r_[t, bursts]).astype(np.int64)
        self.assertFalse(B.estimate_e1(B.merge_close(ts, B.MERGE_US))["detected"])

    def test_drift_that_changes_during_the_run(self):
        # UTC runs 900 ppm fast at the start and 100 ppm at the end (a slew).
        rng = np.random.default_rng(8)
        n_us, seconds = 100, 40.0
        arr = np.cumsum(rng.exponential(2e6, int(seconds * 500))) + 1e6
        k = np.ceil(arr / (n_us * 1000.0))
        proc = k * n_us * 1000.0 + rng.uniform(0, 1500, arr.size)
        T = seconds * 1e9
        drift = lambda x: (900e-6 * x - (800e-6 / (2 * T)) * x * x)  # integral of 900 -> 100 ppm
        utc = 1.7e18 + proc + drift(proc)
        ts = (utc // 1000).astype(np.int64)
        e = B.estimate_e1(ts)
        self.assertTrue(e["detected"])
        self.assertEqual(e["n_hat_grid_us"], n_us)
        target = n_us * ((utc[-1] - utc[0]) / (proc[-1] - proc[0]))
        self.assertLessEqual(e["n_ci_us"][0], target)
        self.assertGreaterEqual(e["n_ci_us"][1], target)


if __name__ == "__main__":
    unittest.main()
