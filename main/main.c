/**
 * ESP32-C3 GPS 高精度授时终端
 * 切片 A：GPS 模块上电探测 + 波特率/星座/NMEA 频率配置
 * 切片 B：NMEA 时间解析 + PPS 捕获 + 锚点绑定 + 降级状态
 * 切片 C：USB 二进制请求/响应 + 时间合成
 */
#include <stdio.h>
#include <stdlib.h>

#include "app_config.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "gps_link.h"
#include "gps_uart.h"
#include "nmea.h"
#include "nmea_time.h"
#include "time_sync.h"
#include "usb_task.h"

static const char *TAG = "main";

/* 断链退避：1s → 5s → 10s → 30s 封顶 */
static uint32_t next_backoff_ms(uint32_t current)
{
    switch (current) {
    case 1000: return 5000;
    case 5000: return 10000;
    default:   return 30000;
    }
}

/**
 * 切片 A 的验收手段：把收到的每条合法 NMEA 原样打出来。
 * 5 秒收不到合法帧就判定掉线，回到 gps_task 重新自检
 * （对应"GPS 被拔掉/断电后又插回"）。
 */
static void gps_monitor(void)
{
    nmea_line_t reader;
    nmea_line_reset(&reader);

    int frames = 0;
    int bad_checksum = 0;
    bool logged_first_bind = false;
    TickType_t last_frame = xTaskGetTickCount();
    TickType_t last_report = last_frame;
    TickType_t last_status = last_frame;

    while (1) {
        /* PPS 时刻在 ISR 里锁存，这里只推进锚点状态机。
         * 即使后面没收到 NMEA，也要让降级计数跟上。 */
        time_sync_poll();

        uint8_t b;
        if (gps_uart_read(&b, 1, 100) != 1) {
            if (xTaskGetTickCount() - last_frame > pdMS_TO_TICKS(5000)) {
                ESP_LOGW(TAG, "5 秒无合法 NMEA，判定模块掉线");
                return;
            }
            continue;
        }

        const char *line = NULL;
        size_t len = 0;
        if (!nmea_line_feed(&reader, b, &line, &len)) {
            continue;
        }
        if (!nmea_checksum_ok(line, len)) {
            bad_checksum++;
            continue;
        }

        frames++;
        last_frame = xTaskGetTickCount();
        ESP_LOGI(TAG, "<- %.*s", (int)len, line);

        /* RMC 的 A/V 是"定位是否有效"的唯一明确信号：
         *   A → 可信，标记门开并绑定；
         *   V → 立即关门，后续 ZDA 不再被信任；
         * 非 RMC → 若是 ZDA，只有门开时才允许绑定（门控在 time_sync 内部）。 */
        int64_t utc_us = 0;
        const int rmc_status = nmea_rmc_fix_status(line, len);
        bool try_bind = false;
        bool fix_source = false;

        if (rmc_status == 1) {
            if (nmea_time_parse_rmc(line, len, &utc_us)) {
                try_bind = true;
                fix_source = true;
            }
        } else if (rmc_status == 0) {
            time_sync_on_fix_lost();
        } else if (nmea_time_parse_zda(line, len, &utc_us)) {
            try_bind = true;
        }

        if (try_bind && time_sync_on_nmea(utc_us, fix_source) && !logged_first_bind) {
            /* 首次绑定成功是关键证据：PPS 与 UTC 已经对上。
             * 后续每秒都会绑定，不再刷屏。 */
            ESP_LOGI(TAG, "首次锚点绑定成功：UTC=%lld",
                     (long long)(utc_us / 1000000));
            logged_first_bind = true;
        }

        if (xTaskGetTickCount() - last_report > pdMS_TO_TICKS(30000)) {
            ESP_LOGI(TAG, "统计：%d 帧，校验失败 %d 条", frames, bad_checksum);
            last_report = xTaskGetTickCount();
        }

        if (xTaskGetTickCount() - last_status > pdMS_TO_TICKS(10000)) {
            int64_t utc = 0;
            uint8_t state = 0x03;
            if (time_sync_now(&utc, &state)) {
                ESP_LOGI(TAG, "授时状态=0x%02X UTC=%lld.%06lld",
                         state, (long long)(utc / 1000000),
                         (long long)(utc % 1000000));
            } else {
                ESP_LOGI(TAG, "授时状态=0x%02X（未锁定）", state);
            }
            last_status = xTaskGetTickCount();
        }
    }
}

static void gps_task(void *arg)
{
    (void)arg;

    uint32_t backoff_ms = 1000;

    while (1) {
        bool configured = false;
        gps_link_result_t r = gps_link_bringup(&configured);

        if (r == GPS_LINK_READY) {
            backoff_ms = 1000;
            ESP_LOGI(TAG, "GPS 就绪（%s）",
                     configured ? "本次已下发配置" : "模块本就已配置");
            gps_monitor();
            ESP_LOGW(TAG, "链路中断，重新自检");
            continue;   /* 掉线后立刻重试，不等待 */
        }

        ESP_LOGW(TAG, "GPS 未就绪，%u ms 后重试", (unsigned)backoff_ms);
        vTaskDelay(pdMS_TO_TICKS(backoff_ms));
        backoff_ms = next_backoff_ms(backoff_ms);
    }
}

void app_main(void)
{
#if !APP_ENABLE_LOGS
    /* 必须在任何业务日志之前关闭：USB 只应出现 19 字节二进制响应。
     * 用 "*" 关掉所有 tag，比逐个模块设置更不容易漏。 */
    esp_log_level_set("*", ESP_LOG_NONE);
#endif

    ESP_LOGI(TAG, "==== ESP32-C3 GPS 授时终端 / 切片 C：USB 二进制协议 ====");
    ESP_LOGI(TAG, "GPS: UART%d TX=GPIO%d RX=GPIO%d PPS=GPIO%d",
             (int)GPS_UART_PORT, GPS_UART_TX_GPIO, GPS_UART_RX_GPIO, GPS_PPS_GPIO);

    ESP_ERROR_CHECK(gps_uart_init(GPS_BAUD_RUN));
    ESP_ERROR_CHECK(time_sync_init(GPS_PPS_GPIO));

    if (xTaskCreate(gps_task, "gps", 4096, NULL, 10, NULL) != pdPASS) {
        ESP_LOGE(TAG, "创建 GPS 任务失败");
        abort();
    }

    /* USB 任务独立启动：GPS 还在探测/等定位时，主机也能收到 0x03 响应，
     * 从而区分"设备没跑"和"设备在跑但尚未锁定"。 */
    esp_err_t usb_err = usb_task_start();
    if (usb_err != ESP_OK) {
        ESP_LOGE(TAG, "创建 USB 任务失败");
        abort();
    }
}
