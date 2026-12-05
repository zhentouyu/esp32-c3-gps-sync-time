"""
NtpServerController 的纯逻辑测试。不调用 Windows 命令，不需要管理员权限。

运行：
  python pc/test_ntp_server.py
"""

from __future__ import annotations

import logging
import unittest

from ntp_server import NtpServerController


class FakeBackend:
    def __init__(self) -> None:
        self.calls: list[object] = []
        self.blocked: bool | None = None

    def configure_server(self) -> None:
        self.calls.append("configure")

    def ensure_rules(self) -> None:
        self.calls.append("rules")

    def set_blocked(self, blocked: bool) -> None:
        self.calls.append(("block", blocked))
        self.blocked = blocked


class TestNtpServerController(unittest.TestCase):
    def setUp(self) -> None:
        self.backend = FakeBackend()
        self.log = logging.getLogger("test_ntp_server")
        self.log.addHandler(logging.NullHandler())
        self.log.propagate = False
        self.ctl = NtpServerController(
            self.backend, unsync_after_s=30.0, log=self.log
        )

    def test_start_configures_and_blocks_until_first_good(self) -> None:
        self.ctl.start(100.0)
        self.assertEqual(
            self.backend.calls,
            ["rules", ("block", True), "configure"],
        )
        self.assertTrue(self.backend.blocked)
        self.assertFalse(self.ctl.serving)

    def test_good_unblocks(self) -> None:
        self.ctl.start(100.0)
        self.ctl.observe(True, 110.0)
        self.assertFalse(self.backend.blocked)
        self.assertTrue(self.ctl.serving)

    def test_bad_within_grace_keeps_serving(self) -> None:
        self.ctl.start(100.0)
        self.ctl.observe(True, 110.0)
        self.ctl.observe(False, 120.0)
        self.ctl.observe(False, 140.0)
        self.assertFalse(self.backend.blocked)

    def test_bad_after_grace_blocks(self) -> None:
        self.ctl.start(100.0)
        self.ctl.observe(True, 110.0)
        self.ctl.observe(False, 140.1)
        self.assertTrue(self.backend.blocked)

    def test_good_after_block_unblocks(self) -> None:
        self.ctl.start(100.0)
        self.ctl.observe(True, 110.0)
        self.ctl.tick(141.0)
        self.assertTrue(self.backend.blocked)
        self.ctl.observe(True, 150.0)
        self.assertFalse(self.backend.blocked)

    def test_tick_before_first_good_stays_blocked(self) -> None:
        self.ctl.start(100.0)
        self.ctl.tick(1000.0)
        self.assertTrue(self.backend.blocked)

    def test_close_blocks(self) -> None:
        self.ctl.start(100.0)
        self.ctl.observe(True, 110.0)
        self.ctl.close()
        self.assertTrue(self.backend.blocked)
        self.assertFalse(self.ctl.serving)

    def test_rejects_non_positive_timeout(self) -> None:
        with self.assertRaises(ValueError):
            NtpServerController(self.backend, unsync_after_s=0)


if __name__ == "__main__":
    unittest.main(verbosity=2)
