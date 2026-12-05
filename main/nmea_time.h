/**
 * @file nmea_time.h
 * @brief 从 NMEA 句子提取 UTC 整秒。
 *
 * 只认 ZDA 与 RMC 两种时间源，talker 任意（GN/GP/BD/...）。
 * 实测三星座模式下模块统一用 GN，$GPZDA 一帧都收不到，
 * 所以这里绝不能把 talker 写死成 GP。
 *
 * 本模块不校验校验和 —— 调用方应先过 nmea_checksum_ok()。
 * 分帧/校验（nmea.c）和字段语义（本文件）分开，测试时更容易构造用例。
 */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/**
 * @brief 解析一条句子的 UTC 时间。
 *
 * 支持 $--ZDA 与 $--RMC；其他句子返回 false。
 *
 * @param[out] utc_us UTC 整秒对应的 Unix 微秒（秒的小数部分被丢弃）
 * @return true 句子类型受支持、字段完整且日期时间合法；RMC 还要求定位状态为 'A'
 *
 * 为什么丢弃小数部分：锚点绑定的是 PPS 标记的"整秒边界"，
 * 句子里 hhmmss.sss 的 .sss 是模块生成句子的时刻，不是秒边界，
 * 拿它当锚点反而会把模块内部的输出延迟算进误差里。
 */
bool nmea_time_parse(const char *line, size_t len, int64_t *utc_us);

/** @brief 只解析 ZDA（日期时间最完整，优先使用）。 */
bool nmea_time_parse_zda(const char *line, size_t len, int64_t *utc_us);

/** @brief 只解析 RMC（ZDA 缺失时的退路）。 */
bool nmea_time_parse_rmc(const char *line, size_t len, int64_t *utc_us);

/**
 * @brief 读取 RMC 的定位状态。
 *
 * @return 1  是 RMC 且 status='A'（定位有效）
 *         0  是 RMC 但无有效定位（'V'、空、或字段畸形）
 *        -1  不是 RMC
 *
 * 单独暴露这个判断，是因为 ZDA 没有定位状态字段：模块无定位时
 * 仍会输出看似正常的 ZDA（RTC/保持时间），必须靠 RMC 的 A/V 来把关。
 */
int nmea_rmc_fix_status(const char *line, size_t len);
