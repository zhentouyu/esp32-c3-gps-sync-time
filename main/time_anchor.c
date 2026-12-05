#include "time_anchor.h"

#include <stddef.h>

#define US_PER_SEC 1000000LL

/* 规格：连续超过 10 个 PPS 未绑定 → 0x01；超过 100 个 → 0x02。 */
#define DEGRADE_WARN_PPS   10u
#define DEGRADE_SEVERE_PPS 100u

/* 规格缺口补充：PPS 完全停止时，"未绑定 PPS 数"不再增长，必须改用时间判断，
 * 否则会拿着旧锚点无限外推、状态却一直是 0x00。
 * 2 秒 = 连续丢两个 1Hz 脉冲；10 秒足够确认不是偶发。 */
#define PPS_SILENCE_WARN_US   (2 * 1000000LL)
#define PPS_SILENCE_SEVERE_US (10 * 1000000LL)

void time_anchor_init(time_anchor_t *a)
{
    if (a == NULL) {
        return;
    }
    *a = (time_anchor_t){0};
}

void time_anchor_on_pps(time_anchor_t *a, int64_t local_us)
{
    if (a == NULL) {
        return;
    }

    a->latest_pps_local_us = local_us;
    a->pps_seq++;

    /* 每个新的 PPS 都意味着"又有 1 秒没有新的 NMEA 绑定上"。
     * 绑定成功时清零，所以它天然表示"连续未绑定"的 PPS 数。 */
    if (a->unbound_pps < UINT32_MAX) {
        a->unbound_pps++;
    }
}

bool time_anchor_on_utc(time_anchor_t *a, int64_t utc_us)
{
    if (a == NULL || a->pps_seq == 0) {
        return false;   /* 还没见过 PPS，无从对齐 */
    }
    if (utc_us % US_PER_SEC != 0) {
        return false;   /* 锚点必须落在整秒边界上 */
    }
    if (a->bound_seq == a->pps_seq) {
        return false;   /* 最新 PPS 已绑过：重复句子不重复绑定 */
    }

    a->utc_us = utc_us;
    a->pps_local_us = a->latest_pps_local_us;
    a->bound_seq = a->pps_seq;
    a->valid = true;
    a->unbound_pps = 0;
    return true;
}

bool time_anchor_now(const time_anchor_t *a, int64_t local_us,
                     int64_t *utc_us, uint8_t *state)
{
    if (a == NULL) {
        return false;
    }

    uint8_t st;
    const int64_t silence_us = local_us - a->latest_pps_local_us;
    const bool pps_warn = a->valid && silence_us > PPS_SILENCE_WARN_US;
    const bool pps_severe = a->valid && silence_us > PPS_SILENCE_SEVERE_US;

    if (!a->valid) {
        st = 0x03;
    } else if (a->unbound_pps > DEGRADE_SEVERE_PPS || pps_severe) {
        st = 0x02;
    } else if (a->unbound_pps > DEGRADE_WARN_PPS || pps_warn) {
        st = 0x01;
    } else {
        st = 0x00;
    }

    if (state != NULL) {
        *state = st;
    }
    if (!a->valid) {
        return false;
    }

    if (utc_us != NULL) {
        *utc_us = a->utc_us + (local_us - a->pps_local_us);
    }
    return true;
}
