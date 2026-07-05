#ifndef UART_CONTROLLER_H
#define UART_CONTROLLER_H

#include <stdbool.h>

/**
 * @brief 初始化 UART 串口控制器
 *
 * 打开 USB 串口设备 (/dev/ttyUSB0)，配置 115200 8N1，
 * 创建后台接收线程和 LVGL 定时器消费队列。
 *
 * @return true 初始化成功，false 失败（设备不存在或无权限）
 */
bool uart_controller_init(void);

/**
 * @brief 反初始化 UART 串口控制器
 *
 * 停止接收线程，关闭串口，注销 LVGL 定时器。
 */
void uart_controller_deinit(void);

/**
 * @brief 检查 UART 连接状态
 *
 * @return true 最近 10 秒内收到过数据，false 超时未收到数据
 */
bool uart_controller_is_connected(void);

/**
 * @brief 获取当前活跃的 USB 串口设备路径
 *
 * @return 设备路径（如 "/dev/ttyUSB0"），未连接时返回空字符串 ""
 */
const char *uart_controller_get_device(void);

#endif /* UART_CONTROLLER_H */
