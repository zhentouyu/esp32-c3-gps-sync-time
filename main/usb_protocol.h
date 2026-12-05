/**
 * @file usb_protocol.h
 * @brief USB 二进制请求/响应的纯逻辑帧处理（不依赖 ESP-IDF）。
 *
 * 请求：0xAA 0x55 0x00 0x01，共 4 字节。
 * 响应：19 字节，小端：
 *   [0..1]  0xAA 0x55
 *   [2]     state (0x00~0x03)
 *   [3..10] T2 (int64, UTC 微秒)
 *   [11..18]T3 (int64, UTC 微秒)
 *
 * 单独拆出来的原因：帧格式是最容易写错、也最值得主机单测的部分；
 * USB 任务只负责读字节、取时间和写回，不碰字节序细节。
 */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define USB_REQ_LEN   4
#define USB_RESP_LEN  19

#define USB_MAGIC0    0xAAu
#define USB_MAGIC1    0x55u

/** 流式请求匹配器。USB 可能把 4 字节拆成多次读，所以逐字节喂。 */
typedef struct {
    uint8_t buf[USB_REQ_LEN];
    uint8_t len;
} usb_request_t;

/** @brief 清空匹配器（上电、出错或处理完一个请求后调用）。 */
void usb_request_reset(usb_request_t *r);

/**
 * @brief 喂一个字节。
 * @return true 表示凑齐完整合法请求，此时 r->buf 就是 4 字节请求。
 *
 * 遇到不匹配会回退并重新寻找 0xAA，避免日志/噪声后永远失步。
 */
bool usb_request_feed(usb_request_t *r, uint8_t byte);

/**
 * @brief 构建 19 字节响应。
 *
 * @param[out] out 输出缓冲
 * @param[in]  cap 缓冲容量，必须 >= USB_RESP_LEN
 * @return 实际写入字节数；容量不足返回 0
 */
size_t usb_protocol_build_response(uint8_t *out, size_t cap,
                                   uint8_t state, int64_t t2_us, int64_t t3_us);

/** 解析后的响应，供主机单测使用。 */
typedef struct {
    uint8_t state;
    int64_t t2_us;
    int64_t t3_us;
} usb_response_t;

/**
 * @brief 解析 19 字节响应（主机单测/PC 端同构逻辑用）。
 * @return true 长度和魔数都正确
 */
bool usb_protocol_parse_response(const uint8_t *buf, size_t len, usb_response_t *out);
