#include "gps_uart.h"

#include "app_config.h"
#include "driver/uart.h"
#include "esp_log.h"

static const char *TAG = "gps_uart";

esp_err_t gps_uart_init(uint32_t baud)
{
    const uart_config_t cfg = {
        .baud_rate  = (int)baud,
        .data_bits  = UART_DATA_8_BITS,
        .parity     = UART_PARITY_DISABLE,
        .stop_bits  = UART_STOP_BITS_1,
        .flow_ctrl  = UART_HW_FLOWCTRL_DISABLE,
        .source_clk = UART_SCLK_DEFAULT,
    };

    esp_err_t err = uart_param_config(GPS_UART_PORT, &cfg);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "param_config 失败: %s", esp_err_to_name(err));
        return err;
    }

    /* TX/RX 显式指定：C3 的 UART1 默认脚是 GPIO6/7，但 SuperMini 上 6/7 未必引到
     * 排针，靠默认值等于赌，不如写死。 */
    err = uart_set_pin(GPS_UART_PORT, GPS_UART_TX_GPIO, GPS_UART_RX_GPIO,
                       UART_PIN_NO_CHANGE, UART_PIN_NO_CHANGE);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "set_pin 失败: %s", esp_err_to_name(err));
        return err;
    }

    /* tx_buffer_size = 0：发送走阻塞直写，配置帧只有几十字节，
     * 开 DMA/环形缓冲只会多一层拷贝和延迟。 */
    err = uart_driver_install(GPS_UART_PORT, GPS_UART_RX_BUF, 0, 0, NULL, 0);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "driver_install 失败: %s", esp_err_to_name(err));
        return err;
    }

    ESP_LOGI(TAG, "UART%d 就绪 TX=GPIO%d RX=GPIO%d @%u",
             (int)GPS_UART_PORT, GPS_UART_TX_GPIO, GPS_UART_RX_GPIO,
             (unsigned)baud);
    return ESP_OK;
}

esp_err_t gps_uart_set_baud(uint32_t baud)
{
    esp_err_t err = uart_set_baudrate(GPS_UART_PORT, baud);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "set_baudrate(%u) 失败: %s", (unsigned)baud, esp_err_to_name(err));
        return err;
    }
    uart_flush_input(GPS_UART_PORT);
    return ESP_OK;
}

void gps_uart_flush(void)
{
    uart_flush_input(GPS_UART_PORT);
}

int gps_uart_read(uint8_t *buf, size_t len, uint32_t timeout_ms)
{
    return uart_read_bytes(GPS_UART_PORT, buf, len, pdMS_TO_TICKS(timeout_ms));
}

int gps_uart_write(const uint8_t *buf, size_t len)
{
    return uart_write_bytes(GPS_UART_PORT, buf, len);
}
