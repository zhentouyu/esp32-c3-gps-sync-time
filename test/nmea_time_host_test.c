#include <stdio.h>
#include <string.h>

#include "nmea.h"
#include "nmea_time.h"

static int fails = 0;

static void expect(int cond, const char *what)
{
    printf("%s  %s\n", cond ? "PASS" : "FAIL", what);
    if (!cond) fails++;
}

/** 按 NMEA 规则给 body（不含 $ 与 *CS）补上校验和，构造真实句子。 */
static void make_sentence(char *out, size_t cap, const char *body)
{
    uint8_t sum = 0;
    for (const char *p = body; *p; p++) {
        sum ^= (uint8_t)*p;
    }
    snprintf(out, cap, "$%s*%02X", body, sum);
}

/** 解析一条句子并与期望的 Unix 秒比较（内部按微秒存储）。 */
static void expect_utc(const char *line, long long expected_sec, const char *what)
{
    int64_t utc_us = 0;
    bool ok = nmea_time_parse(line, strlen(line), &utc_us);
    expect(ok && utc_us == (int64_t)expected_sec * 1000000, what);
    if (ok && utc_us != (int64_t)expected_sec * 1000000) {
        printf("      期望 %lld s，实际 %lld us\n", expected_sec, (long long)utc_us);
    }
}

static void expect_reject(const char *line, const char *what)
{
    int64_t utc_us = 0;
    expect(!nmea_time_parse(line, strlen(line), &utc_us), what);
}

