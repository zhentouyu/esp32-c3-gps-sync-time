#include "nmea.h"

#include <string.h>

void nmea_line_reset(nmea_line_t *r)
{
    r->len = 0;
    r->in_frame = false;
}

bool nmea_line_feed(nmea_line_t *r, uint8_t byte, const char **line, size_t *len)
{
    if (byte == '$') {
        /* 收到 '$' 说明新帧开始。即便当前帧没写完也直接重来：
         * 半截帧一定是之前丢字节造成的，没有修复价值。 */
        r->in_frame = true;
        r->len = 0;
        r->buf[r->len++] = '$';
        return false;
    }

    if (!r->in_frame) {
        return false;
    }

    if (byte == '\r') {
        return false;   /* '\r\n' 只认 '\n' 作结束符 */
    }

    if (byte == '\n') {
        r->in_frame = false;
        if (r->len < 4) {
            r->len = 0;
            return false;
        }
        *line = r->buf;
        *len = r->len;
        return true;
    }

    if (r->len + 1 >= sizeof(r->buf)) {
        r->in_frame = false;   /* 超长：整条丢弃，等下一个 '$' */
        r->len = 0;
        return false;
    }

    r->buf[r->len++] = (char)byte;
    return false;
}

static int hex_val(char c)
{
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    return -1;
}

bool nmea_checksum_ok(const char *line, size_t len)
{
    if (line == NULL || len < 4 || line[0] != '$') {
        return false;
    }

    const char *star = memchr(line, '*', len);
    if (star == NULL) {
        return false;
    }

    size_t star_idx = (size_t)(star - line);
    if (len < star_idx + 3) {   /* '*' 后必须有两个十六进制字符 */
        return false;
    }

    int hi = hex_val(star[1]);
    int lo = hex_val(star[2]);
    if (hi < 0 || lo < 0) {
        return false;
    }

    /* 校验范围：'$' 与 '*' 之间（不含两端）所有字符的异或 */
    uint8_t sum = 0;
    for (size_t i = 1; i < star_idx; i++) {
        sum ^= (uint8_t)line[i];
    }

    return sum == (uint8_t)((hi << 4) | lo);
}
