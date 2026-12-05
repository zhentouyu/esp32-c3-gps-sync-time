/**
 * @file time_sync.h
 * @brief 把 NMEA 解析、PPS 捕获与锚点状态机粘起来，并加互斥锁。
 *
 * 分工：
 *   - nmea_time  ：句子 → UTC 整秒（纯逻辑）
 *   - time_anchor：PPS/UTC 配对、外推、降级（纯逻辑）
 *   - pps_capture：ISR 锁存本地时刻
 *   - 本文件     ：串起前三个，提供线程安全接口给 GPS 任务和后续 USB 任务
 *
 * 线程模型：GPS 任务调用 time_sync_on_nmea()；USB 任务（切片 C）调用
 * time_sync_now()。两者都通过同一把互斥锁访问锚点，互不阻塞很久。
 */
#pragma once

#include <stdbool.h>
#include <stdint.h>

#include "esp_err.h"

/**
 * @brief 初始化锚点、互斥锁与 PPS 中断。只需调用一次。
 *
 * @param pps_gpio PPS 输入脚
 */
esp_err_t time_sync_init(int pps_gpio);

/**
 * @brief 处理自上次调用以来到达的 PPS 边沿。
 *
 * 可以在任意任务上下文调用；重复调用无副作用。
 * PPS 时刻在 ISR 里已经锁存，这里只更新锚点状态机，晚处理不影响精度。
 */
void time_sync_poll(void);

/**
 * @brief 用一条 NMEA 解析出的 UTC 整秒去绑定最近的 PPS。
 *
 * 内部会先吃掉尚未处理的 PPS 边沿，避免"PPS 已到但还没记账"时绑到旧锚点。
 *
 * @param fix_source true 表示这条时间来自状态为 A 的 RMC（已确认定位）；
 *                   false 表示来自 ZDA，只有最近 2 秒内见过 RMC A 才会被接受。
 * @return true 绑定成功；false 没有可用 PPS、最新 PPS 已绑过，或 ZDA 门控未开。
 */
bool time_sync_on_nmea(int64_t utc_us, bool fix_source);

/**
 * @brief 明确失去定位（RMC status = V），立即关闭 ZDA 信任门。
 *
 * 不能只依赖 2 秒窗口过期：模块可能在无定位时继续输出看似正常的 ZDA/RTC 时间。
 */
void time_sync_on_fix_lost(void);

/**
 * @brief 由当前本地时刻合成 UTC，并返回降级状态。
 *
 * @param[out] utc_us 可为 NULL，仅在返回 true 时写入
 * @param[out] state  可为 NULL，取值 0x00/0x01/0x02/0x03
 * @return true 锚点有效（降级时仍会外推）；false 从未锁定
 */
bool time_sync_now(int64_t *utc_us, uint8_t *state);