int main(void)
{
    /* ---------- 官方示例（先确认示例本身校验和正确） ---------- */
    const char *zda = "$GNZDA,073030.200,09,07,2024,00,00*47";
    const char *rmc = "$GNRMC,073028.600,A,2236.40101,N,11349.73472,E,0.00,0.00,090724,,,A,V*00";
    expect(nmea_checksum_ok(zda, strlen(zda)), "ZDA 官方示例校验和正确");
    expect(nmea_checksum_ok(rmc, strlen(rmc)), "RMC 官方示例校验和正确");

    /* 2024-07-09 07:30:30 UTC = 1720510230 */
    expect_utc(zda, 1720510230, "ZDA 解析为正确 UTC 整秒");
    /* 2024-07-09 07:30:28 UTC = 1720510228 */
    expect_utc(rmc, 1720510228, "RMC 解析为正确 UTC 整秒");

    /* ---------- talker 任意 ---------- */
    char buf[128];
    make_sentence(buf, sizeof(buf), "GPZDA,073030.200,09,07,2024,00,00");
    expect_utc(buf, 1720510230, "GP talker 可解析");
    make_sentence(buf, sizeof(buf), "BDZDA,073030.200,09,07,2024,00,00");
    expect_utc(buf, 1720510230, "BD talker 可解析");
    make_sentence(buf, sizeof(buf), "GLRMC,073028.600,A,2236.40101,N,11349.73472,E,0.00,0.00,090724,,,A");
    expect_utc(buf, 1720510228, "GL talker RMC 可解析");

    /* ---------- 日期/时间合法性 ---------- */
    make_sentence(buf, sizeof(buf), "GNZDA,120000.000,29,02,2024,00,00");
    expect_utc(buf, 1709208000, "闰年 2024-02-29 合法");

    make_sentence(buf, sizeof(buf), "GNZDA,120000.000,29,02,2023,00,00");
    expect_reject(buf, "非闰年 2023-02-29 必须拒绝");

    make_sentence(buf, sizeof(buf), "GNZDA,240000.000,09,07,2024,00,00");
    expect_reject(buf, "小时 24 必须拒绝");

    make_sentence(buf, sizeof(buf), "GNZDA,076000.000,09,07,2024,00,00");
    expect_reject(buf, "分钟 60 必须拒绝");

    make_sentence(buf, sizeof(buf), "GNZDA,073060.000,09,07,2024,00,00");
    expect_reject(buf, "秒 60（闰秒）当前必须拒绝");

    make_sentence(buf, sizeof(buf), "GNZDA,073030.200,32,07,2024,00,00");
    expect_reject(buf, "日 32 必须拒绝");

    make_sentence(buf, sizeof(buf), "GNZDA,073030.200,09,13,2024,00,00");
    expect_reject(buf, "月 13 必须拒绝");

    /* ---------- 字段缺失 / 畸形 ---------- */
    make_sentence(buf, sizeof(buf), "GNZDA,073030.200,09,07,2024");
    expect_utc(buf, 1720510230, "ZDA 可省略 ltzh/ltzn（只留到年份）");

    const char *zda_no_zone = "$GNZDA,073030.200,09,07,2024,,*47";
    expect(nmea_checksum_ok(zda_no_zone, strlen(zda_no_zone)), "空时区 ZDA 校验和正确");
    expect_utc(zda_no_zone, 1720510230, "空时区字段可接受");

    make_sentence(buf, sizeof(buf), "GNZDA,0730,09,07,2024,00,00");
    expect_reject(buf, "时间字段过短必须拒绝");

    make_sentence(buf, sizeof(buf), "GNZDA,073030.200,9,07,2024,00,00");
    expect_reject(buf, "日期字段非两位必须拒绝");

    make_sentence(buf, sizeof(buf), "GNZDA,073030.200,09,07,24,00,00");
    expect_reject(buf, "年份非四位必须拒绝");

    /* 小数部分只校验格式，值被丢弃：.000 与 .999 指向同一整秒 */
    make_sentence(buf, sizeof(buf), "GNZDA,073030.999,09,07,2024,00,00");
    expect_utc(buf, 1720510230, "小数部分不参与锚点（.999 仍归到 :30）");

    make_sentence(buf, sizeof(buf), "GNZDA,073030.x99,09,07,2024,00,00");
    expect_reject(buf, "小数部分含非数字必须拒绝");

    /* ---------- RMC 专项 ---------- */
    make_sentence(buf, sizeof(buf), "GNRMC,073028.600,V,2236.40101,N,11349.73472,E,0.00,0.00,090724,,,A");
    expect_reject(buf, "RMC 状态 V（无定位）必须拒绝");

    make_sentence(buf, sizeof(buf), "GNRMC,,,,,,,,,,,");
    expect_reject(buf, "RMC 全空（无定位）必须拒绝");

    make_sentence(buf, sizeof(buf), "GNRMC,073028.600,a,2236.40101,N,11349.73472,E,0.00,0.00,090724,,,A");
    expect_reject(buf, "RMC 状态小写 a 必须拒绝");

    /* ---------- 定位状态判断（给 ZDA 门控用） ---------- */
    expect(nmea_rmc_fix_status(rmc, strlen(rmc)) == 1, "官方 RMC 状态 A 判为有效");
    const char *rmc_v = "$GNRMC,072441.000,V,,,,,,,051226,,,N,V*2F";
    expect(nmea_checksum_ok(rmc_v, strlen(rmc_v)), "真机无定位 RMC 校验和正确");
    expect(nmea_rmc_fix_status(rmc_v, strlen(rmc_v)) == 0, "真机 RMC 状态 V 判为无效");
    make_sentence(buf, sizeof(buf), "GNRMC,073028.600,,2236.40101,N,11349.73472,E,0.00,0.00,090724,,,A");
    expect(nmea_rmc_fix_status(buf, strlen(buf)) == 0, "RMC status 为空判为无效");
    const char *gga_short = "$GNGGA,1,2,3*00";
    expect(nmea_rmc_fix_status(gga_short, strlen(gga_short)) == -1, "GGA 不是 RMC 返回 -1");

    /* 2000-01-01 00:00:00 UTC = 946684800 */
    make_sentence(buf, sizeof(buf), "GNRMC,000000.000,A,0000.000,N,00000.000,E,0.0,0.0,010100,,,A");
    expect_utc(buf, 946684800, "RMC 两位年份 00 映射到 2000");

    make_sentence(buf, sizeof(buf), "GNRMC,073028.600,A,2236.40101,N,11349.73472,E,0.00,0.00,09072,,,A");
    expect_reject(buf, "RMC 日期字段长度错误必须拒绝");

    /* ---------- 非时间句子 ---------- */
    const char *gga = "$GNGGA,073028.600,2236.40101,N,11349.73472,E,1,19,0.8,14.2,M,-4.0,M,,*6E";
    expect_reject(gga, "GGA 不是时间源，必须拒绝");

    make_sentence(buf, sizeof(buf), "GNZDB,073030.200,09,07,2024,00,00");
    expect_reject(buf, "相似但不同的句子类型必须拒绝");

    expect_reject("GNZDA,073030.200,09,07,2024,00,00", "缺 '$' 必须拒绝");

    printf("\n%s\n", fails == 0 ? "ALL PASS" : "HAS FAILURES");
    return fails != 0;
}
