/**
 * @file usb_task.h
 * @brief 切片 C：USB 二进制请求/响应任务。
 *
 * 这个任务只做三件事：
 *   1. 从 USB-Serial-JTAG 读字节，流式匹配 4 字节请求；
 *   2. 命中后立刻取 T2，再取 T3；
 *   3. 立刻把 19 字节响应写回。
 *
 * 刻意不做日志、不做校验和、不解析请求内容——这些都可能在 USB 往返路径上
 * 引入额外抖动。日志由 app_main 统一关闭。
 */
#pragma once

#include "esp_err.h"

/**
 * @brief 启动 USB 任务。驱动已由控制台初始化时直接复用。
 *
 * @return ESP_OK 创建成功；内存不足等错误返回对应错误码。
 */
esp_err_t usb_task_start(void);
