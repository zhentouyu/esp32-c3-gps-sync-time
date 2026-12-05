/**
 * @file nmea.h
 * @brief NMEA 0183 分帧与校验。
 *
 * 只做两件事：把字节流切成句子、判断句子是否合法。
 * 不理解 ZDA/RMC 字段语义 —— 那是切片 B 解析器的事。
 */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* NMEA 标准句最长 82 字节；TXT 可能更长。128 足够且不浪费栈。 */
#define NMEA_LINE_MAX       128

/**
 * @brief 逐字节分帧器。
 *
 * 用法：每收到一个字节调一次 nmea_line_feed()；
 * 返回 true 时 line/len 指向一条已去尾（已剥掉 '\r'、以 '\n' 收尾）的句子，
 * 交由 nmea_checksum_ok() 判真伪。
 */
typedef struct {
    char   buf[NMEA_LINE_MAX];
    size_t len;
    bool   in_frame;
} nmea_line_t;

/** @brief 重置分帧器（例如切换波特率后丢弃半截帧）。 */
void nmea_line_reset(nmea_line_t *r);

/**
 * @brief 喂一个字节。
 *
 * @param[out] line  完整句子的起始地址（指向 r->buf，不含 '\0'）
 * @param[out] len   句子长度
 * @return true 本条句子已收满，可以校验了
 *
 * @note 超过 NMEA_LINE_MAX 的帧整条丢弃，避免脏数据无限占用缓冲后
 *       把后续正常帧也带坏。
 */
bool nmea_line_feed(nmea_line_t *r, uint8_t byte, const char **line, size_t *len);

/**
 * @brief 校验一条完整 NMEA 句子（不含 CR/LF）的异或校验和。
 *
 * @return true 格式合法且校验和一致
 */
bool nmea_checksum_ok(const char *line, size_t len);
