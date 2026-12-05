# ESP32-C3 GPS 高精度授时终端

GPS（1PPS + NMEA）→ ESP32-C3（原生 USB-CDC）→ Windows PC。

ESP32 从 GPS 建立 UTC 锚点，PC 每秒读取一次时间，按需校准 Windows 系统时钟。
整条链路**不从 NTP 获取时间**，GPS 是唯一时间源；可选把本机作为 NTP 服务器对外供时。

**当前状态**

- ESP32 固件、PC 客户端、Windows 前台 `SetSystemTime` 均已真机验证；
- Windows NSSM 服务模式、`0x01/0x02` 物理断 PPS、9600 慢速配置路径仍待补测；
- 可选 `--serve-ntp` 通过 w32time 对外供时，尚未在 Windows 真机验证；
- 最新实测：Linux USB 往返约 **0.3ms**，Windows 约 **1.3~5.9ms**；
- Windows 真机调时成功：该机时钟慢约 1 秒，`SetSystemTime` 跳变 `+1005.849ms`，`exit=0`。

## 文档

| 文档 | 内容 |
|---|---|
| [pc/README.md](pc/README.md) | PC 端用法、算法、Windows 打包与 NSSM 服务 |
| [pc/vendor/README.md](pc/vendor/README.md) | Windows 打包依赖版本、sha256、Python 3.13 要求 |
| [SPEC.md](SPEC.md) | 规范性系统规格、协议与时序约束 |
| `DX-GP22-*.pdf` | GPS 模块 UART 指令集与 NMEA 规范 |

## 系统结构

```text
GPS 模块 ──UART1(GPIO4/5)──> ESP32-C3 ──原生 USB CDC──> Windows PC
   │  1PPS ──GPIO3──> ESP32
   └─ RMC / ZDA / TXT
```

- **ESP32**：探测并配置 GPS，解析 NMEA，捕获 PPS，维护 UTC 锚点和降级状态，
  通过 19 字节二进制协议响应 PC。
- **PC**：每 1 秒请求一次，10 次为一轮；取往返延迟最小的样本计算偏差，
  `|Offset| > 10ms` 时才调用 `kernel32.SetSystemTime` 跳变调时。
- **精度关键**：PPS 上升沿作为秒边界、`T2/T3` 在 USB 写回前采集、
  最小延迟样本筛选、运行期关闭日志。

## 接线

| ESP32-C3 SuperMini | GPS 模块 |
|---|---|
| GPIO4 | 模块 RX |
| GPIO5 | 模块 TX |
| GPIO3 | PPS |
| GND | GND |
| 3V3 | VCC |

引脚在 [main/app_config.h](main/app_config.h) 中修改。
GPIO18/19 被原生 USB 占用，GPIO2/8/9 是 strapping 脚，不要用于 GPS。

PPS 实测为**高有效、脉宽 100ms**：

- **上升沿 = UTC 秒边界**；
- 下降沿晚 100ms，绝不能作为锚点。

## 构建与烧录

```bash
. ~/.espressif/tools/activate_idf_v6.1.1.sh
idf.py set-target esp32c3     # 仅首次
idf.py build
idf.py -p /dev/ttyACM0 flash
```

控制台走 USB-Serial-JTAG。量产默认 `APP_ENABLE_LOGS=0`，运行期没有 `ESP_LOG` 文本，
`idf.py monitor` 只能看到 ROM/bootloader 首屏。需要调试时把
`main/app_config.h` 的 `APP_ENABLE_LOGS` 改为 `1` 重新烧录；此时日志会和二进制响应
共用 USB 管道，只能用于流程排查，不能用于精度测试。

## GPS 模块行为

ESP32 上电后先试运行波特率 **115200**：

- 有合法 NMEA → 模块已配置，直接开工；
- 若发现 GGA/GSV 残留 → 自动下发量产句子组合恢复；
- 无数据 → 退回出厂波特率 **9600**，下发配置，再切回 115200 验收。

| 命令 | 作用 | 备注 |
|---|---|---|
| `$PCAS04,7` | GPS + BDS + GLONASS | 出厂默认只有 GPS+BDS |
| `$PCAS02,1000` | 更新率 1Hz | 显式写入 |
| `$PCAS03,0,0,0,0,1,0,1,1,0,,,,,0` | 只保留 RMC/ZDA/TXT | 省带宽 |
| `$PCAS01,5` | 9600 → 115200 | **必须最后发** |

