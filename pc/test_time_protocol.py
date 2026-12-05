"""
time_protocol / windows_clock 的主机单测。不依赖 Windows，不打开串口。

运行：
  python pc/test_time_protocol.py
"""

from __future__ import annotations

import argparse
import calendar
import logging
import struct
import unittest
from unittest.mock import patch

from gps_timesync import evaluate_round
from time_protocol import (MAGIC, RESPONSE_LEN, STATE_NEVER, STATE_OK,
                           STATE_SEVERE, STATE_WARN, Sample, backoff_next,
                           parse_response, select_best, target_utc_seconds)
from windows_clock import TimeSetError, split_unix_seconds


def build_response(state: int, t2_us: int, t3_us: int) -> bytes:
    return struct.pack("<2sBqq", MAGIC, state, t2_us, t3_us)


def make_sample(state: int, delay_s: float,
                t2_us: int = 1_000_000_000_000_000) -> Sample:
    """
    构造一个 delay 精确等于 delay_s、offset 约为 0 的样本。

    t4_wall 取 t1_wall + (T3-T2)，抵消 T2/T3 的 8us 处理时间。
    """
    t3_us = t2_us + 8  # ESP32 内部处理 8us
    t1_wall = t2_us / 1_000_000.0
    t4_wall = t1_wall + (t3_us - t2_us) / 1_000_000.0
    return Sample(
        state=state,
        t2_us=t2_us,
        t3_us=t3_us,
        t1_wall=t1_wall,
        t1_perf=0.0,
        t4_wall=t4_wall,
        t4_perf=delay_s + (t3_us - t2_us) / 1_000_000.0,
    )


def make_offset_sample(offset_s: float, state: int = STATE_OK,
                       delay_s: float = 0.0001) -> Sample:
    """构造一个 Offset 近似为 offset_s 的样本（忽略 T3-T2 的 8us 修正）。"""
    t1_wall = 1_000_000_000.0
    t4_wall = t1_wall + delay_s
    t2_us = int((t1_wall + offset_s) * 1_000_000)
    t3_us = t2_us + 8
    return Sample(state, t2_us, t3_us, t1_wall, 0.0, t4_wall, delay_s)


class TestResponseParse(unittest.TestCase):
    def test_valid(self):
        raw = build_response(0x00, 1796462716062362, 1796462716062370)
        self.assertEqual(len(raw), RESPONSE_LEN)
        r = parse_response(raw)
        self.assertIsNotNone(r)
        self.assertEqual(r.state, 0x00)
        self.assertEqual(r.t2_us, 1796462716062362)
        self.assertEqual(r.t3_us, 1796462716062370)

    def test_all_states_parsed(self):
        for state in (0x00, 0x01, 0x02, 0x03, 0x7F):
            r = parse_response(build_response(state, 1, 2))
            self.assertIsNotNone(r)
            self.assertEqual(r.state, state)

    def test_negative_and_extreme_values(self):
        r = parse_response(build_response(0x00, -1, -(2 ** 63)))
        self.assertIsNotNone(r)
        self.assertEqual(r.t2_us, -1)
        self.assertEqual(r.t3_us, -(2 ** 63))

        r = parse_response(build_response(0x00, 2 ** 63 - 1, 0))
        self.assertIsNotNone(r)
        self.assertEqual(r.t2_us, 2 ** 63 - 1)

    def test_bad_length(self):
        raw = build_response(0x00, 1, 2)
        self.assertIsNone(parse_response(raw[:-1]))
        self.assertIsNone(parse_response(raw + b"\x00"))
        self.assertIsNone(parse_response(b""))

    def test_bad_magic(self):
        raw = bytearray(build_response(0x00, 1, 2))
        raw[0] = 0xAB
        self.assertIsNone(parse_response(bytes(raw)))

        raw = bytearray(build_response(0x00, 1, 2))
        raw[1] = 0x56
        self.assertIsNone(parse_response(bytes(raw)))


class TestDelayOffset(unittest.TestCase):
    def test_delay_and_offset(self):
        t2_us = 1_000_000_000_000_000
        t3_us = t2_us + 8
        t1_wall = 1_000_000_000.0
        t4_wall = t1_wall + 0.0005  # 往返 500us
        t1_perf = 10.0
        t4_perf = t1_perf + 0.0005

        s = Sample(0x00, t2_us, t3_us, t1_wall, t1_perf, t4_wall, t4_perf)
        self.assertAlmostEqual(s.delay, 0.000492, places=9)
        # T2 - T1 = 0；T3 - T4 = 8us - 500us = -492us
        self.assertAlmostEqual(s.offset, -0.000246, delta=1e-6)

    def test_offset_positive_and_negative(self):
        # 主机慢 10ms：ESP32 的 T2/T3 比主机墙钟大 10ms
        t1_wall = 1_000_000_000.0
        t4_wall = t1_wall + 0.001
        t2_us = int((t1_wall + 0.010) * 1_000_000)
        t3_us = t2_us + 8
        s = Sample(0x00, t2_us, t3_us, t1_wall, 0.0, t4_wall, 0.001)
        self.assertGreater(s.offset, 0.0)

        # 主机快 10ms：ESP32 的 T2/T3 比主机墙钟小 10ms
        t2_us = int((t1_wall - 0.010) * 1_000_000)
        t3_us = t2_us + 8
        s = Sample(0x00, t2_us, t3_us, t1_wall, 0.0, t4_wall, 0.001)
        self.assertLess(s.offset, 0.0)


