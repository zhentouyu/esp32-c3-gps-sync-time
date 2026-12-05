"""
Windows 端 GPS 对时主程序。

工作方式（与 SPEC.md 一致）：
  1. 按 VID:PID 找 ESP32-C3，打开串口；
  2. 每 1 秒发一次 4 字节请求，连续采 10 次（约 10 秒）；
  3. 本轮样本里取 USB 往返 Delay 最小的一个；
  4. 用该样本算 Offset，|Offset| > 10ms 才用 SetSystemTime 跳变调时；
  5. 串口异常则关闭串口，按 1→5→10→30 秒退避重连。

可选 --serve-ntp：把本机配置成 NTP 服务器（w32time + 防火墙规则），
并根据 GPS 同步质量自动放行/阻断 UDP 123。

Linux 上调试请加 --dry-run：只测量、写日志，不调用 SetSystemTime。
"""

from __future__ import annotations

import argparse
import datetime as _dt
import logging
import os
import sys
import time
from logging.handlers import RotatingFileHandler
from pathlib import Path
from typing import List, Optional

# Windows embeddable Python 的 python313._pth 会启用 isolated 模式，
# 不会自动把“脚本所在目录”加入 sys.path。这里显式加入，保证
# serial_link / time_protocol / windows_clock 这些同目录模块能被导入。
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))

from ntp_server import (NtpServerController, NtpServerError,
                        WindowsNtpBackend)
from serial_link import (DEFAULT_TIMEOUT_S, LinkError, SerialLink,
                         discover_port, format_ports)
from time_protocol import (STATE_OK, Sample, backoff_next, select_best,
                           target_utc_seconds)
from windows_clock import TimeSetError, set_system_time_utc

LOG = logging.getLogger("gps_timesync")

DEFAULT_SAMPLES = 10
DEFAULT_INTERVAL_S = 1.0
DEFAULT_MIN_OK = 5
DEFAULT_THRESHOLD_MS = 10.0
DEFAULT_NTP_UNSYNC_AFTER_S = 30.0

# 日志按 5MB 轮转，保留 5 份；服务长期运行不会把磁盘写满。
LOG_MAX_BYTES = 5 * 1024 * 1024
LOG_BACKUPS = 5


def default_log_path() -> Path:
    """
    Windows 服务用 ProgramData；开发时放脚本目录下。

    服务以 LocalSystem 运行时，脚本目录可能在 Program Files（只读），
    所以不能把日志默认写到脚本旁边。
    """
    if os.name == "nt":
        base = os.environ.get("ProgramData", r"C:\ProgramData")
        return Path(base) / "GpsTimeSync" / "gps_timesync.log"
    return Path(__file__).resolve().parent / "logs" / "gps_timesync.log"


def setup_logging(path: Path, verbose: bool) -> None:
    LOG.setLevel(logging.DEBUG if verbose else logging.INFO)
    for handler in LOG.handlers:
        handler.close()
    LOG.handlers.clear()
    LOG.propagate = False

    fmt = logging.Formatter(
        "%(asctime)s.%(msecs)03d %(levelname)-7s %(message)s",
        datefmt="%Y-%m-%d %H:%M:%S",
    )

    # Windows 服务/无控制台环境下 sys.stdout 可能是 None；
    # 此时只写文件日志，不要让 StreamHandler 初始化失败。
    if sys.stdout is not None:
        console = logging.StreamHandler(stream=sys.stdout)
        console.setFormatter(fmt)
        LOG.addHandler(console)

    path.parent.mkdir(parents=True, exist_ok=True)
    file_handler = RotatingFileHandler(
        str(path), maxBytes=LOG_MAX_BYTES, backupCount=LOG_BACKUPS,
        encoding="utf-8",
    )
    file_handler.setFormatter(fmt)
    LOG.addHandler(file_handler)