验收判据：**ZDA 与 RMC 同时存在，GGA/GSV 消失**。只数帧数不够，必须看句子组合。

GPS 模块**没有真正的非易失存储**，配置存放在备份域：

- 快速断电 3 秒通常不会真正复位，配置仍在；
- 冷启动或长时间断电可能回到 9600 + 全句子；
- 固件同时支持 115200 快路径和 9600 慢路径。

## 时间同步与状态

- NMEA 解析接受任意 2 字符 talker（实测为 `GN`，不是 `GP`）。
- `RMC,A` 表示定位有效；`RMC,V` 立即关闭 ZDA 信任门。
- **ZDA 只有在最近 2 秒内见过 `RMC,A` 时才被接受**。
  无定位时模块仍会输出看似正常的 RTC 时间，不能直接绑定。
- 每个有效 PPS 边沿与对应 UTC 整秒绑定，之后线性外推：

```text
utc_now = anchor_utc + (esp_timer_now - anchor_pps_local)
```

| 状态 | 含义 | PC 是否使用 |
|---|---|---|
| `0x00` | 锚点有效 | 优先 |
| `0x01` | 连续 >10 个 PPS 未绑定，或 PPS 静默 >2 秒 | 0x00 不足时补充 |
| `0x02` | 连续 >100 个 PPS 未绑定，或 PPS 静默 >10 秒 | 否，仅记日志 |
| `0x03` | 从未锁定 | 否 |

`0x03` 时 `T2=T3=0`。GPS 保持供电且已定位时，ESP32 复位后约 **1.75 秒** 从
`0x03` 过渡到 `0x00`。

降级时仍会用旧锚点外推，但 `0x02/0x03` 不参与 PC 调时。

## USB 二进制协议

请求（PC → ESP32，4 字节）：

```text
AA 55 00 01
```

响应（ESP32 → PC，19 字节，小端）：

| 偏移 | 长度 | 内容 |
|---|---|---|
| 0 | 2 | 魔数 `AA 55` |
| 2 | 1 | 状态 `0x00/0x01/0x02/0x03` |
| 3 | 8 | `T2`：收到请求瞬间的 UTC 微秒（int64） |
| 11 | 8 | `T3`：写响应前的 UTC 微秒（int64） |

关键点：

- 请求匹配器支持任意噪声后重新同步；
- 只校验长度和魔数，不校验校验和；
- `T2`、`T3` 都在 USB 写回前采集，`T3-T2` 实测约 **8µs**；
- 运行期不打印日志；ROM/bootloader 首屏文本由 PC 端按魔数跳过；
- 写失败直接丢弃该帧，不重试，避免拉长 `T4`。

## PC 端

Linux 调试（只测量，不改时钟）：

```bash
python -u pc/gps_timesync.py --list-ports
python -u pc/gps_timesync.py --once --dry-run --verbose
```

Windows 部署包（固定 Python 3.13.12 + pyserial + NSSM，原因见
[pc/vendor/README.md](pc/vendor/README.md)）：

```bash
python pc/build_bundle.py
# 输出 dist/GpsTimeSync-windows-x64.zip
```

解压后进入 `GpsTimeSync`，管理员 PowerShell 前台验证（会真正调时）：

```powershell
.\run_timesync.cmd --once --verbose
echo "exit=$LASTEXITCODE"
```

目标设备长期运行，安装为 Windows 服务：

```powershell
.\install_service.ps1 -DisableW32Time
```

采样与调时规则：

- 每 1 秒请求一次，10 次为一轮；
- `Delay = (T4_perf - T1_perf) - (T3 - T2)`；
- `Offset = [(T2 - T1_wall) + (T3 - T4_wall)] / 2`；
- 0x00 达到 `--min-ok`（默认 5）时只用 0x00，不足时混入 0x01；
- 0x02/0x03 只记日志；
- 取本轮 `Delay` 最小的样本；
- `|Offset| > 10ms` 才 `SetSystemTime`；
- 串口异常按 `1→5→10→30` 秒退避，成功后复位。

完整的参数、日志、Windows 部署与服务行为见 [pc/README.md](pc/README.md)。

> PC 写入 USB 的字节只会进入 ESP32 的 USB-CDC，不会到达 GPS UART。
> GPS 的星座、波特率和 NMEA 句子配置只能由 ESP32 固件完成。

## 作为 NTP 服务器（可选）