class TestSelectBest(unittest.TestCase):
    def test_enough_ok_uses_only_ok(self):
        samples = [
            make_sample(STATE_OK, 0.0005),
            make_sample(STATE_OK, 0.0002),
            make_sample(STATE_OK, 0.0009),
            make_sample(STATE_OK, 0.0004),
            make_sample(STATE_OK, 0.0003),
            make_sample(STATE_OK, 0.0008),
            make_sample(STATE_WARN, 0.00001),  # 更快，但 0x00 足够，不能选
        ]
        sel = select_best(samples, min_ok_samples=5)
        self.assertFalse(sel.mixed)
        self.assertIsNotNone(sel.best)
        self.assertEqual(sel.ok_count, 6)
        self.assertEqual(sel.warn_count, 1)
        self.assertAlmostEqual(sel.best.delay, 0.0002, places=9)

    def test_few_ok_mixes_warn(self):
        samples = [
            make_sample(STATE_OK, 0.0005),
            make_sample(STATE_OK, 0.0004),
            make_sample(STATE_WARN, 0.0001),
            make_sample(STATE_WARN, 0.0003),
            make_sample(STATE_WARN, 0.0002),
        ]
        sel = select_best(samples, min_ok_samples=5)
        self.assertTrue(sel.mixed)
        self.assertIsNotNone(sel.best)
        self.assertEqual(sel.best.state, STATE_WARN)
        self.assertAlmostEqual(sel.best.delay, 0.0001, places=9)

    def test_no_ok_uses_warn(self):
        samples = [
            make_sample(STATE_WARN, 0.0001),
            make_sample(STATE_WARN, 0.0002),
        ]
        sel = select_best(samples, min_ok_samples=5)
        self.assertTrue(sel.mixed)
        self.assertEqual(sel.best.state, STATE_WARN)

    def test_severe_and_never_excluded(self):
        samples = [
            make_sample(STATE_SEVERE, 0.00001),
            make_sample(STATE_NEVER, 0.00001),
            make_sample(STATE_OK, 0.0009),
        ]
        sel = select_best(samples, min_ok_samples=5)
        self.assertIsNotNone(sel.best)
        self.assertEqual(sel.best.state, STATE_OK)
        self.assertEqual(sel.severe_count, 1)
        self.assertEqual(sel.never_count, 1)

    def test_only_severe_and_never_returns_none(self):
        samples = [
            make_sample(STATE_SEVERE, 0.0001),
            make_sample(STATE_NEVER, 0.0001),
        ]
        sel = select_best(samples, min_ok_samples=5)
        self.assertIsNone(sel.best)
        self.assertFalse(sel.mixed)

    def test_invalid_t2_t3_excluded(self):
        s = make_sample(STATE_OK, 0.0001)
        bad = Sample(s.state, 0, s.t3_us, s.t1_wall, s.t1_perf,
                     s.t4_wall, s.t4_perf)
        sel = select_best([bad], min_ok_samples=0)
        self.assertIsNone(sel.best)

    def test_negative_or_too_large_delay_excluded(self):
        # t4_perf - t1_perf = 1us，但 T3-T2=8us → delay 为负
        s = make_sample(STATE_OK, 0.0001)
        neg = Sample(s.state, s.t2_us, s.t3_us, s.t1_wall, 0.0,
                     s.t4_wall, 0.000001)
        self.assertLess(neg.delay, 0)
        sel = select_best([neg], min_ok_samples=0)
        self.assertIsNone(sel.best)

        huge = make_sample(STATE_OK, 0.6)  # > MAX_ACCEPTABLE_DELAY_S
        sel = select_best([huge], min_ok_samples=0)
        self.assertIsNone(sel.best)

    def test_empty(self):
        sel = select_best([], min_ok_samples=5)
        self.assertIsNone(sel.best)
        self.assertEqual(sel.ok_count, 0)
        self.assertFalse(sel.mixed)


class _FakeNtp:
    def __init__(self):
        self.goods = []

    def observe(self, good: bool, now: float) -> None:
        self.goods.append(good)


