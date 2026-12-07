# PC 端对时与 Windows 部署

Windows 端读取 ESP32-C3 的 19 字节 UTC 响应，按 NTP 公式估算偏差，
偏差超过 10ms 时用 `kernel32.SetSystemTime` 跳变调时。
项目总览见 [../README.md](../README.md)。

## 文件

| 文件 | 职责 |
|---|---|
| `gps_timesync.py` | 主程序：串口重连、1 秒采样、10 样本一轮、调时、日志 |
| `time_protocol.py` | 纯逻辑：19 字节响应解析、Delay/Offset、样本筛选、退避 |
| `serial_link.py` | 串口发现（VID:PID）、请求/响应、魔数重同步、超时 |
| `windows_clock.py` | `SetSystemTime` 的 ctypes 封装；非 Windows 下报错 |
| `ntp_server.py` | 可选 NTP 服务器：w32time 配置、防火墙放行/阻断、同步状态机 |
| `test_time_protocol.py` | 30 条纯逻辑单测 |
| `test_serial_link.py` | 6 条假串口分帧/超时/错误单测 |
| `test_ntp_server.py` | 10 条 NTP 控制器/脚本单测 |
| `build_bundle.py` | 组装 Windows 离线部署包（Python + pyserial + NSSM） |
| `service/install_service.ps1` | 以 LocalSystem 安装 NSSM 服务 |
| `service/uninstall_service.ps1` | 停止并删除服务 |
| `service/run_timesync.cmd` | 前台运行/验证入口 |
| `service/README.txt` | 随包发给 Windows 操作员的简短说明 |
| `vendor/` | 固定版本的 Python embeddable、pyserial wheel、NSSM |
| `requirements.txt` | pyserial |

## 依赖

开发机（Linux/Windows）跑脚本或单测：

- Python 3.9+
- pyserial

```bash
python -m pip install -r requirements.txt
```

Windows 部署包不使用系统 Python，也不联网安装；`build_bundle.py` 会把
`vendor/` 里的 Python 3.13.12 embeddable 和 pyserial 直接组装进去。

**必须是 Python 3.13+**：Python ≤3.12 在 Windows 上 `time.time()` 只有约
15.6ms 分辨率，会直接污染 `Offset`。3.13 起改用
`GetSystemTimePreciseAsFileTime()`，详见 [vendor/README.md](vendor/README.md)。

## 用法

先列出串口，确认能看到 `VID:PID=303A:1001`：

```bash
python -u gps_timesync.py --list-ports
```

Linux 上调试必须加 `--dry-run`（只测量、写日志，不调用 `SetSystemTime`）：

```bash
# 只跑一轮，约 10 秒
python -u gps_timesync.py --once --dry-run

# 持续测量
python -u gps_timesync.py --dry-run
```

Windows（管理员或 LocalSystem）：

```bash
# 先跑一轮验证
python -u gps_timesync.py --once

# 持续运行
python -u gps_timesync.py

# 同时作为 NTP 服务器（需管理员；不能和 --dry-run 同用）
python -u gps_timesync.py --serve-ntp
```

串口默认按 VID/PID `303A:1001` 自动发现；设备复位后 COM 号变化也能重新找到。
也可以显式指定：

```bash
python -u gps_timesync.py --port COM5
```

## 算法

每个采样周期：

1. 清空接收缓冲；
2. 记 `T1_wall = time.time()`、`T1_perf = time.perf_counter()`；
3. 写 `AA 55 00 01`；
4. 在 100ms 内收满 19 字节，记 `T4_perf`、`T4_wall`；
5. 失败则丢弃本次样本。

每 10 次采样处理一轮：

- `Delay = (T4_perf - T1_perf) - (T3 - T2)`；
- `Offset = [(T2 - T1_wall) + (T3 - T4_wall)] / 2`；
- 0x00 样本 >= `--min-ok`（默认 5）时只用 0x00；
- 0x00 不足时按规格混入 0x01；
- 0x02 / 0x03 只记日志，不参与调时；
- 在候选样本里取 **Delay 最小** 的一个；
- `|Offset| > 10ms` 才调时，目标时间为
  `T4_wall + Offset + (now_perf - T4_perf)`；
- 调时使用 UTC 的 `SYSTEMTIME`，毫秒精度。

