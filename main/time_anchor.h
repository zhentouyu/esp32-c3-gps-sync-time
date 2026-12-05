/**
 * @file time_anchor.h
 * @brief 时间锚点核心逻辑（不依赖 ESP-IDF，可在主机上单测）。
 *
 * 锚点 = "某个 PPS 边沿的本地时刻" 与 "该边沿对应的 UTC 整秒" 的配对。
 * 之后任意时刻的 UTC 都由这两点线性外推：
 *
 *     utc_now = anchor_utc + (esp_timer_now - anchor_pps_local)
 *
 * 这里只放纯状态机，不碰 GPIO、不加锁：
 *   - PPS 捕获与 esp_timer 归 pps_capture；
 *   - 互斥锁与任务级调用归后续的 time_sync 粘合层。
 * 这样绑定/降级这些最容易写错的规则可以完全脱离硬件跑测试。
 *
 * 绑定规则（严格按 SPEC.md）：
 *   - 只保留"最近一个" PPS 时刻；新的 PPS 会覆盖旧的，旧的自然被丢弃；
 *   - UTC 句子的整秒绑定到最近一个尚未绑定的 PPS；
 *   - 同一个 PPS 不允许被绑定两次（重复句子不会把锚点越推越旧）。
 *
 * 注意：若实测发现模块在 PPS 之前就输出"下一秒"的句子，本规则会整体差 1 秒。
 * 届时应在 nmea_time 的 UTC 上减 1 秒，而不是在这里猜。先按规格走。
 */
#pragma once

#include <stdbool.h>
#include <stdint.h>

typedef struct {
    bool     valid;              /**< 是否成功绑定过至少一次 */

    int64_t  pps_local_us;       /**< 锚点 PPS 边沿的本地 esp_timer 时刻 */
    int64_t  utc_us;             /**< 锚点 PPS 对应的 UTC 微秒（整秒边界） */

    int64_t  latest_pps_local_us;/**< 最近一次 PPS 边沿的本地时刻 */
    uint32_t pps_seq;            /**< 收到的 PPS 总数（从 1 开始） */
    uint32_t bound_seq;          /**< 已绑定到锚点的 PPS 序号（0 = 从未绑定） */
    uint32_t unbound_pps;        /**< 自上次成功绑定以来累积的 PPS 数，用于降级判定 */
} time_anchor_t;

/** @brief 清零。调用前状态未定义。 */
void time_anchor_init(time_anchor_t *a);

/**
 * @brief 记录一个 PPS 边沿。
 *
 * 只保存"最近一个"；更早未绑定的 PPS 被直接覆盖，符合"多个悬空只绑最近一个"。
 * 注意：本函数应由捕获层在确认是有效边沿后调用，不要在 ISR 里做别的重活。
 */
void time_anchor_on_pps(time_anchor_t *a, int64_t local_us);

/**
 * @brief 用解析出的 UTC 整秒绑定最近一个未绑定的 PPS。
 *
 * @param utc_us 应为整秒边界（微秒值能被 1e6 整除）；非整秒会返回 false。
 * @return true 绑定成功；false 表示没有 PPS、或最新 PPS 已经绑过。
 */
bool time_anchor_on_utc(time_anchor_t *a, int64_t utc_us);

/**
 * @brief 由本地时刻合成当前 UTC，并给出降级状态。
 *
 * @param[out] utc_us 可为 NULL。仅在返回 true 时写入。
 * @param[out] state  可为 NULL。取值：
 *                    0x00 正常；
 *                    0x01 超过 10 个 PPS 未绑定，或 PPS 静默超过 2 秒；
 *                    0x02 超过 100 个 PPS 未绑定，或 PPS 静默超过 10 秒；
 *                    0x03 从未锁定。
 *                    静默判据补的是规格缺口：PPS 停了以后"未绑定计数"不再增长，
 *                    不加时间判据就会一直显示 0x00 并无限外推。
 * @return true 表示锚点有效（即使处于降级状态，仍会外推）；
 *         false 表示从未锁定，utc_us 不可用。
 */
bool time_anchor_now(const time_anchor_t *a, int64_t local_us,
                     int64_t *utc_us, uint8_t *state);
