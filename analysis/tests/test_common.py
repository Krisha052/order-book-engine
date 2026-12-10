"""Tests for analysis.common on hand-built data with known answers.

    make pytest
"""

from __future__ import annotations

import unittest

import numpy as np
import pandas as pd

from analysis import common


def synthetic_logs(ack_rtts_us, cancel_rtts_us, warmup=0):
    """orders/schedule frames for one session with the given round trips."""
    n = len(ack_rtts_us)
    sched, orders = [], []
    t = 1_000_000
    for i in range(n):
        o_t, x_t = t, t + 200_000
        sched += [dict(trial=i, arm="base", session_id=101, planned_ns=o_t, action="O", client_order_id=i + 1,
                       price=1500, qty=1, side=1, warmup=int(i < warmup)),
                  dict(trial=i, arm="base", session_id=101, planned_ns=x_t, action="X", client_order_id=i + 1,
                       price=1500, qty=1, side=1, warmup=int(i < warmup))]
        base = dict(run_id="r", experiment="baseline", trial=i, arm="base", session_id=101, client_order_id=i + 1)
        orders += [
            dict(base, dir="send", msg_type="O", client_seq=2 * i + 1, planned_ns=o_t, t_pre_ns=o_t + 10,
                 t_post_ns=o_t + 20),
            dict(base, dir="recv", msg_type="A", client_seq=2 * i + 1, exchange_ts_ns=5_000_000 + i,
                 t_recv_ns=o_t + 10 + int(ack_rtts_us[i] * 1000), read_id=2 * i + 1),
            dict(base, dir="send", msg_type="X", client_seq=2 * i + 2, planned_ns=x_t, t_pre_ns=x_t + 30,
                 t_post_ns=x_t + 40),
            dict(base, dir="recv", msg_type="C", client_seq=2 * i + 2, exchange_ts_ns=6_000_000 + i,
                 t_recv_ns=x_t + 30 + int(cancel_rtts_us[i] * 1000), read_id=2 * i + 2),
        ]
        t += 1_000_000
    return pd.DataFrame(orders), pd.DataFrame(sched)


class PercentileTest(unittest.TestCase):
    def test_nearest_rank(self):
        v = np.arange(1, 101)  # 1..100
        self.assertEqual(common.percentile(v, 0.5), 50)
        self.assertEqual(common.percentile(v, 0.9), 90)
        self.assertEqual(common.percentile(v, 0.99), 99)
        self.assertEqual(common.percentile(v, 0.999), 100)
        self.assertEqual(common.percentile([7], 0.5), 7)
        # Always an observed value.
        v = np.array([3, 1, 4, 1, 5, 9, 2, 6])
        for q in (0.1, 0.3, 0.5, 0.77, 0.99):
            self.assertIn(common.percentile(v, q), v)

    def test_bootstrap_ci_is_deterministic_and_brackets_estimate(self):
        rng = np.random.default_rng(0)
        v = rng.exponential(10.0, size=5000)
        a = common.bootstrap_ci(v, 0.5)
        b = common.bootstrap_ci(v, 0.5)
        self.assertEqual(a, b)
        self.assertLess(a[0], common.percentile(v, 0.5))
        self.assertGreater(a[1], common.percentile(v, 0.5))
        # The true median of Exp(10) is 10 ln 2.
        self.assertLess(a[0], 10 * np.log(2))
        self.assertGreater(a[1], 10 * np.log(2))


class TrialTableTest(unittest.TestCase):
    def test_round_trips_and_percentiles_are_exact(self):
        ack = np.arange(1, 101, dtype=float)  # 1..100 us
        can = ack * 2
        orders, sched = synthetic_logs(ack, can, warmup=0)
        t = common.trial_table(orders, sched)
        self.assertEqual(len(t), 100)
        np.testing.assert_array_equal(t["ack_rtt_ns"].to_numpy(), (ack * 1000).astype(np.int64))
        np.testing.assert_array_equal(t["cancel_rtt_ns"].to_numpy(), (can * 1000).astype(np.int64))
        self.assertEqual(common.percentile(t["ack_rtt_ns"], 0.5), 50_000)
        self.assertEqual(common.percentile(t["ack_rtt_ns"], 0.99), 99_000)
        self.assertEqual(common.percentile(t["cancel_rtt_ns"], 0.9), 180_000)

    def test_warmup_flag(self):
        orders, sched = synthetic_logs(np.ones(10), np.ones(10), warmup=3)
        t = common.trial_table(orders, sched)
        self.assertEqual(int(t["warmup"].sum()), 3)
        self.assertTrue(t.loc[t["trial"] < 3, "warmup"].all())


class RayleighTest(unittest.TestCase):
    def test_uniform_phases_are_not_flagged(self):
        rng = np.random.default_rng(1)
        ts = np.cumsum(rng.exponential(2000.0, size=20000)).astype(np.int64)  # Poisson times in us
        periods = np.arange(5, 2001)
        z, p = common.rayleigh_scan(ts, periods)
        self.assertGreater(min(1.0, p.min() * periods.size), 0.01)

    def test_batched_times_are_found(self):
        # Times snapped up to the next multiple of 500 us (plus a small jitter): the
        # scan must peak at N = 500.
        rng = np.random.default_rng(2)
        raw = np.cumsum(rng.exponential(2000.0, size=5000))
        ts = (np.ceil(raw / 500.0) * 500.0 + rng.integers(0, 3, size=raw.size)).astype(np.int64)
        periods = np.arange(5, 2001)
        z, p = common.rayleigh_scan(ts, periods)
        # 500 and its divisors all concentrate; the largest flagged period is 500.
        flagged = periods[p * periods.size < 0.01]
        self.assertEqual(flagged.max(), 500)
        self.assertGreater(z[periods == 500][0], 1000)


class ClockTest(unittest.TestCase):
    def test_offset(self):
        c = pd.DataFrame({"steady_before_ns": [100, 1100], "utc_ns": [10_150, 11_160],
                          "steady_after_ns": [200, 1200]})
        off, mid, width = common.clock_offset(c)
        self.assertEqual(list(off), [10_000, 10_010])
        self.assertEqual(list(mid), [150, 1150])
        self.assertEqual(width, 100)


if __name__ == "__main__":
    unittest.main()
