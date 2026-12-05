#include "pps_capture.h"

#include "driver/gpio.h"
#include "esp_attr.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"

static const char *TAG = "pps";

/* 保护 s_last_us / s_seq：ISR 写、任务读，32 位核上 64 位访问需要临界区。 */
static portMUX_TYPE s_lock = portMUX_INITIALIZER_UNLOCKED;
static volatile int64_t s_last_us;
static volatile uint32_t s_seq;

/**
 * ISR 只做三件事：读硬件计数器、存时刻、加计数。
 * 不解析、不打日志、不唤醒任务 —— 唤醒和锚点更新都留给任务，
 * 这样 ISR 执行时间稳定在几微秒内，不引入额外抖动。
 */
static void IRAM_ATTR pps_isr(void *arg)
{
    (void)arg;
    const int64_t now = esp_timer_get_time();

    portENTER_CRITICAL_ISR(&s_lock);
    s_last_us = now;
    s_seq++;
    portEXIT_CRITICAL_ISR(&s_lock);
}

esp_err_t pps_capture_init(int gpio_num)
{
    if (gpio_num < 0) {
        return ESP_ERR_INVALID_ARG;
    }

    portENTER_CRITICAL(&s_lock);
    s_last_us = 0;
    s_seq = 0;
    portEXIT_CRITICAL(&s_lock);

    const gpio_config_t cfg = {
        .pin_bit_mask = 1ULL << gpio_num,
        .mode = GPIO_MODE_INPUT,
        /* 模块的 PPS 是推挽输出，不依赖内部上下拉；开上下拉反而可能
         * 掩盖接线问题（悬空时被拉成固定电平，看起来像"一直有信号"）。 */
        .pull_up_en = GPIO_PULLUP_DISABLE,
        .pull_down_en = GPIO_PULLDOWN_DISABLE,
        /* 1PPS 的秒边界是上升沿。实测模块为高有效脉冲，
         * 脉宽 100ms，下降沿会比真实秒边界晚 100ms，不能用作锚点。 */
        .intr_type = GPIO_INTR_POSEDGE,
    };

    esp_err_t err = gpio_config(&cfg);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "gpio_config(GPIO%d) 失败: %s", gpio_num, esp_err_to_name(err));
        return err;
    }

    /* ISR service 是全芯片共享的；已经装过就复用，不算错误。 */
    err = gpio_install_isr_service(0);
    if (err != ESP_OK && err != ESP_ERR_INVALID_STATE) {
        ESP_LOGE(TAG, "gpio_install_isr_service 失败: %s", esp_err_to_name(err));
        return err;
    }

    err = gpio_isr_handler_add(gpio_num, pps_isr, NULL);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "gpio_isr_handler_add(GPIO%d) 失败: %s",
                 gpio_num, esp_err_to_name(err));
        return err;
    }

    ESP_LOGI(TAG, "PPS 捕获就绪：GPIO%d 上升沿", gpio_num);
    return ESP_OK;
}

bool pps_capture_read(int64_t *local_us, uint32_t *seq)
{
    portENTER_CRITICAL(&s_lock);
    const int64_t us = s_last_us;
    const uint32_t s = s_seq;
    portEXIT_CRITICAL(&s_lock);

    if (local_us != NULL) {
        *local_us = us;
    }
    if (seq != NULL) {
        *seq = s;
    }
    return s != 0;
}
