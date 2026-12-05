"""
USB 二进制协议的纯逻辑：请求常量、19 字节响应解析、样本筛选与偏差计算。

这个模块刻意不导入 serial / ctypes / logging，方便在 Linux 上直接跑单测。
真正的串口读写、Windows 调时分别放在 serial_link.py 和 windows_clock.py。

协议（与 main/usb_protocol.c 一致）：
  请求：AA 55 00 01（4 字节）
  响应：AA 55 | state(1) | T2(int64 LE) | T3(int64 LE)，共 19 字节
"""

from __future__ import annotations

import struct
from dataclasses import dataclass
from typing import List, Optional, Sequence

REQUEST_FRAME = b"\xAA\x55\x00\x01"
RESPONSE_LEN = 19
MAGIC = b"\xAA\x55"

STATE_OK = 0x00        # 锚点有效
STATE_WARN = 0x01      # 降级：PPS 静默 / 未绑定计数超限，仍可外推
STATE_SEVERE = 0x02    # 严重降级，不参与调时
STATE_NEVER = 0x03     # 从未锁定，不参与调时

# 只接受 0~500ms 的往返延迟。正常 USB 往返 <1ms；
# 超过 500ms 基本是主机卡顿/串口异常，选它反而会污染本轮结果。
MAX_ACCEPTABLE_DELAY_S = 0.5


@dataclass(frozen=True)
class Response:
    """从 19 字节响应里解析出的原始字段。"""

    state: int
    t2_us: int
    t3_us: int


@dataclass(frozen=True)
class Sample:
    """一次完整请求/响应，以及主机侧四个时间戳。"""

    state: int
    t2_us: int
    t3_us: int
    t1_wall: float
    t1_perf: float
    t4_wall: float
    t4_perf: float

    @property
    def delay(self) -> float:
        """
        往返延迟，排除 ESP32 内部处理时间。

        Delay = (T4_perf - T1_perf) - (T3 - T2)

        用 perf_counter 而不是 time.time()，因为调时会让墙上时钟跳变，
        而 perf_counter 是单调的，不会把跳变算进延迟。
        """
        return (self.t4_perf - self.t1_perf) - (self.t3_us - self.t2_us) / 1_000_000.0

    @property
    def offset(self) -> float:
        """
        标准 NTP 偏差：Offset = [(T2 - T1_wall) + (T3 - T4_wall)] / 2。

        正值表示 ESP32/GPS 比主机快，负值表示比主机慢。
        主机调时应把时钟设为 host_now + offset。
        """
        return ((self.t2_us / 1_000_000.0 - self.t1_wall) +
                (self.t3_us / 1_000_000.0 - self.t4_wall)) / 2.0


@dataclass(frozen=True)
class Selection:
    """一轮样本的筛选结果，带状态计数，便于日志解释为什么这样选。"""

    best: Optional[Sample]
    ok_count: int
    warn_count: int
    severe_count: int
    never_count: int
    mixed: bool  # True 表示本轮 0x00 不足，按规格混入了 0x01


def parse_response(buf: bytes) -> Optional[Response]:
    """
    只校验长度和魔数，不校验校验和（规格如此）。

    返回 None 表示这 19 字节不是合法响应，调用方应丢弃本次样本。
    """
    if len(buf) != RESPONSE_LEN:
        return None
    if buf[0:2] != MAGIC:
        return None

    # 小端 int64。struct 对负数也按补码解析，和 ESP32 端一致。
    t2_us = struct.unpack_from("<q", buf, 3)[0]
    t3_us = struct.unpack_from("<q", buf, 11)[0]
    return Response(state=buf[2], t2_us=t2_us, t3_us=t3_us)


def make_sample(response: Response, t1_wall: float, t1_perf: float,
                t4_wall: float, t4_perf: float) -> Sample:
    return Sample(
        state=response.state,
        t2_us=response.t2_us,
        t3_us=response.t3_us,
        t1_wall=t1_wall,
        t1_perf=t1_perf,
        t4_wall=t4_wall,
        t4_perf=t4_perf,
    )


def _is_usable(sample: Sample) -> bool:
    if sample.state not in (STATE_OK, STATE_WARN):
        return False
    if sample.t2_us <= 0 or sample.t3_us <= 0:
        return False
    delay = sample.delay
    return 0.0 <= delay <= MAX_ACCEPTABLE_DELAY_S


def select_best(samples: Sequence[Sample],
                min_ok_samples: int = 5) -> Selection:
    """
    按规格选择本轮用于调时的样本。

    - 0x00 数量 >= min_ok_samples：只用 0x00；
    - 否则把 0x01 混进来作为补充；
    - 0x02 / 0x03 永远不参与；
    - 在候选里取 Delay 最小的样本（往返最短，NTP 偏差最可信）。
    """
    ok = [s for s in samples if s.state == STATE_OK]
    warn = [s for s in samples if s.state == STATE_WARN]
    severe = [s for s in samples if s.state == STATE_SEVERE]
    never = [s for s in samples if s.state == STATE_NEVER]

    use_warn = len(ok) < min_ok_samples
    pool: List[Sample] = (ok + warn) if use_warn else list(ok)
    pool = [s for s in pool if _is_usable(s)]

    best = min(pool, key=lambda s: s.delay) if pool else None
    mixed = bool(best is not None and best.state == STATE_WARN and use_warn)

    return Selection(
        best=best,
        ok_count=len(ok),
        warn_count=len(warn),
        severe_count=len(severe),
        never_count=len(never),
        mixed=mixed,
    )


def target_utc_seconds(sample: Sample, now_perf: float) -> float:
    """
    把样本的偏差外推到“现在”，得到应设置的主机 UTC 时间。

    用样本的 T4_wall + offset 作为样本时刻的真值，再用 perf_counter 的
    增量推进到现在，避免在采样和调时之间用 time.time() 引入额外噪声。
    """
    return sample.t4_wall + sample.offset + (now_perf - sample.t4_perf)


def backoff_next(current_s: int) -> int:
    """串口异常退避：1s → 5s → 10s → 30s 封顶。"""
    if current_s < 5:
        return 5
    if current_s < 10:
        return 10
    return 30
