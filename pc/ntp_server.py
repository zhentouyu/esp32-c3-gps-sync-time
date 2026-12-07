"""
Windows NTP 服务器控制。

实际供时由 Windows 自带的 w32time 完成；Python 只负责三件事：
  1. 把 w32time 配成「只用本机时钟供时、不再向外部 NTP 同步」；
  2. 创建/更新两条防火墙规则；
  3. 根据 GPS 同步质量启用/关闭「阻断 UDP 123」规则。

为什么要 Type=NoSync：
  w32time 同时有客户端和服务端两个角色。如果它还在向 time.windows.com
  同步，就会和 GPS 对时客户端抢系统时钟。NoSync 只关掉客户端同步，
  服务端 NtpServer 仍然可以响应请求。

安全策略：
  - 进程启动时先阻断 UDP 123，直到收到第一轮可信的 0x00 样本；
  - 之后 GPS 降级/失联超过 --ntp-unsync-after 秒才阻断；
  - 恢复 0x00 后自动放行；
  - 进程正常退出时重新阻断，避免服务停了还在供旧时间。
"""

from __future__ import annotations

import logging
import os
import subprocess
from typing import Protocol

# Windows 下不弹子进程控制台窗口；Linux 上该常量不存在，置 0 即可。
CREATE_NO_WINDOW = getattr(subprocess, "CREATE_NO_WINDOW", 0)

_SYSTEM_ROOT = os.environ.get("SystemRoot", r"C:\Windows")
_POWERSHELL = os.path.join(
    _SYSTEM_ROOT, "System32", "WindowsPowerShell", "v1.0", "powershell.exe"
)
_REG = os.path.join(_SYSTEM_ROOT, "System32", "reg.exe")

ALLOW_RULE = "NTP Allow"
BLOCK_RULE = "NTP Block (unsynced)"

_W32TIME_KEY = r"HKLM\SYSTEM\CurrentControlSet\Services\W32Time"
_NTP_SERVER_KEY = _W32TIME_KEY + r"\TimeProviders\NtpServer"
_CONFIG_KEY = _W32TIME_KEY + r"\Config"
_PARAMS_KEY = _W32TIME_KEY + r"\Parameters"


class NtpServerError(RuntimeError):
    """w32time 或防火墙配置失败。"""


class NtpBackend(Protocol):
    def configure_server(self) -> None: ...
    def ensure_rules(self) -> None: ...
    def set_blocked(self, blocked: bool) -> None: ...


class WindowsNtpBackend:
    """真正执行 Windows 命令的 backend；只在 Windows 上实例化。"""

    def _run(self, args: list[str], description: str, timeout: int = 60) -> str:
        try:
            proc = subprocess.run(
                args,
                capture_output=True,
                text=True,
                timeout=timeout,
                creationflags=CREATE_NO_WINDOW,
            )
        except (OSError, subprocess.TimeoutExpired) as exc:
            raise NtpServerError(f"{description} 失败：{exc}") from exc

        if proc.returncode != 0:
            detail = (proc.stderr or proc.stdout or "").strip()
            raise NtpServerError(
                f"{description} 失败（exit={proc.returncode}）：{detail}"
            )
        return proc.stdout

    def _powershell(self, script: str, description: str) -> None:
        self._run(
            [
                _POWERSHELL,
                "-NoProfile",
                "-NonInteractive",
                "-ExecutionPolicy",
                "Bypass",
                "-Command",
                script,
            ],
            description,
        )

    def configure_server(self) -> None:
        # 自动启动是 w32time 供时的前提；如果安装服务时用了
        # -DisableW32Time，这里会把它重新拉起来。
        self._run(
            [_REG, "add", _W32TIME_KEY, "/v", "Start", "/t", "REG_DWORD", "/d", "2", "/f"],
            "设置 w32time 自动启动",
        )
        self._run(
            [_REG, "add", _NTP_SERVER_KEY, "/v", "Enabled", "/t", "REG_DWORD", "/d", "1", "/f"],
            "启用 w32time NtpServer",
        )
        self._run(
            [_REG, "add", _CONFIG_KEY, "/v", "AnnounceFlags", "/t", "REG_DWORD", "/d", "5", "/f"],
            "设置 AnnounceFlags=5",
        )
        # 不让 w32time 自己校时，否则会和 GPS 客户端抢时钟。
        self._run(
            [_REG, "add", _PARAMS_KEY, "/v", "Type", "/t", "REG_SZ", "/d", "NoSync", "/f"],
            "设置 w32time Type=NoSync",
        )
        self._powershell(
            "$ErrorActionPreference = 'Stop'; "
            "Set-Service -Name w32time -StartupType Automatic; "
            "Restart-Service -Name w32time -Force",
            "启用并重启 w32time",
        )

    def ensure_rules(self) -> None:
        script = f"""
$ErrorActionPreference = 'Stop'
if (-not (Get-NetFirewallRule -DisplayName '{ALLOW_RULE}' -ErrorAction SilentlyContinue)) {{
    New-NetFirewallRule -DisplayName '{ALLOW_RULE}' -Direction Inbound -Protocol UDP -LocalPort 123 -Action Allow | Out-Null
}}
Set-NetFirewallRule -DisplayName '{ALLOW_RULE}' -Enabled True
if (-not (Get-NetFirewallRule -DisplayName '{BLOCK_RULE}' -ErrorAction SilentlyContinue)) {{
    New-NetFirewallRule -DisplayName '{BLOCK_RULE}' -Direction Inbound -Protocol UDP -LocalPort 123 -Action Block | Out-Null
}}
"""
        self._powershell(script, "创建 NTP 防火墙规则")

    def set_blocked(self, blocked: bool) -> None:
        # 注意：-Enabled 的参数类型是 NetSecurity.Enabled 枚举，不是 Boolean。
        # 传 PowerShell 的 $true/$false 会在部分 Windows 版本上报
        # "无法将 System.Boolean 转换为 NetSecurity.Enabled"。
        # 裸词 True/False 会被转换成枚举成员。
        value = "True" if blocked else "False"
        self._powershell(
            "$ErrorActionPreference = 'Stop'; "
            f"Set-NetFirewallRule -DisplayName '{BLOCK_RULE}' -Enabled {value}",
            "切换 NTP 阻断规则",
        )