`Delay` 用 `perf_counter` 而不是 `time.time()`，因为调时会让墙上时钟跳变；
`Offset` 必须用 `time.time()`，因为它算的是绝对 UTC 偏差。

## 日志

- 默认 Windows：`%ProgramData%\GpsTimeSync\gps_timesync.log`
- 默认 Linux：脚本旁 `logs/gps_timesync.log`
- 5MB 轮转，保留 5 份
- 控制台同步输出；服务里用 `python -u` 保证实时落盘

## 状态处理

| 状态 | 含义 | 是否参与调时 |
|---|---|---|
| `0x00` | 锚点有效 | 优先 |
| `0x01` | 降级（PPS 静默/未绑定计数超限），仍外推 | 0x00 不足时补充 |
| `0x02` | 严重降级 | 否 |
| `0x03` | 从未锁定 | 否 |

ESP32 复位/串口重新打开后的前约 2 秒通常会返回 `0x03`；一轮 10 个样本里
只要 0x00 达到 5 条，就不会把 0x03 混进来。

## 注意事项

- **不要和 Windows Time 服务抢时钟**：使用本脚本前建议把 `w32time` 设为手动/停止，
  否则两个调时源会互相拉扯。安装脚本支持 `-DisableW32Time`。
- **权限**：`SetSystemTime` 需要 `SE_SYSTEMTIME_NAME`。按规格用 NSSM 以 LocalSystem
  运行即可；普通命令行窗口可能报 `ERROR_PRIVILEGE_NOT_HELD`。
- **打开串口可能让 ESP32 复位**：脚本会先看到几条 `0x03`，属于正常现象；不会误调时。
- **10ms 跳变阈值**：这是规格要求。Windows `SYSTEMTIME` 只有毫秒分辨率，
  10ms 以下不调时是为了避免每个周期都抖动。
- **NTP 不是参考**：本脚本相信 GPS；主机自身的 NTP 可能偏差几十毫秒。
- **PC 端不配置 GPS**：星座/波特率/NMEA 句子由 ESP32 固件在启动时负责。

## Windows 部署

### 1. 组装部署包

在 Linux 或 Windows 开发机上（只需 Python，不需要联网）：

```bash
python pc/build_bundle.py
```

输出：

```text
dist/GpsTimeSync-windows-x64.zip     # 约 11MB，拷到 Windows
dist/GpsTimeSync/                    # 解压后的目录，便于检查
```

包内布局：

```text
GpsTimeSync/
  python/                 Python 3.13.12 embeddable + pyserial
  app/                    gps_timesync.py 等 5 个脚本
  nssm/nssm.exe           NSSM 2.24 win64
  logs/                   NSSM 捕获的 stdout/stderr
  run_timesync.cmd        前台运行入口
  install_service.ps1     安装服务
  uninstall_service.ps1   卸载服务
  VERSION.txt             三个依赖的 sha256
```

`build_bundle.py` 会把 pyserial wheel 直接解压进
`python/Lib/site-packages`，并修改 `python313._pth` 启用该路径。
embeddable Python 不带 pip，这样组装不需要网络。

`._pth` 还会加入 `..\app`。原因是：**只要存在 `._pth`，Python 就进入 isolated
模式，不会把脚本所在目录加入 `sys.path`，也会忽略 `PYTHONPATH`**。如果只放
`Lib\site-packages`，`gps_timesync.py` 能找到 pyserial，却找不到同目录的
`serial_link.py`。`gps_timesync.py` 自身也会在导入前显式插入脚本目录，双保险。

### 2. 在 Windows 上先前台验证

把 zip 拷到 Windows x64，解压后进入 `GpsTimeSync` 目录。
在**管理员** PowerShell 中：

```powershell
# 如果 zip 是从浏览器/网络位置拷来的，先去掉“阻止”标记
Get-ChildItem -Recurse | Unblock-File

# 这一轮会真正调用 SetSystemTime，需要管理员权限
.\run_timesync.cmd --once --verbose
echo "exit=$LASTEXITCODE"
```

期望看到：

- `串口已打开：COMx`
- `选中：state=0x00 delay=... offset=...`
- 偏差超过 10ms 时出现 `调时完成`；否则出现 `在阈值内，本轮不调时`
- `$LASTEXITCODE` 为 `0`

如果报 `SetSystemTime 失败 ... ERROR_PRIVILEGE_NOT_HELD`，说明当前窗口没有
管理员权限；服务方式（LocalSystem）不会有这个问题。

