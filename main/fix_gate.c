#include "fix_gate.h"

#include <stddef.h>

void fix_gate_init(fix_gate_t *g)
{
    if (g == NULL) {
        return;
    }
    g->have_fix = false;
    g->last_fix_us = 0;
}

void fix_gate_mark(fix_gate_t *g, int64_t now_us)
{
    if (g == NULL) {
        return;
    }
    g->have_fix = true;
    g->last_fix_us = now_us;
}

void fix_gate_clear(fix_gate_t *g)
{
    if (g == NULL) {
        return;
    }
    /* 保留 last_fix_us 便于调试，但 have_fix=false 已经足够关门。 */
    g->have_fix = false;
}

bool fix_gate_fresh(const fix_gate_t *g, int64_t now_us)
{
    if (g == NULL || !g->have_fix) {
        return false;
    }
    /* 正常情况 now >= last；若时间源回绕/异常，按过期处理而不是误开。 */
    if (now_us < g->last_fix_us) {
        return false;
    }
    return (now_us - g->last_fix_us) <= FIX_GATE_WINDOW_US;
}