class TestEvaluateRound(unittest.TestCase):
    """验证主循环的调时决策，尤其是失败时给 `--once` 非零退出码。"""

    def _args(self, threshold_ms: float = 10.0, dry_run: bool = False):
        return argparse.Namespace(min_ok=5, threshold_ms=threshold_ms, dry_run=dry_run)

    def _log(self):
        log = logging.getLogger("test_evaluate_round")
        log.addHandler(logging.NullHandler())
        log.propagate = False
        return log

    def test_dry_run_does_not_call_set_time(self):
        sample = make_offset_sample(0.05)
        with patch("gps_timesync.set_system_time_utc") as set_time:
            ok = evaluate_round([sample], 1, self._args(dry_run=True), self._log())
        self.assertTrue(ok)
        set_time.assert_not_called()

    def test_offset_within_threshold_skips_set_time(self):
        sample = make_offset_sample(0.005)
        with patch("gps_timesync.set_system_time_utc") as set_time:
            ok = evaluate_round([sample], 1, self._args(), self._log())
        self.assertTrue(ok)
        set_time.assert_not_called()

    def test_set_time_failure_returns_false(self):
        sample = make_offset_sample(0.05)
        with patch("gps_timesync.set_system_time_utc",
                   side_effect=TimeSetError("denied")):
            ok = evaluate_round([sample], 1, self._args(), self._log())
        self.assertFalse(ok)

    def test_no_usable_sample_returns_false(self):
        sample = make_sample(STATE_SEVERE, 0.0001)
        self.assertFalse(evaluate_round([sample], 1, self._args(), self._log()))

    def test_ntp_good_for_ok_within_threshold(self):
        ntp = _FakeNtp()
        sample = make_offset_sample(0.005)
        with patch("gps_timesync.set_system_time_utc"):
            evaluate_round([sample], 1, self._args(), self._log(), ntp)
        self.assertEqual(ntp.goods, [True])

    def test_ntp_not_good_for_warn_state(self):
        ntp = _FakeNtp()
        sample = make_offset_sample(0.005, state=STATE_WARN)
        with patch("gps_timesync.set_system_time_utc"):
            evaluate_round([sample], 1, self._args(), self._log(), ntp)
        self.assertEqual(ntp.goods, [False])

    def test_ntp_good_after_successful_adjustment(self):
        ntp = _FakeNtp()
        sample = make_offset_sample(0.05)
        with patch("gps_timesync.set_system_time_utc"):
            evaluate_round([sample], 1, self._args(), self._log(), ntp)
        self.assertEqual(ntp.goods, [True])

    def test_ntp_not_good_when_adjustment_fails(self):
        ntp = _FakeNtp()
        sample = make_offset_sample(0.05)
        with patch("gps_timesync.set_system_time_utc",
                   side_effect=TimeSetError("denied")):
            evaluate_round([sample], 1, self._args(), self._log(), ntp)
        self.assertEqual(ntp.goods, [False])

    def test_ntp_not_good_when_no_usable_sample(self):
        ntp = _FakeNtp()
        sample = make_sample(STATE_SEVERE, 0.0001)
        evaluate_round([sample], 1, self._args(), self._log(), ntp)
        self.assertEqual(ntp.goods, [False])


class TestTargetAndBackoff(unittest.TestCase):
    def test_target_utc(self):
        s = make_sample(STATE_OK, 0.0001)
        # offset≈0，样本 T4 后再过 1.5 秒 → 目标 = T4_wall + 1.5
        target = target_utc_seconds(s, s.t4_perf + 1.5)
        self.assertAlmostEqual(target, s.t4_wall + 1.5, delta=1e-6)

    def test_backoff(self):
        self.assertEqual(backoff_next(1), 5)
        self.assertEqual(backoff_next(5), 10)
        self.assertEqual(backoff_next(10), 30)
        self.assertEqual(backoff_next(30), 30)


class TestWindowsTimeSplit(unittest.TestCase):
    def test_normal_ms(self):
        base = calendar.timegm((2026, 12, 5, 9, 25, 16, 0, 0, 0))
        self.assertEqual(split_unix_seconds(base + 0.1234),
                         (2026, 12, 5, 9, 25, 16, 123))

    def test_round_carries_to_next_second(self):
        base = calendar.timegm((2026, 12, 5, 9, 25, 16, 0, 0, 0))
        self.assertEqual(split_unix_seconds(base + 0.9996),
                         (2026, 12, 5, 9, 25, 17, 0))

    def test_rejects_absurd_year(self):
        with self.assertRaises(TimeSetError):
            split_unix_seconds(0.0)  # 1970

    def test_rejects_non_finite(self):
        with self.assertRaises(TimeSetError):
            split_unix_seconds(float("nan"))
        with self.assertRaises(TimeSetError):
            split_unix_seconds(float("inf"))


if __name__ == "__main__":
    unittest.main(verbosity=2)
