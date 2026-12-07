# 系统规格

本文件记录最终实现的规范性规格。项目概览见 [README.md](README.md)，
PC 端用法与 Windows 部署见 [pc/README.md](pc/README.md)。

## 1. 目标与边界

- 硬件路径：GPS（1PPS + NMEA）→ ESP32-C3（原生 USB-CDC）→ Windows PC。
- 目标：在 USB 串口路径下追求亚毫秒级偏差，接受 USB 调度为最终瓶颈。
- GPS 是唯一时间源；**不使用 NTP**。
- ESP32 只维护 GPS 时间并响应请求；调 Windows 时钟的是 PC。

## 2. 硬件

| ESP32-C3 SuperMini | GPS 模块 |
|---|---|
| GPIO4 | 模块 RX |
| GPIO5 | 模块 TX |
| GPIO3 | PPS |
| GND | GND |
| 3V3 | VCC |

GPIO18/19 为原生 USB；GPIO2/8/9 为 strapping 脚，不用于 GPS。

## 3. ESP32 任务

- **GPS 任务**（优先级 10）：读 UART1、逐字节拼 NMEA、校验、绑定锚点。
- **USB 任务**（优先级 12）：匹配请求、取 `T2/T3`、写回 19 字节响应。
- **PPS ISR**：只锁存 `esp_timer_get_time()` 和序号，不解析、不打日志。

## 4. GPS 探测与配置

上电后先试运行波特率 **115200**，窗口 1.2 秒：

1. 有合法 NMEA → 模块已配置，直接开工；
2. 若发现 GGA/GSV 残留 → 下发量产句子组合恢复；
3. 无数据 → 退回 **9600**，窗口 1.2 秒；
4. 9600 有数据 → 依次下发配置，再切回 115200 验收；
5. 两个波特率都无数据 → 按 1→5→10→30 秒退避重试。

| 命令 | 作用 | 约束 |
|---|---|---|
| `$PCAS04,7` | GPS + BDS + GLONASS | 出厂默认只有 GPS+BDS |
| `$PCAS02,1000` | 更新率 1Hz | 显式写入 |
| `$PCAS03,0,0,0,0,1,0,1,1,0,,,,,0` | 只保留 RMC/ZDA/TXT | 省带宽 |
| `$PCAS01,5` | 9600 → 115200 | **必须最后发** |

验收判据：**ZDA 与 RMC 同时存在，GGA/GSV 消失**。
GPS 模块没有真正的非易失存储，配置在备份域；冷启动可能回到 9600 + 全句子。

## 5. NMEA 与定位门控

- 解析任意 2 字符 talker（实测为 `GN`，不是 `GP`）。
- 只接受校验和正确的完整句子；畸形帧直接丢弃。
- 时间源：
  - `RMC` 状态 `A`：定位有效，可用于绑定；
  - `RMC` 状态 `V`：立即关闭 ZDA 信任门；
  - `ZDA`：只有在最近 **2 秒**内见过 `RMC,A` 时才接受。
- 原因：无定位时模块仍会输出字段正常的 RTC 时间，ZDA 本身没有定位状态字段。

## 6. PPS 与锚点

- PPS 接 GPIO3，**上升沿**为 UTC 秒边界。
- 实测 1Hz、高有效、脉宽 **100ms**；下降沿晚 100ms，不能用作锚点。
- ISR 只保存最近边沿的本地微秒时刻和累计序号。
- 锚点绑定：最近一个未绑定的 PPS 边沿 ↔ 对应 UTC 整秒。
- 同一个 PPS 不允许绑定两次；多个悬空 PPS 只保留最近一个。
- 时间合成：

```text
utc_now = anchor_utc + (esp_timer_now - anchor_pps_local)
```

## 7. 降级状态

| 状态 | 条件 | 行为 |
|---|---|---|
| `0x00` | 锚点有效 | 正常返回 UTC |
| `0x01` | 连续 **>10** 个 PPS 未绑定，或 PPS 静默 **>2s** | 用旧锚点外推，PC 可补充使用 |
| `0x02` | 连续 **>100** 个 PPS 未绑定，或 PPS 静默 **>10s** | 仍外推，PC 不使用 |
| `0x03` | 从未锁定 | `T2=T3=0` |

