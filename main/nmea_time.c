#include "nmea_time.h"

#include <string.h>

/* 一条 RMC 有 12+ 个字段，20 个足够且不占多少栈。 */
#define NMEA_MAX_FIELDS 20

typedef struct {
    const char *s;
    size_t len;
} field_t;

/**
 * 按逗号切字段，'*' 之后是校验和，不参与切分。
 * 返回字段总数；最多写 max 个到 out，多出的只计数不保存。
 */
static size_t split_fields(const char *line, size_t len, field_t *out, size_t max)
{
    size_t end = len;
    for (size_t i = 0; i < len; i++) {
        if (line[i] == '*') {
            end = i;
            break;
        }
    }

    size_t count = 0;
    size_t start = 1;   /* 跳过 '$' */
    for (size_t i = 1; i <= end; i++) {
        if (i == end || line[i] == ',') {
            if (count < max) {
                out[count].s = line + start;
                out[count].len = i - start;
            }
            count++;
            start = i + 1;
        }
    }
    return count;
}

/** 判断 "$TTXXX," 形式；talker 两位不限，句子类型必须匹配。 */
static bool sentence_is(const char *line, size_t len, const char *type)
{
    return len >= 7 && line[0] == '$' && line[6] == ',' &&
           memcmp(line + 3, type, 3) == 0;
}

/** 解析定长十进制数字段（不接受符号、空格）。 */
static bool parse_ndigits(const char *s, size_t n, int *out)
{
    int v = 0;
    for (size_t i = 0; i < n; i++) {
        if (s[i] < '0' || s[i] > '9') {
            return false;
        }
        v = v * 10 + (s[i] - '0');
    }
    *out = v;
    return true;
}

/**
 * 解析 hhmmss 或 hhmmss.sss。
 * .sss 只做格式校验，值一律丢弃 —— 见头文件里"为什么丢弃小数部分"。
 */
static bool parse_hhmmss(const field_t *f, int *hh, int *mm, int *ss)
{
    if (f->len < 6) {
        return false;
    }
    if (f->len > 6 && f->s[6] != '.') {
        return false;
    }
    if (!parse_ndigits(f->s, 2, hh) ||
        !parse_ndigits(f->s + 2, 2, mm) ||
        !parse_ndigits(f->s + 4, 2, ss)) {
        return false;
    }
    for (size_t i = 7; i < f->len; i++) {
        if (f->s[i] < '0' || f->s[i] > '9') {
            return false;
        }
    }
    return true;
}

static bool is_leap_year(int y)
{
    return (y % 4 == 0 && y % 100 != 0) || (y % 400 == 0);
}

static int days_in_month(int y, int m)
{
    static const int dm[12] = {31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31};
    if (m == 2 && is_leap_year(y)) {
        return 29;
    }
    return dm[m - 1];
}

static bool datetime_ok(int y, int mo, int d, int h, int mi, int s)
{
    if (y < 1980 || y > 2099) {
        return false;
    }
    if (mo < 1 || mo > 12) {
        return false;
    }
    if (d < 1 || d > days_in_month(y, mo)) {
        return false;
    }
    if (h < 0 || h > 23 || mi < 0 || mi > 59) {
        return false;
    }
    /* 闰秒 23:59:60 暂不支持：Unix 时间不计数闰秒，硬映射会与 PPS 错位。
     * 一次闰秒会被判为无效帧，下一帧恢复；概率极低，先按拒绝处理。 */
    if (s < 0 || s > 59) {
        return false;
    }
    return true;
}

/**
 * 公历日期 → 1970-01-01 起的天数（Howard Hinnant 算法）。
 * 自己算而不用 timegm()：ESP-IDF 的 newlib 时区/闰秒行为不应影响授时核心，
 * 且这段逻辑要能在主机上原样单测。
 */
static int64_t days_from_civil(int y, unsigned m, unsigned d)
{
    y -= m <= 2;
    const int era = (y >= 0 ? y : y - 399) / 400;
    const unsigned yoe = (unsigned)(y - era * 400);
    const unsigned doy = (153u * (m + (m > 2 ? (unsigned)-3 : 9u)) + 2u) / 5u + d - 1u;
    const unsigned doe = yoe * 365u + yoe / 4u - yoe / 100u + doy;
    return (int64_t)era * 146097 + (int64_t)doe - 719468;
}

