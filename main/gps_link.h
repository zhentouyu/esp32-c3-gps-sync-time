/**
 * @file gps_link.h
 * @brief GPS 链路启动：探测当前波特率，必要时下发配置。
 *
 * 为什么需要这一步：
 * DX-GP22 的配置存放在备份域，模块断电即丢，重新上电回到 9600 出厂状态。
 * 而 ESP32 单独复位（GPS 未断电）时模块仍停在 115200 且配置有效。
 * 两种情况下 ESP32 看到的世界完全不同，所以不能写死任何一端，
 * 必须先探测、再决定是否配置。
 */
#pragma once

#include <stdbool.h>

typedef enum {
    GPS_LINK_READY,   /**< 模块可用，已确认能收到合法 NMEA 帧 */
    GPS_LINK_FAILED,  /**< 9600 与 115200 都收不到合法帧：没接、没电、或 TX/RX 反了 */
} gps_link_result_t;

/**
 * @brief 上电自检 + 必要配置。
 *
 * 流程：
 *   1. 115200 监听 → 有帧 = 已配置，直接返回 READY（最快路径，不碰模块配置）
 *   2. 9600 监听   → 无帧 = FAILED（由上层退避重试）
 *   3. 9600 下发 $PCAS04/$PCAS02/$PCAS03/$PCAS01
 *   4. 切 115200 验收，收不到帧返回 FAILED
 *
 * @param[out] configured_now 可为 NULL。true 表示本次真的下发了配置
 *                            （即模块此前是出厂状态）。
 */
gps_link_result_t gps_link_bringup(bool *configured_now);
