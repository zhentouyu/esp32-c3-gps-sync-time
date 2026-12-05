/**
 * @file usb_protocol.c
 * @brief USB 二进制帧的纯逻辑实现，见 usb_protocol.h。
 */

#include "usb_protocol.h"

#include <string.h>

void usb_request_reset(usb_request_t *r)
{
    if (r == NULL) {
        return;
    }
    r->len = 0;
}

/**
 * 流式匹配 0xAA 0x55 0x00 0x01。
 *
 * 关键点：不能只比较"当前第几个字节"，因为 USB 上电/日志噪声可能让流里出现
 * 半个魔数。这里始终让 buf[0..len) 表示"当前可能的请求前缀"；一旦某个字节
 * 对不上，就丢掉最前面的一个字节再重试。这样即使前面有任意垃圾，也能在第
 * 4 个字节凑齐时重新同步，不会永久失步。
 *
 * 例：收到 AA AA 55 00 01
 *   AA        → 前缀 1
 *   AA        → buf[1]!=55，丢弃第一个 AA → 前缀 1
 *   55        → 前缀 2
 *   00        → 前缀 3
 *   01        → 命中
 */
bool usb_request_feed(usb_request_t *r, uint8_t byte)
{
    if (r == NULL) {
        return false;
    }

    /* 正常情况下 len 最大 4；这里防御式地防止调用者没 reset 就继续喂。 */
    if (r->len >= USB_REQ_LEN) {
        r->len = 0;
    }
    r->buf[r->len++] = byte;

    while (r->len > 0) {
        if (r->buf[0] != USB_MAGIC0) {
            memmove(&r->buf[0], &r->buf[1], (size_t)(r->len - 1));
            r->len--;
            continue;
        }
        if (r->len >= 2 && r->buf[1] != USB_MAGIC1) {
            memmove(&r->buf[0], &r->buf[1], (size_t)(r->len - 1));
            r->len--;
            continue;
        }
        if (r->len >= 3 && r->buf[2] != 0x00u) {
            memmove(&r->buf[0], &r->buf[1], (size_t)(r->len - 1));
            r->len--;
            continue;
        }
        if (r->len >= 4 && r->buf[3] != 0x01u) {
            memmove(&r->buf[0], &r->buf[1], (size_t)(r->len - 1));
            r->len--;
            continue;
        }
        break;
    }

    if (r->len == USB_REQ_LEN) {
        /* 命中后立即复位，下一次请求可以直接从干净状态开始。
         * buf 保留完整 4 字节，调用者仍可读取（本协议不需要读）。 */
        r->len = 0;
        return true;
    }
    return false;
}

static void put_u64_le(uint8_t *p, uint64_t v)
{
    for (int i = 0; i < 8; i++) {
        p[i] = (uint8_t)(v >> (8 * i));
    }
}

static uint64_t get_u64_le(const uint8_t *p)
{
    uint64_t v = 0;
    for (int i = 0; i < 8; i++) {
        v |= (uint64_t)p[i] << (8 * i);
    }
    return v;
}

size_t usb_protocol_build_response(uint8_t *out, size_t cap,
                                   uint8_t state, int64_t t2_us, int64_t t3_us)
{
    if (out == NULL || cap < USB_RESP_LEN) {
        return 0;
    }

    out[0] = USB_MAGIC0;
    out[1] = USB_MAGIC1;
    out[2] = state;
    /* 先转 uint64_t 再移位：对有符号数做右移是实现定义行为，
     * 负的 UTC 微秒在 C 标准里不能保证得到期望的补码字节。 */
    put_u64_le(&out[3], (uint64_t)t2_us);
    put_u64_le(&out[11], (uint64_t)t3_us);
    return USB_RESP_LEN;
}

bool usb_protocol_parse_response(const uint8_t *buf, size_t len, usb_response_t *out)
{
    if (buf == NULL || out == NULL || len != USB_RESP_LEN) {
        return false;
    }
    if (buf[0] != USB_MAGIC0 || buf[1] != USB_MAGIC1) {
        return false;
    }

    out->state = buf[2];
    out->t2_us = (int64_t)get_u64_le(&buf[3]);
    out->t3_us = (int64_t)get_u64_le(&buf[11]);
    return true;
}
