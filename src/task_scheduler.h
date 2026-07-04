// task_scheduler.h — 全局秒级任务调度器
// 统一管理 1s 级的周期性任务，避免定时器散落各处
#ifndef TASK_SCHEDULER_H
#define TASK_SCHEDULER_H

#include "lvgl/lvgl.h"
#include <time.h>

// 初始化调度器（创建 1s 主定时器，应在 UI 和所有模块就绪后调用）
void scheduler_init(void);

// 在设置页 CfgMsgTextArea 追加消息（5s 后自动恢复为连接状态显示）
void cs_show_save_msg(const char *msg);

// 标记当前消息区域为"保存日志模式"，5s 后 scheduler 恢复连接状态显示
void cs_mark_expiry(void);

// 触发 MQTT 立即重连（重置倒计时，下一个 tick 执行）
void scheduler_trigger_mqtt_reconnect(void);

#endif