static bool make_utc_us(int y, int mo, int d, int h, int mi, int s, int64_t *utc_us)
{
    if (!datetime_ok(y, mo, d, h, mi, s)) {
        return false;
    }
    const int64_t days = days_from_civil(y, (unsigned)mo, (unsigned)d);
    const int64_t sec = days * 86400 + h * 3600 + mi * 60 + s;
    *utc_us = sec * 1000000;
    return true;
}

bool nmea_time_parse_zda(const char *line, size_t len, int64_t *utc_us)
{
    if (line == NULL || utc_us == NULL || !sentence_is(line, len, "ZDA")) {
        return false;
    }

    field_t f[NMEA_MAX_FIELDS];
    size_t n = split_fields(line, len, f, NMEA_MAX_FIELDS);
    if (n < 5) {   /* id,time,dd,mm,yyyy；ltzh/ltzn 可空，忽略 */
        return false;
    }

    int hh, mm, ss, dd, mo, yy;
    if (!parse_hhmmss(&f[1], &hh, &mm, &ss)) {
        return false;
    }
    if (f[2].len != 2 || f[3].len != 2 || f[4].len != 4) {
        return false;
    }
    if (!parse_ndigits(f[2].s, 2, &dd) ||
        !parse_ndigits(f[3].s, 2, &mo) ||
        !parse_ndigits(f[4].s, 4, &yy)) {
        return false;
    }

    return make_utc_us(yy, mo, dd, hh, mm, ss, utc_us);
}

int nmea_rmc_fix_status(const char *line, size_t len)
{
    if (line == NULL || !sentence_is(line, len, "RMC")) {
        return -1;
    }

    field_t f[NMEA_MAX_FIELDS];
    const size_t n = split_fields(line, len, f, NMEA_MAX_FIELDS);
    if (n < 3) {
        return 0;   /* 截断到连 status 都没有，按无效处理 */
    }
    return (f[2].len == 1 && f[2].s[0] == 'A') ? 1 : 0;
}

bool nmea_time_parse_rmc(const char *line, size_t len, int64_t *utc_us)
{
    if (line == NULL || utc_us == NULL || !sentence_is(line, len, "RMC")) {
        return false;
    }

    field_t f[NMEA_MAX_FIELDS];
    size_t n = split_fields(line, len, f, NMEA_MAX_FIELDS);
    if (n < 10) {   /* 至少到日期字段 */
        return false;
    }

    /* status: A=有效定位，V=无效。无定位时 RMC 仍有时间但日期可能为空，
     * 不能拿来锚定，否则会把"模块内部时间"当成 GPS 时间。 */
    if (f[2].len != 1 || f[2].s[0] != 'A') {
        return false;
    }

    int hh, mm, ss;
    if (!parse_hhmmss(&f[1], &hh, &mm, &ss)) {
        return false;
    }

    if (f[9].len != 6) {   /* ddmmyy */
        return false;
    }
    int dd, mo, yy;
    if (!parse_ndigits(f[9].s, 2, &dd) ||
        !parse_ndigits(f[9].s + 2, 2, &mo) ||
        !parse_ndigits(f[9].s + 4, 2, &yy)) {
        return false;
    }

    /* NMEA 两位年份：00~79 → 2000~2079，80~99 → 1980~1999（与常见实现一致）。 */
    const int year = (yy < 80) ? (2000 + yy) : (1900 + yy);
    return make_utc_us(year, mo, dd, hh, mm, ss, utc_us);
}

bool nmea_time_parse(const char *line, size_t len, int64_t *utc_us)
{
    if (line == NULL || utc_us == NULL) {
        return false;
    }
    /* ZDA 优先：字段独立、不依赖定位状态，是主时间源。 */
    if (sentence_is(line, len, "ZDA")) {
        return nmea_time_parse_zda(line, len, utc_us);
    }
    if (sentence_is(line, len, "RMC")) {
        return nmea_time_parse_rmc(line, len, utc_us);
    }
    return false;
}