def format_utc_us(us: int) -> str:
    try:
        dt = _dt.datetime.fromtimestamp(us / 1_000_000.0, tz=_dt.timezone.utc)
        return dt.strftime("%Y-%m-%d %H:%M:%S.%f")[:-3] + "Z"
    except (OverflowError, OSError, ValueError):
        return f"<invalid {us}>"


def format_utc_s(seconds: float) -> str:
    return format_utc_us(int(seconds * 1_000_000))


def _observe_ntp(ntp: Optional[NtpServerController], good: bool) -> None:
    """把本轮的“能否用于 NTP 供时”告诉控制器；未启用时是空操作。"""
    if ntp is not None:
        ntp.observe(good, time.perf_counter())


def evaluate_round(samples: List[Sample], attempts: int,
                   args: argparse.Namespace, log: logging.Logger,
                   ntp: Optional[NtpServerController] = None) -> bool:
    """
    处理一轮样本，返回本轮是否有可参与调时的样本。

    选择规则和日志都在这里，方便把“为什么调/为什么不调”写清楚。
    NTP 供时比 PC 调时更严格：只有选中的样本是 0x00 且时间已经可信
    （偏差在阈值内，或本 round 调时成功）才算 good。
    """
    sel = select_best(samples, min_ok_samples=args.min_ok)
    dropped = attempts - len(samples)

    log.info(
        "本轮：尝试 %d 次，收到 %d 帧，丢弃 %d；状态 0x00=%d 0x01=%d 0x02=%d 0x03=%d",
        attempts, len(samples), dropped,
        sel.ok_count, sel.warn_count, sel.severe_count, sel.never_count,
    )

    if sel.mixed:
        log.warning(
            "本轮 0x00 只有 %d 条（少于 %d），按规格混入 0x01 样本",
            sel.ok_count, args.min_ok,
        )

    best = sel.best
    if best is None:
        log.warning("本轮没有可参与调时的样本（0x02/0x03 或全部超时/丢弃），跳过")
        _observe_ntp(ntp, False)
        return False

    log.info(
        "选中：state=0x%02X delay=%.3fms offset=%+.3fms T2=%s",
        best.state, best.delay * 1000.0, best.offset * 1000.0,
        format_utc_us(best.t2_us),
    )

    threshold_s = args.threshold_ms / 1000.0
    if abs(best.offset) <= threshold_s:
        log.info("偏差 %+.3fms 在阈值 %.1fms 内，本轮不调时",
                 best.offset * 1000.0, args.threshold_ms)
        _observe_ntp(ntp, best.state == STATE_OK)
        return True

    target = target_utc_seconds(best, time.perf_counter())
    log.warning("偏差 %+.3fms 超过阈值 %.1fms，准备调时 → %s",
                best.offset * 1000.0, args.threshold_ms, format_utc_s(target))

    if args.dry_run:
        log.info("dry-run：跳过 SetSystemTime（本次本应跳变 %+.3fms）",
                 best.offset * 1000.0)
        _observe_ntp(ntp, False)
        return True

    try:
        set_system_time_utc(target)
    except TimeSetError as exc:
        # 调时失败不关串口：下一轮还能继续测量，权限问题会持续报错。
        # 返回 False 让 `--once` 用非零退出码暴露权限/API 问题。
        log.error("调时失败：%s", exc)
        _observe_ntp(ntp, False)
        return False

    log.warning("调时完成：目标 UTC=%s", format_utc_s(target))
    _observe_ntp(ntp, best.state == STATE_OK)
    return True


