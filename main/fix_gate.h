/**
 * @file fix_gate.h
 * @brief "最近是否真的有定位"的门控（纯逻辑，可主机单测）。
 *
 * 为什么需要：DX-GP22 在没有定位时会靠 RTC/保持继续输出 ZDA，
 * 字段看起来完全正常。ZDA 本身没有定位状态字段，单看它分不出真假；
 * RMC 的 status 字段（A/V）才是模块对"定位有效"的明确表态。
 *
 * 规则：见过状态 A 的 RMC 后，门在 window 内保持打开；
 * 期间允许 ZDA 参与绑定。超过 window、或 RMC 明确变为 V，
 * 门立刻关闭，ZDA 不再被信任。
 */
#pragma once

#include <stdbool.h>
#include <stdint.h>

/* 2 秒：RMC 1Hz 输出，留一个周期余量，避免偶发丢一帧就误关门。
 * 同样的 2 秒也限制了失去定位后仍拿 RTC 时间绑定的窗口。 */
#define FIX_GATE_WINDOW_US (2 * 1000000LL)

typedef struct {
    bool    have_fix;     /**< 是否见过有效定位 */
    int64_t last_fix_us;  /**< 最近一次有效定位的本地 esp_timer 时刻 */
} fix_gate_t;

void fix_gate_init(fix_gate_t *g);

/** @brief 标记一次有效定位（RMC status = A）。 */
void fix_gate_mark(fix_gate_t *g, int64_t now_us);

/** @brief 明确失效（RMC status = V）：立即关门，不等窗口过期。 */
void fix_gate_clear(fix_gate_t *g);

/** @brief 门是否仍然打开（最近 FIX_GATE_WINDOW_US 内见过有效定位）。 */
bool fix_gate_fresh(const fix_gate_t *g, int64_t now_us);