class NtpServerController:
    """
    纯逻辑控制器；backend 可注入，方便在 Linux 上跑单测。

    `now` 必须是单调秒（time.perf_counter()），不能用 time.time()：
    调时会让墙上时钟跳变，可能瞬间触发/取消阻断。
    """

    def __init__(self, backend: NtpBackend, unsync_after_s: float = 30.0,
                 log: logging.Logger | None = None) -> None:
        if unsync_after_s <= 0:
            raise ValueError("unsync_after_s 必须 > 0")
        self._backend = backend
        self._unsync_after_s = float(unsync_after_s)
        self._log = log or logging.getLogger("gps_timesync.ntp")
        self._started = False
        self._blocked = True
        self._last_good: float | None = None

    @property
    def serving(self) -> bool:
        return self._started and not self._blocked

    def start(self, now: float) -> None:
        # 先建规则并阻断，再启动/重启 w32time。
        # 这样即使 configure_server 失败，也不会留下一个无保护的供时端口。
        self._backend.ensure_rules()
        self._backend.set_blocked(True)
        self._backend.configure_server()
        self._blocked = True
        self._last_good = None
        self._started = True
        self._log.info(
            "NTP 服务器模式已启用：w32time NoSync，首次 GPS 同步前阻断 UDP 123"
        )

    def observe(self, good: bool, now: float) -> None:
        """一轮采样结束后调用；good 表示本轮可用于 NTP 供时。"""
        if not self._started:
            return
        if good:
            self._last_good = now
            self._set_blocked(False, "GPS 时间同步有效")
        else:
            self.tick(now)

    def tick(self, now: float) -> None:
        """周期性调用；即使没有采样（串口断开）也能在超时后阻断。"""
        if not self._started or self._last_good is None:
            return
        if not self._blocked and (now - self._last_good) > self._unsync_after_s:
            self._set_blocked(
                True,
                f"超过 {self._unsync_after_s:.0f}s 未获得有效 GPS 同步",
            )

    def close(self) -> None:
        if not self._started:
            return
        self._set_blocked(True, "进程退出")
        self._started = False

    def _set_blocked(self, blocked: bool, reason: str) -> None:
        if blocked == self._blocked:
            return
        try:
            self._backend.set_blocked(blocked)
        except NtpServerError as exc:
            # 防火墙切换失败不拖垮 GPS 对时主循环；保留旧状态，
            # 下一次 tick/observe 会继续重试。
            self._log.error("切换 NTP 防火墙规则失败（下次重试）：%s", exc)
            return
        self._blocked = blocked
        if blocked:
            self._log.warning("阻断 NTP 服务（UDP 123）：%s", reason)
        else:
            self._log.info("放行 NTP 服务（UDP 123）：%s", reason)