def run_session(link: SerialLink, args: argparse.Namespace,
                log: logging.Logger,
                ntp: Optional[NtpServerController] = None) -> bool:
    """
    连续采样：每 interval 秒一次，每 samples 次处理一轮。

    用 perf_counter 调度，因为调时会让 time.time() 跳变，不能拿墙上时钟
    来算“下一次请求还有多久”。
    """
    next_t = time.perf_counter()
    attempts = 0
    samples: List[Sample] = []

    while True:
        now = time.perf_counter()
        # 如果进程被挂起/机器睡眠超过一个周期，不要为了“补课”
        # 连续发一串请求；直接从现在重新对齐。
        if next_t < now - args.interval:
            next_t = now
        if next_t > now:
            time.sleep(next_t - now)
        next_t += args.interval

        sample = link.request_sample(timeout=DEFAULT_TIMEOUT_S)
        attempts += 1

        if sample is None:
            log.debug("第 %d 次请求超时或帧无效，丢弃本次样本", attempts)
        else:
            samples.append(sample)
            if sample.t2_us > 0 and sample.t3_us > 0:
                log.debug("样本：state=0x%02X delay=%.3fms offset=%+.3fms",
                          sample.state, sample.delay * 1000.0,
                          sample.offset * 1000.0)
            else:
                # 0x03（从未锁定）的 T2/T3 是 0，Offset 会算出一个
                # 巨大的负数（等于 -Unix 纪元/2），没有意义，不要打印。
                log.debug("样本：state=0x%02X（T2/T3=0，无有效时间），仅计入状态",
                          sample.state)

        # 即使本轮还没结束，也要每秒检查一次 NTP 超时；
        # 串口半死不活、全是超时样本时尤其重要。
        if ntp is not None:
            ntp.tick(time.perf_counter())

        if attempts >= args.samples:
            had_usable = evaluate_round(samples, attempts, args, log, ntp)
            if args.once:
                return had_usable
            attempts = 0
            samples = []

            # 如果本轮处理（含可能的 SetSystemTime）耗时超过一个采样周期，
            # 不要为了“补课”连续发请求，直接把下一拍对齐到现在。
            if next_t < time.perf_counter() - args.interval:
                next_t = time.perf_counter()


def sleep_with_ntp(seconds: float, ntp: Optional[NtpServerController]) -> None:
    """
    退避等待时也保持 NTP 超时检查。

    串口断开后可能等 30 秒；如果直接 time.sleep(30)，NTP 会晚 30 秒才阻断。
    这里每秒 tick 一次，保证 --ntp-unsync-after 仍然有效。
    """
    end = time.perf_counter() + seconds
    while True:
        now = time.perf_counter()
        if ntp is not None:
            ntp.tick(now)
        remaining = end - now
        if remaining <= 0:
            return
        time.sleep(min(1.0, remaining))


def run(args: argparse.Namespace, log: logging.Logger) -> int:
    if args.serve_ntp and os.name != "nt":
        log.error("--serve-ntp 只在 Windows 上可用")
        return 2
    if args.serve_ntp and args.dry_run:
        log.error("--serve-ntp 不能和 --dry-run 一起使用")
        return 2
    if not args.dry_run and os.name != "nt":
        log.error("当前不是 Windows，SetSystemTime 不可用；请加 --dry-run")
        return 2

    ntp: Optional[NtpServerController] = None
    if args.serve_ntp:
        try:
            ntp = NtpServerController(
                WindowsNtpBackend(),
                unsync_after_s=args.ntp_unsync_after,
                log=log,
            )
            ntp.start(time.perf_counter())
        except NtpServerError as exc:
            log.error("启用 NTP 服务器失败：%s", exc)
            return 2

    backoff_s = 1
    try:
        while True:
            link: Optional[SerialLink] = None
            try:
                port = args.port or discover_port()
                link = SerialLink(port)
                log.info("串口已打开：%s", port)
                backoff_s = 1  # 成功打开即复位退避

                had_usable = run_session(link, args, log, ntp)
                if args.once:
                    return 0 if had_usable else 1

            except LinkError as exc:
                log.warning("串口异常：%s；%d 秒后重试", exc, backoff_s)
                if args.once:
                    return 1
            finally:
                if link is not None:
                    link.close()

            sleep_with_ntp(backoff_s, ntp)
            backoff_s = backoff_next(backoff_s)

    except KeyboardInterrupt:
        log.info("收到 Ctrl+C，退出")
        return 0
    finally:
        if ntp is not None:
            try:
                ntp.close()
            except NtpServerError as exc:
                log.error("退出时阻断 NTP 失败：%s", exc)