GPS 保持供电且已定位时，ESP32 复位后约 **1.75 秒**从 `0x03` 过渡到 `0x00`。

PPS 静默判据是规格补充：PPS 停止后“未绑定计数”不再增长，必须用时间判断，
否则状态会一直停在 `0x00` 并无限外推。

## 8. USB 二进制协议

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

- ESP32 侧按 4 字节请求匹配，噪声后可重新同步；
- PC 侧只校验响应长度和魔数，不校验校验和；
- `T2`、`T3` 在 USB 写回前采集，实测 `T3-T2` 约 **8µs**；
- 运行期关闭日志（`APP_ENABLE_LOGS=0`），USB 上只保留二进制响应；
- 写失败直接丢弃该帧，不重试。

## 9. PC 客户端

- 每 **1 秒**发一次请求，连续 **10 次**为一轮。
- 串口读超时约 **100ms**；超时或帧无效则丢弃该样本。
- 计算：

```text
Delay  = (T4_perf - T1_perf) - (T3 - T2)
Offset = [(T2 - T1_wall) + (T3 - T4_wall)] / 2
```

- `T1/T4` 的墙钟用 `time.time()`；`Delay` 用 `time.perf_counter()`。
- 状态策略：
  - `0x00` 优先；
  - `0x00` 少于 `--min-ok`（默认 5）时混入 `0x01`；
  - `0x02/0x03` 只记日志，不参与调时。
- 取本轮 `Delay` 最小的样本。
- `|Offset| > 10ms` 才调用 `kernel32.SetSystemTime`，传 **UTC** `SYSTEMTIME`（毫秒精度）。
- 串口异常关闭后按 **1→5→10→30 秒**退避重连，成功后复位。
- Windows 部署使用 Python **3.13+**：≤3.12 的 `time.time()` 分辨率约 15.6ms，
  会污染 `Offset`；3.13 起使用 `GetSystemTimePreciseAsFileTime()`。
- PC 不直接配置 GPS：USB 写入只会到 ESP32 的 USB-CDC，GPS 的星座/波特率/
  NMEA 句子由固件负责。

### 可选：NTP 服务器模式

`--serve-ntp` 让本机通过 Windows w32time 对外提供 NTP/SNTP 服务：

- w32time 配置：`NtpServer\Enabled=1`、`AnnounceFlags=5`、
  `Parameters\Type=NoSync`、自动启动并重启服务；
- 防火墙入站 UDP 123：创建 `NTP Allow` 与 `NTP Block (unsynced)` 两条规则；
- 启动时阻断，直到第一轮可信样本；
- “可信”要求选中的样本为 `0x00`，且 `|Offset| <= threshold` 或本轮调时成功；
- `0x01/0x02/0x03` 不用于 NTP 供时；
- 超过 `--ntp-unsync-after`（默认 30 秒）没有可信样本则阻断，恢复后放行；
- 进程正常退出时重新阻断；
- 仅 Windows，需要管理员/LocalSystem，不能和 `--dry-run` 同用；
- 服务安装使用 `-ServeNtp`，不能和 `-DisableW32Time` 同用。

## 10. 验证状态

已验证：

- GPS 定位、PPS、锚点绑定、`0x03 → 0x00`；
- USB 19 字节协议、Linux USB 往返约 0.3ms；
- Windows 前台 `SetSystemTime`：`+1005.849ms`，`exit=0`；
- ESP32 主机单测 161 条、PC 单测 46 条。

待验证：

- Windows NSSM 服务模式、服务自启、服务日志、COM 号重枚举；
- NTP 服务器模式：w32time 配置、UDP 123 防火墙规则、放行/阻断切换；
- 物理断开 GPIO3 后的 `0x01/0x02` 降级；
- 9600 慢速配置路径；
- 调时后下一轮偏差复测。
