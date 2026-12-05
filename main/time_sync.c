#include "time_sync.h"

#include <stddef.h>

#include "esp_log.h"
#include "esp_timer.h"
#include "fix_gate.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "pps_capture.h"
#include "time_anchor.h"

static const char *TAG = "time_sync";

static time_anchor_t s_anchor;
static fix_gate_t s_fix;
static SemaphoreHandle_t s_lock;
static uint32_t s_seen_pps_seq;     /* 已喂给锚点状态机的 PPS 序号 */
static bool s_logged_first_pps;

static bool lock(void)
{
    if (s_lock == NULL) {
        return false;
    }
    return xSemaphoreTake(s_lock, portMAX_DELAY) == pdTRUE;
}

static void unlock(void)
{
    xSemaphoreGive(s_lock);
}

/**
 * 把 ISR 累计的 PPS 边沿补记到锚点里。调用者必须已持锁。
 *
 * 如果任务被耽搁、一次跨过多个 PPS，我们只拿得到"最近一个"的时刻。
 * 这里按缺失个数多次调用 on_pps，让未绑定计数（降级判定）不丢；
 * 时刻统一用最近值，因为锚点本来也只会绑定最近一个 PPS。
 */
static void feed_new_pps_locked(void)
{
    int64_t last_us = 0;
    uint32_t seq = 0;
    if (!pps_capture_read(&last_us, &seq)) {
        return;
    }
    if (seq == s_seen_pps_seq) {
        return;
    }

    const uint32_t new_edges = seq - s_seen_pps_seq;
    for (uint32_t i = 0; i < new_edges; i++) {
        time_anchor_on_pps(&s_anchor, last_us);
    }
    s_seen_pps_seq = seq;

    if (!s_logged_first_pps) {
        /* 首个 PPS 单独打一条：这是"GPIO3 接对了"的最直接证据。 */
        ESP_LOGI(TAG, "收到首个 PPS，边沿本地时刻 %lld us", (long long)last_us);
        s_logged_first_pps = true;
    }
}

esp_err_t time_sync_init(int pps_gpio)
{
    time_anchor_init(&s_anchor);
    fix_gate_init(&s_fix);
    s_seen_pps_seq = 0;
    s_logged_first_pps = false;

    s_lock = xSemaphoreCreateMutex();
    if (s_lock == NULL) {
        ESP_LOGE(TAG, "创建互斥锁失败");
        return ESP_ERR_NO_MEM;
    }

    esp_err_t err = pps_capture_init(pps_gpio);
    if (err != ESP_OK) {
        return err;
    }

    ESP_LOGI(TAG, "时间同步就绪（状态初始为 0x03 未锁定）");
    return ESP_OK;
}

void time_sync_poll(void)
{
    if (!lock()) {
        return;
    }
    feed_new_pps_locked();
    unlock();
}

bool time_sync_on_nmea(int64_t utc_us, bool fix_source)
{
    if (!lock()) {
        return false;
    }

    /* 先吃掉新 PPS，再绑定：NMEA 句子总在它对应的 PPS 之后到达，
     * 顺序反了会把这一秒的时间绑到上一秒的 PPS 上。 */
    feed_new_pps_locked();

    if (fix_source) {
        /* RMC status=A 是模块对"定位有效"的明确表态，直接开门。 */
        fix_gate_mark(&s_fix, esp_timer_get_time());
    } else if (!fix_gate_fresh(&s_fix, esp_timer_get_time())) {
        /* ZDA 没有定位状态字段。无定位时模块仍会输出 RTC 时间，
         * 看起来完全正常；这里必须靠 RMC-A 门控挡住。 */
        unlock();
        return false;
    }

    const bool bound = time_anchor_on_utc(&s_anchor, utc_us);
    unlock();
    return bound;
}

void time_sync_on_fix_lost(void)
{
    if (!lock()) {
        return;
    }
    /* RMC 变 V 说明定位丢了：立即关门，不等 2 秒窗口自然过期。 */
    fix_gate_clear(&s_fix);
    unlock();
}

bool time_sync_now(int64_t *utc_us, uint8_t *state)
{
    time_sync_poll();

    /* 本地时刻取在锁外：它与锚点读取之间隔几微秒，
     * 远小于 USB 往返和后续调时精度要求，没必要为它拉长临界区。 */
    const int64_t local_us = esp_timer_get_time();

    if (!lock()) {
        return false;
    }
    const bool ok = time_anchor_now(&s_anchor, local_us, utc_us, state);
    unlock();
    return ok;
}