def build_parser() -> argparse.ArgumentParser:
    p = argparse.ArgumentParser(
        description="ESP32-C3 GPS 高精度对时（USB 二进制协议）",
    )
    p.add_argument("--port", help="串口，如 COM5 或 /dev/ttyACM0；默认按 VID:PID 自动发现")
    p.add_argument("--list-ports", action="store_true", help="列出所有串口后退出")
    p.add_argument("--dry-run", action="store_true", help="只测量/写日志，不调用 SetSystemTime")
    p.add_argument("--once", action="store_true", help="只跑一轮（约 samples 秒）后退出")
    p.add_argument("--samples", type=int, default=DEFAULT_SAMPLES,
                   help=f"每轮采样次数，默认 {DEFAULT_SAMPLES}")
    p.add_argument("--interval", type=float, default=DEFAULT_INTERVAL_S,
                   help=f"采样间隔秒，默认 {DEFAULT_INTERVAL_S}")
    p.add_argument("--min-ok", type=int, default=DEFAULT_MIN_OK,
                   help=f"0x00 样本达到多少条才不再混用 0x01，默认 {DEFAULT_MIN_OK}")
    p.add_argument("--threshold-ms", type=float, default=DEFAULT_THRESHOLD_MS,
                   help=f"超过多少毫秒才调时，默认 {DEFAULT_THRESHOLD_MS}")
    p.add_argument("--serve-ntp", "--ntp-server", dest="serve_ntp",
                   action="store_true",
                   help="把本机作为 NTP 服务器（w32time + 防火墙；仅 Windows，需管理员）")
    p.add_argument("--ntp-unsync-after", type=float,
                   default=DEFAULT_NTP_UNSYNC_AFTER_S,
                   help="超过多少秒没有有效 GPS 同步就阻断 NTP，"
                        f"默认 {DEFAULT_NTP_UNSYNC_AFTER_S:.0f}")
    p.add_argument("--log-file", help="日志文件；默认 Windows ProgramData 或脚本旁 logs/")
    p.add_argument("--verbose", action="store_true", help="输出每条样本的 DEBUG 日志")
    return p


def main(argv: Optional[List[str]] = None) -> int:
    parser = build_parser()
    args = parser.parse_args(argv)

    if args.samples < 1:
        parser.error("--samples 必须 >= 1")
    if args.interval <= 0:
        parser.error("--interval 必须 > 0")
    if args.min_ok < 0:
        parser.error("--min-ok 必须 >= 0")
    if args.threshold_ms < 0:
        parser.error("--threshold-ms 必须 >= 0")
    if args.ntp_unsync_after <= 0:
        parser.error("--ntp-unsync-after 必须 > 0")
    if args.serve_ntp and args.dry_run:
        parser.error("--serve-ntp 不能和 --dry-run 一起使用")

    if args.list_ports:
        print(format_ports())
        return 0

    log_path = Path(args.log_file) if args.log_file else default_log_path()
    try:
        setup_logging(log_path, args.verbose)
    except OSError as exc:
        print(f"无法初始化日志文件 {log_path}: {exc}", file=sys.stderr)
        return 2

    LOG.info("GPS 对时启动：samples=%d interval=%.2fs min_ok=%d threshold=%.1fms "
             "dry_run=%s serve_ntp=%s ntp_unsync_after=%.0fs log=%s",
             args.samples, args.interval, args.min_ok,
             args.threshold_ms, args.dry_run, args.serve_ntp,
             args.ntp_unsync_after, log_path)

    return run(args, LOG)


if __name__ == "__main__":
    sys.exit(main())
