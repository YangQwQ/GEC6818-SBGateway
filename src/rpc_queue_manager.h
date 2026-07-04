#ifndef RPC_QUEUE_MANAGER_H
#define RPC_QUEUE_MANAGER_H

#include <stdbool.h>
#include <pthread.h>
#include "lvgl/lvgl.h"

#define RPC_QUEUE_SIZE 10

// RPC队列消息结构 - 重命名避免冲突
typedef struct {
    int switch_id;
    bool state;
} rpc_queue_item_t;

// 全局变量声明（在rpc_queue_manager.c中定义）
extern rpc_queue_item_t rpc_queue[RPC_QUEUE_SIZE];
extern int queue_head;
extern int queue_tail;
extern pthread_mutex_t queue_mutex;
extern volatile bool is_rpc_updating;

// 队列函数
bool enqueue_rpc_message(int switch_id, bool state);
void process_rpc_queue(lv_timer_t *timer);
void update_switch_by_rpc(int switch_id, bool state);

// 开关同步事件处理函数
void switch_sync_event_handler(lv_event_t *e);
void reset_rpc_flag(lv_timer_t *timer);

// MQTT RPC消息处理
void mqtt_handle_rpc_message(const char *topic, const char *payload);

// 内部开关状态查询（供 device_registry 等模块使用）
bool rpc_get_switch_state(int switch_id);
int  rpc_get_all_switches_json(char *out, size_t out_size);

#endif // RPC_QUEUE_MANAGER_H