#include <stdio.h>
#include <string.h>
#include "nmea.h"

static int fails = 0;
static void expect(int cond, const char *what)
{
    printf("%s  %s\n", cond ? "PASS" : "FAIL", what);
    if (!cond) fails++;
}

static int check(const char *s)
{
    return nmea_checksum_ok(s, strlen(s));
}

int main(void)
{
    /* 全部取自 DX-GP22 NMEA 协议规范里的官方示例 */
    expect(check("$GNGGA,073028.600,2236.40101,N,11349.73472,E,1,19,0.8,14.2,M,-4.0,M,,*6E"), "GGA 示例");
    expect(check("$GNZDA,073030.200,09,07,2024,00,00*47"), "ZDA 示例");
    expect(check("$GNRMC,073028.600,A,2236.40101,N,11349.73472,E,0.00,0.00,090724,,,A,V*00"), "RMC 示例");
    expect(check("$GNGLL,2236.40101,N,11349.73472,E,073028.600,A,A*45"), "GLL 示例");
    expect(check("$GPTXT,01,01,01,ANTENNA OPEN*25"), "TXT 示例");

    /* 反向用例 */
    expect(!check("$GNZDA,073030.200,09,07,2024,00,00*48"), "校验和错一位必须拒绝");
    expect(!check("$GNZDA,073030.200,09,07,2024,00,00"), "缺 *CS 必须拒绝");
    expect(!check("GNGGA,..*6E"), "缺 $ 必须拒绝");
    expect(!check("$GN*GG"), "校验和非十六进制必须拒绝");
    expect(!check("$*"), "过短必须拒绝");

    /* 分帧：逐字节喂，且前面掺垃圾 + CRLF 结尾 */
    nmea_line_t r;
    nmea_line_reset(&r);
    const char *frame = "garbage$GNZDA,073030.200,09,07,2024,00,00*47\r\n";
    const char *line = NULL;
    size_t len = 0;
    int complete = 0;
    for (const char *p = frame; *p; p++) {
        if (nmea_line_feed(&r, (unsigned char)*p, &line, &len)) {
            complete++;
            expect(nmea_checksum_ok(line, len), "逐字节分帧后校验通过");
            expect(len == strlen("$GNZDA,073030.200,09,07,2024,00,00*47"), "分帧长度正确");
        }
    }
    expect(complete == 1, "只产出 1 条完整句子");

    /* 半截帧被新 '$' 打断后仍能恢复 */
    nmea_line_reset(&r);
    const char *broken = "$GNZDA,0730$GNZDA,073030.200,09,07,2024,00,00*47\r\n";
    complete = 0;
    for (const char *p = broken; *p; p++) {
        if (nmea_line_feed(&r, (unsigned char)*p, &line, &len)) {
            complete++;
            expect(nmea_checksum_ok(line, len), "半截帧被打断后可恢复");
        }
    }
    expect(complete == 1, "只产出 1 条完整句子(恢复)");

    printf("\n%s\n", fails == 0 ? "ALL PASS" : "HAS FAILURES");
    return fails != 0;
}
