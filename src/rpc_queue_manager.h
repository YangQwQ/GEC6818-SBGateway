#ifndef RPC_QUEUE_MANAGER_H
#define RPC_QUEUE_MANAGER_H

#include <stdbool.h>
#include <pthread.h>
#include "lvgl/lvgl.h"
#include "ui_global.h"

// 前置声明（避免循环依赖）
typedef struct config_manager_t config_manager_t;

#define RPC_QUEUE_SIZE 10

// RPC队列消息结构
typedef struct {
    char switch_key[SWITCH_KEY_LEN];  // 开关属性键名，如 "motor_power"
    bool state;
} rpc_queue_item_t;

// 全局变量声明（在rpc_queue_manager.c中定义）
extern rpc_queue_item_t rpc_queue[RPC_QUEUE_SIZE];
extern int queue_head;
extern int queue_tail;
extern pthread_mutex_t queue_mutex;
extern volatile bool is_rpc_updating;

// 辅助函数：键名 ↔ 索引转换
int  switch_key_to_index(const char *key);
const char* switch_index_to_key(int index);

// 队列函数
bool enqueue_rpc_message(const char *switch_key, bool state);
void process_rpc_queue(lv_timer_t *timer);
void update_switch_by_rpc(const char *switch_key, bool state);

// 开关同步事件处理函数
void switch_sync_event_handler(lv_event_t *e);
void reset_rpc_flag(lv_timer_t *timer);

// MQTT RPC消息处理
void mqtt_handle_rpc_message(const char *topic, const char *payload);

// 内部开关状态查询与设置（供 device_registry / device_manager 等模块使用）
bool rpc_get_switch_state_by_key(const char *key);
bool rpc_get_switch_state_by_index(int index);
void rpc_set_switch_state(int index, bool state);
bool rpc_is_sensor_powered_on(sensor_type_t type);
void rpc_save_switch_states(config_manager_t *cfg);
void rpc_load_switch_states(config_manager_t *cfg);
void rpc_save_switches_if_dirty(config_manager_t *cfg);
int  rpc_get_all_switches_json(char *out, size_t out_size);

#endif // RPC_QUEUE_MANAGER_H