Windows 上可以让本机通过 w32time 对外供时。Python 用 `--serve-ntp` 完成：

- 配置 w32time：`NtpServer\Enabled=1`、`AnnounceFlags=5`、`Type=NoSync`；
- 创建防火墙规则 `NTP Allow` 与 `NTP Block (unsynced)`；
- 启动时先阻断 UDP 123，直到收到第一轮可信的 `0x00`；
- GPS 降级/失联超过 `--ntp-unsync-after`（默认 30 秒）后阻断；
- 恢复可信 `0x00` 后自动放行；进程退出时重新阻断。

```powershell
# 前台（管理员）
.\run_timesync.cmd --serve-ntp --verbose

# 服务
.\install_service.ps1 -ServeNtp
.\install_service.ps1 -ServeNtp -NtpUnsyncAfter 60
```

`-ServeNtp` 不能和 `-DisableW32Time` 同用；`--serve-ntp` 也不能和
`--dry-run` 同用。Windows w32time 是 SNTP 风格实现，精度最终取决于系统时钟。
详见 [pc/README.md](pc/README.md)。

## 实测结果

| 项目 | 结果 |
|---|---|
| Linux USB 往返 | 0.30~0.51ms |
| ESP32 内部 `T3-T2` | 约 8µs |
| Linux 测得 Offset | 约 -45.47ms，15 样本波动 <0.1ms |
| 同时刻 `ntp.aliyun.com` | -44.49~-46.24ms |
| ESP32/GPS 与 NTP 差异 | 约 0.8ms |
| Windows USB 往返 | 1.3~5.9ms |
| Windows `SetSystemTime` | +1005.849ms，`exit=0` |
| `0x03 → 0x00` | 约 1.75s |

Linux 的 -45.47ms 说明主机时钟比 GPS 快约 45ms；直接查询 NTP 得到同一量级，
证明偏差来自主机时钟，不是 ESP32/GPS。

## 测试

ESP32 纯逻辑主机单测共 **161 PASS**：

```bash
gcc -std=c11 -Wall -Wextra -Werror -Imain test/nmea_host_test.c main/nmea.c -o /tmp/nmea_test && /tmp/nmea_test
gcc -std=c11 -Wall -Wextra -Werror -Imain test/nmea_time_host_test.c main/nmea_time.c main/nmea.c -o /tmp/nmea_time_test && /tmp/nmea_time_test
gcc -std=c11 -Wall -Wextra -Werror -Imain test/time_anchor_host_test.c main/time_anchor.c -o /tmp/time_anchor_test && /tmp/time_anchor_test
gcc -std=c11 -Wall -Wextra -Werror -Imain test/fix_gate_host_test.c main/fix_gate.c -o /tmp/fix_gate_test && /tmp/fix_gate_test
gcc -std=c11 -Wall -Wextra -Werror -Imain test/usb_protocol_host_test.c main/usb_protocol.c -o /tmp/usb_protocol_test && /tmp/usb_protocol_test
```

PC 端另有 **44 条** Python 单测：

```bash
python pc/test_time_protocol.py
python pc/test_serial_link.py
python pc/test_ntp_server.py
```

## 已知限制 / 待办

- **Windows 服务模式尚未真机验证**：前台 `SetSystemTime` 已成功；NSSM 自启、
  LocalSystem 权限、服务日志、COM 号重枚举仍需在目标设备补测。
- **NTP 服务器模式尚未真机验证**：w32time 配置、UDP 123 防火墙规则、
  `--serve-ntp` 的放行/阻断切换需要在 Windows 目标设备验证。
- **`0x01/0x02` 尚未物理断 PPS 验证**：状态机有单测覆盖，但还没拔掉 GPIO3 观察
  2 秒后 `0x01`、10 秒后 `0x02`、恢复后回到 `0x00`。
- **9600 慢路径尚未真机验证**：快速断电 3 秒不足以让模块真正复位；需要长时间断电
  或显式 `$PCAS10,3` 才能触发。
- **运行期日志必须关闭**：`APP_ENABLE_LOGS=0`；否则文本会插入 USB 二进制流。
- **`$PCAS03` 字段数存在文档歧义**：厂文档示例与字段表不一致，本实现按字段表生成，
  依靠“GGA 是否消失”验收。
- **无源室内天线**：可能持续报告 `ANTENNA OPEN`；需要更好的天空视野才能稳定定位。
