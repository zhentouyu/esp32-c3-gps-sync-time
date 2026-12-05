/**
 * @file gps_uart.h
 * @brief GPS 模块串口的薄封装（UART1）。
 *
 * 只做四件事：初始化、改波特率、读、写。不理解 NMEA，也不做重试，
 * 重试和状态机归 gps_link.c —— 这样切换波特率这种"危险操作"只有一个入口。
 */
#pragma once

#include <stddef.h>
#include <stdint.h>

#include "esp_err.h"

/**
 * @brief 初始化 UART1 并安装驱动。只需调用一次。
 *
 * @param baud 初始波特率（随后可用 gps_uart_set_baud 切换）
 */
esp_err_t gps_uart_init(uint32_t baud);

/**
 * @brief 运行期切换波特率。
 *
 * @note 切完会清空接收缓冲。原因：旧波特率下已经进 FIFO 的字节，
 *       在新波特率下会被解码成垃圾，与其让上层解析垃圾，不如主动丢掉。
 */
esp_err_t gps_uart_set_baud(uint32_t baud);

/** @brief 清空接收缓冲（丢弃未读字节）。 */
void gps_uart_flush(void);

/**
 * @brief 读最多 len 个字节。
 *
 * @param timeout_ms 一个字节都没有时的等待上限
 * @return >=0 实际读到的字节数；<0 出错
 */
int gps_uart_read(uint8_t *buf, size_t len, uint32_t timeout_ms);

/**
 * @brief 阻塞写完全部字节。
 *
 * @return 实际写入的字节数；<0 出错
 */
int gps_uart_write(const uint8_t *buf, size_t len);
