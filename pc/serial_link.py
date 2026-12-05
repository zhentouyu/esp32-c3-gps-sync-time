"""
串口发现与 USB 请求/响应。只依赖 pyserial，不做调时、不做日志配置。
"""

from __future__ import annotations

import time
from typing import List, Optional, Tuple

import serial
from serial.tools import list_ports

from time_protocol import (MAGIC, REQUEST_FRAME, RESPONSE_LEN, Sample,
                           make_sample, parse_response)

# ESP32-C3 原生 USB-Serial-JTAG 的 VID/PID。换板子只改这里。
USB_VID = 0x303A
USB_PID = 0x1001

DEFAULT_BAUD = 115200
DEFAULT_TIMEOUT_S = 0.1


class LinkError(RuntimeError):
    """串口打开/读写失败，主循环应关闭串口并退避重连。"""


def matching_ports() -> List[list_ports.ListPortInfo]:
    """按 VID/PID 找设备，不硬编码 COMx（ESP32 复位后 COM 号可能变）。"""
    try:
        ports = list(list_ports.comports())
    except Exception as exc:  # 某些精简环境枚举可能直接抛错
        raise LinkError(f"枚举串口失败：{exc}") from exc
    return [p for p in ports if p.vid == USB_VID and p.pid == USB_PID]


def discover_port() -> str:
    ports = matching_ports()
    if not ports:
        raise LinkError(
            f"未找到 VID:PID {USB_VID:04X}:{USB_PID:04X} 的设备；"
            "请检查 USB 线，或用 --port 显式指定串口"
        )
    # 多个匹配时取第一个；正常只会插一块板。
    return ports[0].device


def format_ports() -> str:
    ports = list(list_ports.comports())
    if not ports:
        return "（没有发现任何串口）"
    lines = []
    for p in ports:
        vid = f"{p.vid:04X}" if p.vid is not None else "????"
        pid = f"{p.pid:04X}" if p.pid is not None else "????"
        lines.append(f"{p.device}  VID:PID={vid}:{pid}  {p.description}")
    return "\n".join(lines)


class SerialLink:
    """一次只允许一个未完成请求；请求前清空接收缓冲，避免旧响应串帧。"""

    def __init__(self, port: str, baud: int = DEFAULT_BAUD,
                 timeout: float = DEFAULT_TIMEOUT_S):
        try:
            self._port = serial.Serial(
                port=port,
                baudrate=baud,
                timeout=timeout,
                write_timeout=timeout,
            )
        except (serial.SerialException, OSError) as exc:
            raise LinkError(f"打开 {port} 失败：{exc}") from exc

        # 不要通过 DTR/RTS 触发 ESP32 复位/下载模式。某些平台上
        # 打开串口会短暂拉高这两根线，这里显式释放。
        try:
            self._port.dtr = False
            self._port.rts = False
        except (serial.SerialException, OSError):
            pass

        # 丢弃打开前驱动缓冲里的旧字节（ROM 日志/上一次响应）。
        try:
            self._port.reset_input_buffer()
        except (serial.SerialException, OSError):
            pass

    @property
    def port(self) -> str:
        return self._port.port

    def close(self) -> None:
        try:
            self._port.close()
        except Exception:
            pass

    def __enter__(self) -> "SerialLink":
        return self

    def __exit__(self, exc_type, exc, tb) -> None:
        self.close()

    def request_sample(self, timeout: float = DEFAULT_TIMEOUT_S) -> Optional[Sample]:
        """
        发一次请求并返回一个 Sample；超时返回 None。

        超时是“丢弃本次样本”，不是断链：主循环继续下一次请求。
        真正的串口错误会抛 LinkError，由主循环关闭串口并退避。
        """
        try:
            # 清掉上一轮可能迟到的响应/噪声，保证本次从请求边界开始。
            self._port.reset_input_buffer()

            # T1 取在 write 之前；reset_input_buffer 的耗时不算进往返。
            t1_wall = time.time()
            t1_perf = time.perf_counter()

            self._port.write(REQUEST_FRAME)
            self._port.flush()

            got = self._read_frame(timeout)
        except (serial.SerialException, OSError) as exc:
            raise LinkError(f"串口读写失败：{exc}") from exc

        if got is None:
            return None

        raw, t4_perf, t4_wall = got
        response = parse_response(raw)
        if response is None:
            # 长度/魔数不对：按规格丢弃本次样本。
            return None
        return make_sample(response, t1_wall, t1_perf, t4_wall, t4_perf)

    def _read_frame(self, timeout: float) -> Optional[Tuple[bytes, float, float]]:
        """
        在 timeout 内找到 AA 55 并收满 19 字节。

        允许响应前有 ROM/bootloader 文本：只在流里找魔数，不要求第一字节
        就是 AA。找到魔数后，T4 取在收满第 19 字节的瞬间。
        """
        deadline = time.perf_counter() + timeout
        buf = bytearray()
        magic_at = -1

        while True:
            now = time.perf_counter()
            if now >= deadline:
                return None

            remaining = max(0.0, deadline - now)
            try:
                self._port.timeout = remaining
                waiting = self._port.in_waiting
                to_read = waiting if waiting > 0 else 1
                if to_read > 64:
                    to_read = 64
                chunk = self._port.read(to_read)
            except (serial.SerialException, OSError) as exc:
                raise LinkError(f"串口读取失败：{exc}") from exc

            if not chunk:
                # read 超时；循环顶部会判断总 deadline。
                continue

            buf.extend(chunk)

            if magic_at < 0:
                idx = buf.find(MAGIC)
                if idx >= 0:
                    magic_at = idx
                elif len(buf) > 256:
                    # 长时间找不到魔数：只留最后一个字节，防止把
                    # 跨两次读取的 AA 55 丢掉，同时避免无限增长。
                    del buf[:-1]

            if magic_at >= 0 and len(buf) - magic_at >= RESPONSE_LEN:
                # T4 尽量贴近“第 19 字节到达”的时刻。
                t4_perf = time.perf_counter()
                t4_wall = time.time()
                frame = bytes(buf[magic_at:magic_at + RESPONSE_LEN])
                return frame, t4_perf, t4_wall
