/**
 * @file app_config.h
 * @brief 板级与协议常量。
 *
 * 这里集中放"改板子只需要改这一个文件"的东西：GPIO、波特率、窗口时长。
 * 刻意不用 Kconfig：本项目只有一个板型，多一层 menuconfig 只会让改引脚更绕。
 */
#pragma once

#include "driver/uart.h"   /* UART_NUM_1 */

/* ---------------- GPS 模块接线 ----------------
 * ESP32-C3 SuperMini 可用 IO：0~7、10、20、21。
 * 已被占用：
 *   GPIO18/19 —— 原生 USB（Type-C），绝对不能再分配给 UART
 *   GPIO8/9   —— strapping + 板载 LED / BOOT 键
 *   GPIO2     —— strapping
 * 默认取 4/5/3，接错只改这里。
 */
#define GPS_UART_PORT       UART_NUM_1
#define GPS_UART_TX_GPIO    4
#define GPS_UART_RX_GPIO    5
#define GPS_PPS_GPIO        3   /* 切片 B 才用 */

/* ---------------- 波特率 ----------------
 * 9600 是 DX-GP22 的出厂值，且只有它保存不持久：模块断电后配置随备份域一起丢。
 * 115200 是配置后的运行值。
 */
#define GPS_BAUD_FACTORY    9600
#define GPS_BAUD_RUN        115200

/* ---------------- 时间窗口 ----------------
 * 模块默认 1Hz 输出，一次突发要发 9 条句子（9600 下约 750ms）。
 * 所以探测窗口必须 > 1 个输出周期，否则会"刚好错过"而误判模块不在。
 * 1200ms = 1 个周期 + 200ms 余量。
 */
#define GPS_PROBE_WINDOW_MS     1200
#define GPS_VERIFY_WINDOW_MS    1500

/* 串口读缓冲：9600 下 1 秒最多约 1000 字节，2KB 留足余量 */
#define GPS_UART_RX_BUF     2048

/* ---------------- 日志开关 ----------------
 * 切片 C 起，USB 管道同时承担 19 字节二进制响应。ESP_LOG 文本一旦插进
 * 响应流，PC 端就必须丢弃并重同步，等于把日志延迟算进授时样本。
 *
 * 0 = 关闭所有 ESP_LOG（量产/精度验证）
 * 1 = 打开日志（只能配合 PC 端"容忍文本并重同步"的调试模式使用）
 *
 * 注意：这里关的是运行期日志级别；ROM/bootloader 的第一屏文本仍会出现，
 * 那时 PC 还没发请求，且 USB 任务只按魔数重同步，不受影响。
 */
#define APP_ENABLE_LOGS 0

/* ---------------- 诊断开关 ----------------
 * 1 = 链路就绪后临时打开 GGA + GSV，用于判断天线/窗口能不能收到星：
 *     GGA 提供 fix quality 与 numSv，GSV 提供每颗星的仰角/方位/SNR。
 * 0 = 量产配置，只保留 RMC/ZDA/TXT。
 * 注意：这会改写模块的句子配置；模块有备份域，断电不一定立刻恢复。
 * 验证完记得改回 0 并重新烧录/下发配置。
 */
#define GPS_DIAG_SATELLITES 0

/* $PCAS03 的字段顺序：nGGA,nGLL,nGSA,nGSV,nRMC,nVTG,nZDA,nTXT,nDHV,Res1..4,nGST
 * 实测 14 个字段能生效（原配置让 GGA 消失就是证据）。
 *
 * 量产：只留 RMC/ZDA/TXT，省带宽。
 * 诊断：额外打开 GGA（fix quality + 卫星数）和 GSV（每颗星 SNR），
 *       用来判断天线位置到底能不能接收到信号——没有定位时 RMC 只有 V，
 *       看不到"收到了几颗星、信号多强"。 */
#define GPS_NMEA_SELECTION_PROD "PCAS03,0,0,0,0,1,0,1,1,0,,,,,0"
#define GPS_NMEA_SELECTION_DIAG "PCAS03,1,0,0,1,1,0,1,1,0,,,,,0"

#if GPS_DIAG_SATELLITES
#define GPS_NMEA_SELECTION GPS_NMEA_SELECTION_DIAG
#else
#define GPS_NMEA_SELECTION GPS_NMEA_SELECTION_PROD
#endif