> 前台验证会直接跳变系统时钟。只做 GPS 对时且 `w32time` 正在调时时，
> 建议先 `Stop-Service w32time`；如果要使用 `--serve-ntp`，不要停 w32time，
> 由脚本把它设为 `NoSync`。

### 3. 安装为 Windows 服务

在管理员 PowerShell 中：

```powershell
# 推荐：同时停止并禁用 w32time，避免两个调时源互相拉扯
.\install_service.ps1 -DisableW32Time

# 或者只装服务，不动 w32time
.\install_service.ps1

# 同时作为 NTP 服务器（不能和 -DisableW32Time 同用）
.\install_service.ps1 -ServeNtp
.\install_service.ps1 -ServeNtp -NtpUnsyncAfter 60
```

脚本会：

- 用 NSSM 注册服务 `GpsTimeSync`；
- 以 **LocalSystem** 运行（具备 `SE_SYSTEMTIME_NAME`）；
- 命令行固定为 `python.exe -u app\gps_timesync.py`；`-ServeNtp` 时追加
  `--serve-ntp --ntp-unsync-after N`；
- 设置 `AppDirectory`，因此不依赖当前目录；
- 把 stdout/stderr 写到包内 `logs/`，并做 5MB 轮转；
- 服务异常退出后 5 秒自动重启；
- 设为自动启动。

如果 PowerShell 禁止执行脚本，用：

```powershell
powershell -ExecutionPolicy Bypass -File .\install_service.ps1 -DisableW32Time
```

检查运行状态：

```powershell
Get-Service GpsTimeSync
Get-Content "$env:ProgramData\GpsTimeSync\gps_timesync.log" -Tail 30 -Wait
Get-Content .\logs\service-stderr.log -Tail 30 -Wait
```

服务启动时如果 GPS 还没插上，脚本会按 1→5→10→30 秒退避重连，
不会退出；插上后自动发现 `VID:PID=303A:1001`。

### 服务运行后的行为

- **后台常驻**：以 LocalSystem 运行，无窗口；开机自启，用户登录前就开始。
- **找串口**：按 VID:PID `303A:1001` 枚举，不依赖 COM 号；找不到就
  1→5→10→30 秒退避，30 秒封顶，成功后复位为 1 秒。
- **首帧可能超时**：打开串口会让 ESP32 USB-CDC 复位，第一次请求常常丢弃；
  约 1 秒后恢复，10 次采样仍有 9 条，不影响结果。
- **持续采样**：每 1 秒发一次请求，10 次为一轮（约 10 秒）；`0x00` 优先，
  `0x00` 少于 5 条时混入 `0x01`，`0x02/0x03` 只记日志、不参与。
- **调时策略**：每轮取往返 `Delay` 最小的样本；`|Offset| > 10ms` 才调用
  `SetSystemTime` 跳变，否则本轮不动。最多每轮调一次。
- **拔插/异常**：串口读写失败会关闭端口，按退避重连；重新插拔后即使 COM 号
  变了也能按 VID:PID 找回。
- **崩溃重启**：NSSM 配置为异常退出后 5 秒重启；`Stop-Service` 是正常停止，
  不会触发重启。
- **日志**：应用日志 `%ProgramData%\GpsTimeSync\gps_timesync.log`（5MB × 5）；
  NSSM 捕获的 stdout/stderr 在包内 `logs/`（5MB 轮转）。
- **不做的事**：不配置 GPS 模块、默认不使用 NTP、不自动更新、不创建计划任务；
  只读取 ESP32 的 GPS 时间并调 Windows 时钟。启用 `--serve-ntp` 时才会
  通过 w32time 对外供时。
- **注意事项**：不要同时跑前台 `run_timesync.cmd`；未启用 `--serve-ntp` 时
  不要和 `w32time` 同时调时；服务目录不要在运行中移动或删除。

### 4. 升级与卸载

升级：停服务 → 覆盖 `app/`（和需要更新的 `python/`）→ 启服务。

```powershell
Stop-Service GpsTimeSync
# 覆盖文件...
Start-Service GpsTimeSync
```

卸载：

```powershell
.\uninstall_service.ps1
```

卸载不会自动恢复 `w32time`。需要恢复时：

```powershell
Set-Service w32time -StartupType Automatic
Start-Service w32time
```

### 5. 部署注意

