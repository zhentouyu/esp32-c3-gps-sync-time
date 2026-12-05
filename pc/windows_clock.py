"""
Windows 调时：ctypes 调 kernel32.SetSystemTime，传 UTC 的 SYSTEMTIME。

为什么不用 `os.system('date ...')`：
  - 依赖外部命令和区域格式，服务里不可靠；
  - SetSystemTime 是原子跳变，直接接受 UTC，毫秒精度，符合本切片要求。

注意：SetSystemTime 需要 SE_SYSTEMTIME_NAME 特权。按规格用 NSSM 以
LocalSystem 运行即可；普通用户/未提权进程会收到 ERROR_PRIVILEGE_NOT_HELD。
"""

from __future__ import annotations

import math
import os
import time
from typing import Tuple


class TimeSetError(RuntimeError):
    """调时失败（无权限、非 Windows、时间值异常）。"""


def split_unix_seconds(utc_seconds: float) -> Tuple[int, int, int, int, int, int, int]:
    """
    把 Unix 秒拆成 (year, month, day, hour, minute, second, millisecond)。

    取整到毫秒，和 SYSTEMTIME 的分辨率一致；123.9996 秒要进位到 124ms，
    不能截断成 123ms。
    """
    if not math.isfinite(utc_seconds):
        raise TimeSetError(f"UTC 时间不是有限值：{utc_seconds!r}")

    whole = math.floor(utc_seconds)
    ms = int(round((utc_seconds - whole) * 1000.0))
    if ms >= 1000:
        whole += 1
        ms -= 1000
    elif ms < 0:  # 理论上 floor 后不会发生，防御式处理
        whole -= 1
        ms += 1000

    tm = time.gmtime(whole)
    if not (2020 <= tm.tm_year <= 2200):
        raise TimeSetError(f"拒绝设置异常年份：{tm.tm_year}")

    return (tm.tm_year, tm.tm_mon, tm.tm_mday,
            tm.tm_hour, tm.tm_min, tm.tm_sec, ms)


if os.name == "nt":
    import ctypes
    from ctypes import wintypes

    class SYSTEMTIME(ctypes.Structure):
        _fields_ = [
            ("wYear", wintypes.WORD),
            ("wMonth", wintypes.WORD),
            ("wDayOfWeek", wintypes.WORD),
            ("wDay", wintypes.WORD),
            ("wHour", wintypes.WORD),
            ("wMinute", wintypes.WORD),
            ("wSecond", wintypes.WORD),
            ("wMilliseconds", wintypes.WORD),
        ]

    _kernel32 = ctypes.WinDLL("kernel32", use_last_error=True)
    _kernel32.SetSystemTime.argtypes = [ctypes.POINTER(SYSTEMTIME)]
    _kernel32.SetSystemTime.restype = wintypes.BOOL

    def set_system_time_utc(utc_seconds: float) -> None:
        year, month, day, hour, minute, second, ms = split_unix_seconds(utc_seconds)

        st = SYSTEMTIME()
        st.wYear = year
        st.wMonth = month
        st.wDayOfWeek = 0  # SetSystemTime 忽略该字段
        st.wDay = day
        st.wHour = hour
        st.wMinute = minute
        st.wSecond = second
        st.wMilliseconds = ms

        if not _kernel32.SetSystemTime(ctypes.byref(st)):
            err = ctypes.get_last_error()
            raise TimeSetError(
                f"SetSystemTime 失败：Windows 错误 {err} "
                f"({ctypes.FormatError(err)})；需要 LocalSystem/管理员权限"
            )

else:
    def set_system_time_utc(utc_seconds: float) -> None:
        raise TimeSetError("SetSystemTime 只在 Windows 上可用；Linux 调试请用 --dry-run")
