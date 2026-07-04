// ui_queue_manager.h
#ifndef UI_QUEUE_MANAGER_H
#define UI_QUEUE_MANAGER_H

#include "ui_global.h"

// 初始化UI更新队列
void ui_update_queue_init(void);

// 向队列推送UI更新消息
bool ui_update_queue_push(ui_update_msg_t *msg);

// 从队列弹出UI更新消息
bool ui_update_queue_pop(ui_update_msg_t *msg);

// 处理队列中的所有UI更新消息
void ui_update_queue_process(void);

// 线程安全的设备数值设置
void safe_device_set_value(sensor_type_t deviceType, int32_t value1, int32_t value2, int32_t value3);

// 线程安全的日志添加
void safe_add_log(const char *format, ...);

#endif // UI_QUEUE_MANAGER_H