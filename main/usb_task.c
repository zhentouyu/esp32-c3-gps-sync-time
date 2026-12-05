/**
 * @file usb_task.c
 * @brief USB 二进制协议任务，见 usb_task.h。
 */

#include "usb_task.h"

#include <stdbool.h>
#include <stdint.h>

#include "driver/usb_serial_jtag.h"
#include "esp_err.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "time_sync.h"
#include "usb_protocol.h"

/* 响应路径优先级高于 GPS 任务：请求到达后必须尽快被取走，
 * 否则 USB 驱动/主机侧的调度会把延迟算进 T4-T1。 */
#define USB_TASK_PRIORITY       12
#define USB_TASK_STACK          4096

/* 一次读最多 64 字节。请求只有 4 字节，这里给足余量是为了
 * 主机误发/粘包时一次读走，避免在驱动环形缓冲里排队。 */
#define USB_RX_CHUNK            64

/* 阻塞读超时只影响空闲时任务多久醒一次，不影响请求延迟：
 * 环形缓冲一有数据，read_bytes 立即返回。 */
#define USB_READ_TIMEOUT_MS     100

/* 19 字节远小于 TX 环形缓冲，正常情况下立即成功；
 * 给 20ms 是为了主机短暂未读时丢包前再等一次。 */
#define USB_WRITE_TIMEOUT_MS    20

static void usb_task(void *arg)
{
    (void)arg;

    /* 控制台（CONFIG_ESP_CONSOLE_USB_SERIAL_JTAG）启动时已经安装过驱动。
     * 这里再装一次会返回 ESP_ERR_INVALID_STATE——那是正常情况，直接复用。
     * 如果将来控制台改走 UART0，这个分支才会真正安装驱动。 */
    usb_serial_jtag_driver_config_t cfg = USB_SERIAL_JTAG_DRIVER_CONFIG_DEFAULT();
    esp_err_t err = usb_serial_jtag_driver_install(&cfg);
    if (err != ESP_OK && err != ESP_ERR_INVALID_STATE) {
        /* 日志已关闭；这里静默退出，让 GPS 授时继续跑。
         * 没有 USB 响应时主机侧会看到超时并重试。 */
        vTaskDelete(NULL);
        return;
    }

    usb_request_t req;
    usb_request_reset(&req);

    uint8_t rx[USB_RX_CHUNK];

    while (1) {
        int n = usb_serial_jtag_read_bytes(rx, sizeof(rx),
                                           pdMS_TO_TICKS(USB_READ_TIMEOUT_MS));
        if (n <= 0) {
            continue;
        }

        for (int i = 0; i < n; i++) {
            if (!usb_request_feed(&req, rx[i])) {
                continue;
            }

            /* 命中合法请求：T2 就是"收到请求"的 UTC。
             * 先取 T2，再取 T3，两个时间戳都在 USB 写之前产生；
             * 主机用 (T3-T2) 扣掉 ESP32 内部处理时间。 */
            int64_t t2_us = 0;
            int64_t t3_us = 0;
            uint8_t state = 0x03;
            bool locked = time_sync_now(&t2_us, &state);

            if (locked) {
                uint8_t state_t3 = state;
                if (time_sync_now(&t3_us, &state_t3)) {
                    state = state_t3;
                } else {
                    /* 理论上不会发生：两次调用之间锚点不会失效。
                     * 真发生了就退化成 t3=t2，主机仍能算出 offset。 */
                    t3_us = t2_us;
                }
            } else {
                /* 从未锁定：状态 0x03，T2/T3 填 0。
                 * 主机按规格不会用 0x03 的样本参与调时。 */
                t2_us = 0;
                t3_us = 0;
                state = 0x03;
            }

            uint8_t resp[USB_RESP_LEN];
            const size_t len = usb_protocol_build_response(resp, sizeof(resp),
                                                           state, t2_us, t3_us);
            if (len == 0) {
                continue;
            }

            if (usb_serial_jtag_write_bytes(resp, len,
                                            pdMS_TO_TICKS(USB_WRITE_TIMEOUT_MS)) != (int)len) {
                /* 写失败不重试：重试会拉长这一帧的 T4，而主机已经按
                 * 超时丢弃本次样本；下一帧仍是干净的。 */
                continue;
            }
        }
    }
}

esp_err_t usb_task_start(void)
{
    if (xTaskCreate(usb_task, "usb", USB_TASK_STACK, NULL,
                    USB_TASK_PRIORITY, NULL) != pdPASS) {
        return ESP_ERR_NO_MEM;
    }
    return ESP_OK;
}
