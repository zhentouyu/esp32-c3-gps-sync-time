#include "gps_link.h"

#include <stdio.h>
#include <string.h>

#include "app_config.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "gps_uart.h"
#include "nmea.h"

static const char *TAG = "gps_link";

typedef struct {
    int total;
    int zda;
    int rmc;
    int gga;
    int gsv;
} frame_tally_t;

static bool sentence_is(const char *line, size_t len, const char *type)
{
    /* "$" + 2 字符 talker + 3 字符句子类型，例如 $GNZDA / $GPRMC */
    return len >= 6 && memcmp(line + 3, type, 3) == 0;
}

/**
 * 在窗口内监听合法 NMEA 帧。
 *
 * @param log_budget 最多打印几条原始句子（用于确认 talker 是 GN 还是 GP）
 * @return 有效帧数
 */
static int listen_nmea(uint32_t window_ms, int log_budget, frame_tally_t *tally)
{
    nmea_line_t reader;
    nmea_line_reset(&reader);

    frame_tally_t t = {0};
    const TickType_t deadline = xTaskGetTickCount() + pdMS_TO_TICKS(window_ms);

    while ((int32_t)(deadline - xTaskGetTickCount()) > 0) {
        uint8_t b;
        if (gps_uart_read(&b, 1, 20) != 1) {
            continue;
        }

        const char *line = NULL;
        size_t len = 0;
        if (!nmea_line_feed(&reader, b, &line, &len)) {
            continue;
        }
        if (!nmea_checksum_ok(line, len)) {
            continue;
        }

        t.total++;
        if (sentence_is(line, len, "ZDA")) t.zda++;
        if (sentence_is(line, len, "RMC")) t.rmc++;
        if (sentence_is(line, len, "GGA")) t.gga++;
        if (sentence_is(line, len, "GSV")) t.gsv++;

        if (log_budget > 0) {
            ESP_LOGI(TAG, "<- %.*s", (int)len, line);
            log_budget--;
        }
    }

    if (tally != NULL) {
        *tally = t;
    }
    return t.total;
}

/**
 * 发一条 $PCAS 命令，校验和现算。
 *
 * 现算而不是硬编码字节：一旦以后要改句子组合，只有这一行要改，
 * 不用手算十六进制，也就不会出现"改了参数忘了改校验和"的经典事故。
 */
static void send_pcas(const char *body)
{
    uint8_t sum = 0;
    for (const char *p = body; *p != '\0'; p++) {
        sum ^= (uint8_t)*p;
    }

    char frame[96];
    int n = snprintf(frame, sizeof(frame), "$%s*%02X\r\n", body, sum);
    if (n <= 0 || n >= (int)sizeof(frame)) {
        ESP_LOGE(TAG, "命令过长，已丢弃: %s", body);
        return;
    }

    gps_uart_write((const uint8_t *)frame, (size_t)n);
    ESP_LOGI(TAG, "-> %.*s", n - 2, frame);   /* -2 去掉 CR/LF，日志更干净 */
}

