#include <stdio.h>

#include "fix_gate.h"

#define SEC 1000000LL

static int fails = 0;

static void expect(int cond, const char *what)
{
    printf("%s  %s\n", cond ? "PASS" : "FAIL", what);
    if (!cond) fails++;
}

int main(void)
{
    fix_gate_t g;

    fix_gate_init(&g);
    expect(!fix_gate_fresh(&g, 0), "从未定位时门是关的");
    expect(!fix_gate_fresh(&g, 10 * SEC), "没有 mark 时门始终关");

    fix_gate_mark(&g, 10 * SEC);
    expect(fix_gate_fresh(&g, 10 * SEC), "mark 当时门开");
    expect(fix_gate_fresh(&g, 11 * SEC), "1 秒后仍开（1Hz RMC 正常间隔）");
    expect(fix_gate_fresh(&g, 12 * SEC), "恰好 2 秒仍开（窗口边界包含）");
    expect(!fix_gate_fresh(&g, 12 * SEC + 1), "超过 2 秒必须关门");

    /* RMC 明确变 V 时要立即关门，不等窗口自然过期 */
    fix_gate_mark(&g, 20 * SEC);
    expect(fix_gate_fresh(&g, 20 * SEC + 100), "重新 mark 后门又开");
    fix_gate_clear(&g);
    expect(!fix_gate_fresh(&g, 20 * SEC + 200), "clear 后立即关门");

    /* 时钟异常（now 早于 last）按过期处理，不能误开 */
    fix_gate_init(&g);
    fix_gate_mark(&g, 30 * SEC);
    expect(!fix_gate_fresh(&g, 29 * SEC), "now 早于 last 时按过期处理");

    /* 再次 mark 可恢复 */
    expect(fix_gate_fresh(&g, 31 * SEC), "mark 后时钟恢复正常仍开");

    printf("\n%s\n", fails == 0 ? "ALL PASS" : "HAS FAILURES");
    return fails != 0;
}
