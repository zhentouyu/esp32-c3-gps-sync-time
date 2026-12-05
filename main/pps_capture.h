/**
 * @file pps_capture.h
 * @brief 1PPS 边沿捕获：ISR 只做"锁存时刻 + 计数"。
 *
 * 设计约束来自 SPEC.md：ISR 必须极简，只调用 esp_timer_get_time()
 * 锁存本地微秒时刻并置标志，其余处理留给任务。
 *
 * 为什么在 ISR 里锁存而不是在任务里读：从 PPS 边沿到任务被调度之间
 * 可能有几十微秒到毫秒级抖动，直接进锚点会把这部分抖动当成时间误差。
 * ISR 里的 esp_timer_get_time() 是硬件计数器读数，延迟只有中断响应那几微秒。
 */
#pragma once

#include <stdbool.h>
#include <stdint.h>

#include "esp_err.h"

/**
 * @brief 配置 GPIO 为上升沿中断并安装 ISR。
 *
 * @param gpio_num PPS 输入脚（当前为 GPS_PPS_GPIO）
 * @return ESP_OK 成功；其他为 gpio 配置/中断安装失败
 */
esp_err_t pps_capture_init(int gpio_num);

/**
 * @brief 原子读取最近一个 PPS 的本地时刻与累计计数。
 *
 * @param[out] local_us 可为 NULL。最近一次边沿的 esp_timer 微秒时刻。
 * @param[out] seq      可为 NULL。累计边沿数（从 1 开始，0 表示还没收到）。
 * @return true 至少收到过一个 PPS。
 *
 * 64 位读写在 32 位核上不是原子的，所以内部用临界区与 ISR 互斥。
 */
bool pps_capture_read(int64_t *local_us, uint32_t *seq);