- **Windows 10/11 x64**：`vendor` 里的 Python 是 `amd64` 版本。ESP32-C3 的
  USB-Serial-JTAG 在 Windows 10/11 上使用系统自带 CDC 驱动；更老的系统可能需要装驱动。
- **不要同时跑前台和服务**：两者会抢同一个串口，后打开的一方会报错；升级/验证时先
  `Stop-Service GpsTimeSync`。
- **`w32time` 冲突**：本脚本和 Windows 自带时间服务不能同时调时；只做 GPS
  对时时用 `-DisableW32Time`。如果要对外供时，改用 `-ServeNtp`：脚本会把
  w32time 设为 `NoSync` 并只启用其 NTP 服务端。
- **NSSM 版本**：NSSM 2.24 是 2014 年的稳定版，Windows 10/11 可用。
- **日志路径**：应用日志在 `%ProgramData%\GpsTimeSync\gps_timesync.log`；
  服务层 stdout/stderr 在包内 `logs/`。LocalSystem 对 `%ProgramData%` 有写权限。
- **不要用 `pythonw.exe`**：需要控制台语义接收 NSSM 的停止信号；
  `run_timesync.cmd` 和 NSSM 都用 `python.exe`。
- **Windows 前台调时已验证，服务/NTP 模式待验证**：2026-12-05 在 Windows 真机
  `--once` 调时成功（`SetSystemTime` 返回成功，`exit=0`）。NSSM 服务安装、
  LocalSystem 权限、服务自启、COM 号重枚举，以及 `--serve-ntp` 的 w32time/
  防火墙行为还需要在目标设备补测。

## 作为 NTP 服务器（可选）

Windows 上可以同时把本机作为 NTP 服务器。实际供时由 Windows 自带的
**w32time** 完成，Python 只负责配置和开关：

- `NtpServer\Enabled=1`
- `AnnounceFlags=5`
- `Parameters\Type=NoSync`：w32time 不再向外部 NTP 同步，避免和 GPS 抢时钟
- w32time 设为自动启动并重启
- 防火墙入站 UDP 123：
  - `NTP Allow`：允许
  - `NTP Block (unsynced)`：阻断；启用时优先于允许规则

命令：

```powershell
# 前台方式（管理员，且不能和 --dry-run 同用）
.\run_timesync.cmd --serve-ntp --verbose

# 服务方式
.\install_service.ps1 -ServeNtp
.\install_service.ps1 -ServeNtp -NtpUnsyncAfter 60
```

行为：

- **启动时先阻断** UDP 123，直到收到第一轮可信的 `0x00`；
- “可信”要求选中的样本是 `0x00`，且 `|Offset| <= 10ms` 或本轮调时成功；
- `0x01/0x02/0x03` 不用于 NTP 供时（`0x01` 仍可按原规则辅助 PC 调时）；
- GPS 失联/降级超过 `--ntp-unsync-after`（默认 30 秒）后阻断；
- 恢复可信 `0x00` 后自动放行；
- 进程正常退出（含服务停止）时重新阻断，避免继续供旧时间。

注意事项：

- 仅在 **Windows** 可用，需要管理员或 LocalSystem；
- **不要同时使用 `-ServeNtp` 和 `-DisableW32Time`**；NTP 供时必须让 w32time 运行；
- w32time 是 SNTP 风格实现，精度最终取决于系统时钟，不等同于硬件 NTP 服务器；
- 若机器上已有其他程序占用 UDP 123，需要先停掉它；
- 依赖 Windows Defender Firewall 和本地策略；第三方防火墙或域组策略可能覆盖
  w32time 设置，需要在目标环境确认；
- 日志中会出现 `放行 NTP 服务（UDP 123）` / `阻断 NTP 服务（UDP 123）`；
- `--once` 或正常退出时会重新阻断；要长期供时必须使用持续模式或服务；
- 卸载服务不会删除 `NTP Allow` / `NTP Block (unsynced)` 规则，也不会恢复
  w32time 原配置。需要清理时：
  ```powershell
  Remove-NetFirewallRule -DisplayName 'NTP Allow'
  Remove-NetFirewallRule -DisplayName 'NTP Block (unsynced)'
  ```

## 单测

```bash
python pc/test_time_protocol.py
python pc/test_serial_link.py
python pc/test_ntp_server.py
```

共 46 条，不依赖 Windows，也不需要插板子。
