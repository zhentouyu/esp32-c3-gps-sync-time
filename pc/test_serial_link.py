"""
serial_link 的分帧/重同步/超时/错误测试。用假串口，不碰真实设备。

运行：
  python pc/test_serial_link.py
"""

from __future__ import annotations

import struct
import unittest
from typing import Optional
from unittest.mock import patch

import serial

from serial_link import LinkError, SerialLink
from time_protocol import MAGIC, REQUEST_FRAME, STATE_OK


def frame(state: int = STATE_OK, t2_us: int = 1_000_000_000_000_000,
          t3_us: int = 1_000_000_000_000_008) -> bytes:
    return struct.pack("<2sBqq", MAGIC, state, t2_us, t3_us)


class FakeSerial:
    def __init__(self, data: bytes = b"", write_exc: Optional[Exception] = None):
        self._buf = bytearray(data)
        self.written = bytearray()
        self.write_exc = write_exc
        self.timeout = 0.1
        self.write_timeout = 0.1
        self.dtr = True
        self.rts = True
        self.port = "/dev/fake"
        self.closed = False

    @property
    def in_waiting(self) -> int:
        return len(self._buf)

    def reset_input_buffer(self) -> None:
        pass

    def read(self, n: int = 1) -> bytes:
        if not self._buf:
            return b""
        n = min(n, len(self._buf))
        out = bytes(self._buf[:n])
        del self._buf[:n]
        return out

    def write(self, data: bytes) -> int:
        if self.write_exc is not None:
            raise self.write_exc
        self.written.extend(data)
        return len(data)

    def flush(self) -> None:
        pass

    def close(self) -> None:
        self.closed = True


class TestSerialLink(unittest.TestCase):
    def _link(self, fake: FakeSerial) -> SerialLink:
        with patch("serial_link.serial.Serial", return_value=fake):
            return SerialLink("/dev/fake")

    def test_normal_request(self):
        fake = FakeSerial(frame())
        link = self._link(fake)
        sample = link.request_sample(timeout=0.05)
        self.assertIsNotNone(sample)
        self.assertEqual(bytes(fake.written), REQUEST_FRAME)
        self.assertEqual(sample.state, STATE_OK)
        link.close()
        self.assertTrue(fake.closed)

    def test_boot_text_before_magic_is_resynced(self):
        fake = FakeSerial(b"ESP-ROM:esp32c3-api1-20210207\r\n" + frame())
        link = self._link(fake)
        sample = link.request_sample(timeout=0.05)
        self.assertIsNotNone(sample)
        self.assertEqual(sample.state, STATE_OK)
        link.close()

    def test_frame_split_across_reads(self):
        raw = frame(state=0x01, t2_us=123456789, t3_us=123456797)
        fake = FakeSerial(raw)
        link = self._link(fake)
        sample = link.request_sample(timeout=0.05)
        self.assertIsNotNone(sample)
        self.assertEqual(sample.state, 0x01)
        self.assertEqual(sample.t2_us, 123456789)
        link.close()

    def test_timeout_returns_none(self):
        fake = FakeSerial(b"")
        link = self._link(fake)
        sample = link.request_sample(timeout=0.01)
        self.assertIsNone(sample)
        link.close()

    def test_bad_magic_times_out(self):
        fake = FakeSerial(b"\x00\x11" + frame()[2:])
        link = self._link(fake)
        sample = link.request_sample(timeout=0.01)
        self.assertIsNone(sample)
        link.close()

    def test_serial_error_becomes_link_error(self):
        fake = FakeSerial(frame(), write_exc=serial.SerialException("boom"))
        link = self._link(fake)
        with self.assertRaises(LinkError):
            link.request_sample(timeout=0.01)
        link.close()


if __name__ == "__main__":
    unittest.main(verbosity=2)