gps_link_result_t gps_link_bringup(bool *configured_now)
{
    if (configured_now != NULL) {
        *configured_now = false;
    }

    frame_tally_t t;

    /* ---- 1) 先试运行波特率 ----
     * 命中这条路径的场景：ESP32 复位/重烧，而 GPS 一直有电，配置还在。 */
    ESP_LOGI(TAG, "探测 %d bps ...", GPS_BAUD_RUN);
    if (gps_uart_set_baud(GPS_BAUD_RUN) != ESP_OK) {
        return GPS_LINK_FAILED;
    }
    if (listen_nmea(GPS_PROBE_WINDOW_MS, 2, &t) > 0) {
        ESP_LOGI(TAG, "%d bps 有数据（共 %d 帧）→ 模块已配置，跳过配置",
                 GPS_BAUD_RUN, t.total);
#if GPS_DIAG_SATELLITES
        /* 快路径也会直接返回，所以诊断输出必须在这里单独下发一次。
         * 这一步同时验证 ESP32→GPS 的 TX 通路：如果接下来能收到 GGA/GSV，
         * 说明 GPIO4 发出的命令确实被模块执行了。 */
        ESP_LOGW(TAG, "诊断模式：强制星座 GPS+BDS+GLONASS（$PCAS04,7）并打开 GGA + GSV");
        send_pcas("PCAS04,7");
        vTaskDelay(pdMS_TO_TICKS(100));
        send_pcas(GPS_NMEA_SELECTION_DIAG);
        vTaskDelay(pdMS_TO_TICKS(100));
#else
        /* 正常情况下只应输出 RMC/ZDA/TXT。看到 GGA/GSV 说明之前开过诊断，
         * 这里主动恢复量产句子组合。只改句子，不动波特率，
         * 所以不会影响"115200 已配置就直接开工"的快速路径。 */
        if (t.gga != 0 || t.gsv != 0) {
            ESP_LOGW(TAG, "检测到 GGA/GSV 残留，恢复量产句子组合");
            send_pcas(GPS_NMEA_SELECTION_PROD);
            vTaskDelay(pdMS_TO_TICKS(50));

            frame_tally_t v;
            if (listen_nmea(GPS_VERIFY_WINDOW_MS, 2, &v) == 0) {
                ESP_LOGE(TAG, "恢复句子组合后收不到 NMEA");
                return GPS_LINK_FAILED;
            }
            if (v.gga != 0 || v.gsv != 0) {
                ESP_LOGE(TAG, "恢复失败：GGA/GSV 仍在输出（$PCAS03 被拒）");
                return GPS_LINK_FAILED;
            }
            if (v.zda == 0 || v.rmc == 0) {
                ESP_LOGE(TAG, "恢复失败：ZDA/RMC 未同时出现");
                return GPS_LINK_FAILED;
            }
            ESP_LOGI(TAG, "已恢复量产句子组合（ZDA=%d RMC=%d GGA=0 GSV=0）",
                     v.zda, v.rmc);
        }
#endif
        return GPS_LINK_READY;
    }

    /* ---- 2) 退回出厂波特率 ----
     * 这里再收不到，就不是"配置丢了"，而是根本没接上。 */
    ESP_LOGI(TAG, "探测 %d bps ...", GPS_BAUD_FACTORY);
    if (gps_uart_set_baud(GPS_BAUD_FACTORY) != ESP_OK) {
        return GPS_LINK_FAILED;
    }
    if (listen_nmea(GPS_PROBE_WINDOW_MS, 2, &t) == 0) {
        ESP_LOGW(TAG, "%d bps 也收不到合法 NMEA：查供电、TX/RX 是否交叉、模块是否在输出",
                 GPS_BAUD_FACTORY);
        return GPS_LINK_FAILED;
    }
    ESP_LOGI(TAG, "%d bps 有数据（共 %d 帧）→ 出厂状态，开始配置",
             GPS_BAUD_FACTORY, t.total);

    /* ---- 3) 下发配置 ----
     * 顺序不能变：$PCAS01 一执行模块立刻切到 115200，
     * 之后再用 9600 发任何命令都会掉进空气。所以它必须最后一条。 */
    send_pcas("PCAS04,7");                           /* GPS+BDS+GLONASS */
    vTaskDelay(pdMS_TO_TICKS(20));
    send_pcas("PCAS02,1000");                        /* 更新率 1Hz */
    vTaskDelay(pdMS_TO_TICKS(20));
    send_pcas(GPS_NMEA_SELECTION);                   /* 量产只留 RMC/ZDA/TXT；诊断额外开 GGA/GSV */
    vTaskDelay(pdMS_TO_TICKS(50));
    send_pcas("PCAS01,5");                           /* 9600 → 115200 */
    vTaskDelay(pdMS_TO_TICKS(100));                  /* 等模块内部完成时钟切换 */

    /* ---- 4) 切到 115200 验收 ----
     * 只数帧数是不够的：如果 $PCAS03 的字段数不对，模块会拒收并继续按默认
     * 全开输出，帧数依然正常。所以必须看"句子组合"有没有真的变。
     * 期望：ZDA 与 RMC 都在，GGA 消失。 */
    ESP_LOGI(TAG, "配置已下发，切到 %d bps 验收 ...", GPS_BAUD_RUN);
    if (gps_uart_set_baud(GPS_BAUD_RUN) != ESP_OK) {
        return GPS_LINK_FAILED;
    }
    if (listen_nmea(GPS_VERIFY_WINDOW_MS, 3, &t) == 0) {
        ESP_LOGE(TAG, "配置后 %d bps 仍无数据：配置可能未生效", GPS_BAUD_RUN);
        return GPS_LINK_FAILED;
    }

    ESP_LOGI(TAG, "验收：%d 帧（ZDA=%d RMC=%d GGA=%d GSV=%d）",
             t.total, t.zda, t.rmc, t.gga, t.gsv);

    if (t.zda == 0 || t.rmc == 0) {
        ESP_LOGE(TAG, "验收失败：ZDA/RMC 未同时出现，时间源不可用");
        return GPS_LINK_FAILED;
    }
#if GPS_DIAG_SATELLITES
    if (t.gga == 0) {
        ESP_LOGE(TAG, "验收失败：诊断模式已开 GGA，但没收到；检查 TX 通路或 $PCAS03 字段");
        return GPS_LINK_FAILED;
    }
#else
    if (t.gga != 0 || t.gsv != 0) {
        ESP_LOGE(TAG, "验收失败：仍在输出 GGA/GSV，$PCAS03 被拒（字段数或校验和不对）");
        return GPS_LINK_FAILED;
    }
#endif

    if (configured_now != NULL) {
        *configured_now = true;
    }
    ESP_LOGI(TAG, "配置生效，链路就绪");
    return GPS_LINK_READY;
}
