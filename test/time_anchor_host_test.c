#include <stdio.h>

#include "time_anchor.h"

#define BASE_UTC (1720510230LL * 1000000LL)   /* 2024-07-09 07:30:30 UTC */
#define SEC     1000000LL

static int fails = 0;

static void expect(int cond, const char *what)
{
    printf("%s  %s\n", cond ? "PASS" : "FAIL", what);
    if (!cond) fails++;
}

/** 连续喂 count 个 PPS，间隔 1 秒，返回最后一个 PPS 的本地时刻。 */
static int64_t feed_pps(time_anchor_t *a, int64_t start_us, int count)
{
    int64_t t = start_us;
    for (int i = 0; i < count; i++) {
        t += SEC;
        time_anchor_on_pps(a, t);
    }
    return t;
}

int main(void)
{
    time_anchor_t a;
    int64_t utc = 0;
    uint8_t st = 0xFF;

    /* ---------- 从未锁定 ---------- */
    time_anchor_init(&a);
    expect(!time_anchor_now(&a, 123, &utc, &st), "未锁定时 now 返回 false");
    expect(st == 0x03, "未锁定状态为 0x03");
    expect(!time_anchor_on_utc(&a, BASE_UTC), "没有 PPS 时绑定必须失败");
    expect(!time_anchor_now(&a, 0, &utc, &st) && st == 0x03, "绑定失败后仍为 0x03");

    /* ---------- 正常绑定与外推 ---------- */
    time_anchor_init(&a);
    time_anchor_on_pps(&a, 1000000);
    expect(time_anchor_on_utc(&a, BASE_UTC), "PPS 之后首次绑定成功");
    expect(time_anchor_now(&a, 1500000, &utc, &st), "锁定后 now 可用");
    expect(utc == BASE_UTC + 500000, "外推 0.5s 正确");
    expect(st == 0x00, "正常状态为 0x00");

    /* ---------- 同一个 PPS 不重复绑定 ---------- */
    expect(!time_anchor_on_utc(&a, BASE_UTC + SEC), "同一 PPS 不能被绑定第二次");
    expect(time_anchor_now(&a, 1500000, &utc, &st) && utc == BASE_UTC + 500000,
           "重复句子没有移动锚点");

    /* ---------- 多个悬空 PPS 只绑最近一个 ---------- */
    time_anchor_init(&a);
    time_anchor_on_pps(&a, 1000000);
    time_anchor_on_pps(&a, 2000000);
    time_anchor_on_pps(&a, 3000000);
    expect(time_anchor_on_utc(&a, BASE_UTC + 2 * SEC), "多悬空 PPS 时仍能绑定");
    expect(a.pps_local_us == 3000000, "锚点取最近一个 PPS（3s），旧的被丢弃");
    expect(time_anchor_now(&a, 3200000, &utc, &st) &&
           utc == BASE_UTC + 2 * SEC + 200000,
           "绑定后从最近的 PPS 继续外推");

    /* ---------- 锚点必须是整秒 ---------- */
    time_anchor_init(&a);
    time_anchor_on_pps(&a, 1000000);
    expect(!time_anchor_on_utc(&a, BASE_UTC + 1), "非整秒 UTC 必须拒绝");

    /* ---------- 降级状态边界 ---------- */
    time_anchor_init(&a);
    time_anchor_on_pps(&a, 1000000);
    time_anchor_on_utc(&a, BASE_UTC);          /* 锁定，unbound=0 */

    int64_t last = feed_pps(&a, 1000000, 10);  /* unbound=10 */
    expect(time_anchor_now(&a, last, &utc, &st) && st == 0x00,
           "恰好 10 个 PPS 未绑定仍是 0x00（超过 10 才降级）");

    last = feed_pps(&a, last, 1);              /* unbound=11 */
    expect(time_anchor_now(&a, last, &utc, &st) && st == 0x01,
           "第 11 个未绑定进入 0x01");

    last = feed_pps(&a, last, 89);             /* unbound=100 */
    expect(time_anchor_now(&a, last, &utc, &st) && st == 0x01,
           "100 个未绑定仍是 0x01（超过 100 才严重降级）");

    last = feed_pps(&a, last, 1);              /* unbound=101 */
    expect(time_anchor_now(&a, last, &utc, &st) && st == 0x02,
           "第 101 个未绑定进入 0x02");

    /* 降级期间仍用旧锚点外推 */
    expect(time_anchor_now(&a, last + 500000, &utc, &st) &&
           utc == BASE_UTC + (last + 500000 - 1000000),
           "严重降级仍按旧锚点外推");
    expect(st == 0x02, "外推时状态仍为 0x02");

    /* 重新绑定后立刻恢复 */
    expect(time_anchor_on_utc(&a, BASE_UTC + 101 * SEC), "降级后可重新绑定");
    expect(a.unbound_pps == 0, "重新绑定后未绑定计数清零");
    expect(time_anchor_now(&a, last + 500000, &utc, &st) && st == 0x00,
           "重新绑定后状态恢复 0x00");
    expect(utc == BASE_UTC + 101 * SEC + 500000, "重新绑定后外推正确");

    /* ---------- PPS 完全静默：用时间判据降级 ---------- */
    time_anchor_init(&a);
    time_anchor_on_pps(&a, 1000000);
    time_anchor_on_utc(&a, BASE_UTC);

    expect(time_anchor_now(&a, 1000000 + 2 * SEC, &utc, &st) && st == 0x00,
           "静默恰好 2 秒仍为 0x00");
    expect(time_anchor_now(&a, 1000000 + 2 * SEC + 1, &utc, &st) && st == 0x01,
           "静默超过 2 秒进入 0x01");
    expect(time_anchor_now(&a, 1000000 + 10 * SEC, &utc, &st) && st == 0x01,
           "静默恰好 10 秒仍为 0x01");
    expect(time_anchor_now(&a, 1000000 + 10 * SEC + 1, &utc, &st) && st == 0x02,
           "静默超过 10 秒进入 0x02");
    expect(utc == BASE_UTC + 10 * SEC + 1, "静默期间仍按旧锚点外推");

    /* 新 PPS 到来后静默计时清零；此时未绑定计数=1，仍在正常范围 */
    time_anchor_on_pps(&a, 1000000 + 11 * SEC);
    expect(time_anchor_now(&a, 1000000 + 11 * SEC, &utc, &st) && st == 0x00,
           "新 PPS 到达后静默降级解除");
    expect(time_anchor_on_utc(&a, BASE_UTC + 11 * SEC), "静默恢复后可重新绑定");

    /* ---------- init 可复位已有锚点 ---------- */
    time_anchor_init(&a);
    expect(!time_anchor_now(&a, 0, &utc, &st) && st == 0x03,
           "init 后回到未锁定状态");

    printf("\n%s\n", fails == 0 ? "ALL PASS" : "HAS FAILURES");
    return fails != 0;
}
