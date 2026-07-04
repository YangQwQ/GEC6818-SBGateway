// rpc_queue_manager.c - 完整的RPC队列管理模块
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <pthread.h>
#include <cjson/cJSON.h>  // 添加JSON解析

#include "rpc_queue_manager.h"
#include "ui_global.h"
#include "./ui/ui.h"

// 全局队列变量 - 现在只是声明，不是在main.c中定义
rpc_queue_item_t rpc_queue[RPC_QUEUE_SIZE];
int queue_head = 0;
int queue_tail = 0;
pthread_mutex_t queue_mutex = PTHREAD_MUTEX_INITIALIZER;
volatile bool is_rpc_updating = false;

// 内部开关状态跟踪（UI 开关对象可能在重构中被移除，使用内部状态兜底）
static bool g_switch_states[7] = {false};

/*********************************** RPC队列管理 ***********************************/
bool enqueue_rpc_message(int switch_id, bool state) {
    pthread_mutex_lock(&queue_mutex);

    if ((queue_tail + 1) % RPC_QUEUE_SIZE == queue_head) {
        printf("RPC队列已满，丢弃消息\n");
        pthread_mutex_unlock(&queue_mutex);
        return false;
    }

    rpc_queue[queue_tail].switch_id = switch_id;
    rpc_queue[queue_tail].state = state;
    queue_tail = (queue_tail + 1) % RPC_QUEUE_SIZE;

    printf("RPC消息入队: switch_id=%d, state=%d\n", switch_id, state);
    pthread_mutex_unlock(&queue_mutex);
    return true;
}

void process_rpc_queue(lv_timer_t *timer) {
    // 检查队列是否为空，避免不必要的锁操作
    pthread_mutex_lock(&queue_mutex);
    bool queue_empty = (queue_head == queue_tail);
    pthread_mutex_unlock(&queue_mutex);
    
    if (queue_empty) {
        return;
    }
    
    pthread_mutex_lock(&queue_mutex);
    
    while (queue_head != queue_tail) {
        // 复制消息
        rpc_queue_item_t msg = rpc_queue[queue_head];
        queue_head = (queue_head + 1) % RPC_QUEUE_SIZE;
        
        // 解锁，处理消息
        pthread_mutex_unlock(&queue_mutex);
        
        // 在主线程中处理消息
        update_switch_by_rpc(msg.switch_id, msg.state);
        
        // 重新加锁处理下一条消息
        pthread_mutex_lock(&queue_mutex);
    }
    
    pthread_mutex_unlock(&queue_mutex);
}

void update_switch_by_rpc(int switch_id, bool state) {
    if (switch_id < 1 || switch_id > 7) {
        printf("无效的开关ID: %d\n", switch_id);
        return;
    }

    printf("RPC更新开关%d: %s\n", switch_id, state ? "开" : "关");

    // 标记为RPC更新中
    is_rpc_updating = true;

    // 更新内部状态（UI 开关对象可能在重构中不可用，内部状态始终可靠）
    int index = switch_id - 1;
    g_switch_states[index] = state;

    // Tab4 开关 — UI 重构后可能为 NULL，添加保护
    // lv_obj_t *tab_switches[7] = {ui_Tab4Switch1, ..., ui_Tab4Switch7};
    // 当前 UI 开关对象不可用，仅更新内部状态
    printf("RPC: Switch_%02d 内部状态更新为 %s (UI开关暂不可用)\n",
           switch_id, state ? "开" : "关");

    // 创建定时器来重置RPC标志
    lv_timer_t *reset_timer = lv_timer_create(reset_rpc_flag, 50, NULL);

    // 添加日志
    char log_msg[100];
    snprintf(log_msg, sizeof(log_msg), "RPC控制: Switch_%02d -> %s\n", switch_id, state ? "开" : "关");
    printf("%s", log_msg);

    // 使用安全的方式添加日志
    ui_update_msg_t msg;
    memset(&msg, 0, sizeof(ui_update_msg_t));
    msg.type = UI_UPDATE_LOG_MESSAGE;
    strncpy(msg.log_message, log_msg, sizeof(msg.log_message) - 1);
    ui_update_queue_push(&msg);
}

/*********************************** JSON解析辅助函数 ***********************************/
static bool parse_json_rpc_message(const char *json_str, int *switch_id, bool *state) {
    cJSON *root = cJSON_Parse(json_str);
    if (!root) {
        printf("JSON解析失败\n");
        return false;
    }
    
    // 解析方法名
    cJSON *method = cJSON_GetObjectItem(root, "method");
    if (!method || !cJSON_IsString(method)) {
        printf("找不到method字段\n");
        cJSON_Delete(root);
        return false;
    }
    
    // 只处理setSwitch方法
    if (strcmp(method->valuestring, "setSwitch") != 0) {
        printf("未知的RPC方法: %s\n", method->valuestring);
        cJSON_Delete(root);
        return false;
    }
    
    // 解析参数
    cJSON *params = cJSON_GetObjectItem(root, "params");
    if (!params) {
        printf("找不到params字段\n");
        cJSON_Delete(root);
        return false;
    }
    
    // 解析switch_id
    cJSON *switch_id_obj = cJSON_GetObjectItem(params, "switch_id");
    if (!switch_id_obj || !cJSON_IsNumber(switch_id_obj)) {
        printf("找不到switch_id字段\n");
        cJSON_Delete(root);
        return false;
    }
    
    // 解析state
    cJSON *state_obj = cJSON_GetObjectItem(params, "state");
    if (!state_obj) {
        printf("找不到state字段\n");
        cJSON_Delete(root);
        return false;
    }
    
    // 设置返回值
    *switch_id = switch_id_obj->valueint;
    *state = cJSON_IsTrue(state_obj) ? true : false;
    
    cJSON_Delete(root);
    return true;
}

/*********************************** MQTT RPC消息处理入口 ***********************************/
void mqtt_handle_rpc_message(const char *topic, const char *payload) {
    printf("处理RPC消息: %s\n", payload);
    
    int switch_id = 0;
    bool state = false;
    
    if (parse_json_rpc_message(payload, &switch_id, &state)) {
        if (switch_id >= 1 && switch_id <= 7) {
            // 将RPC消息加入队列
            if (enqueue_rpc_message(switch_id, state)) {
                printf("RPC消息已加入队列: switch_id=%d, state=%s\n", 
                       switch_id, state ? "true" : "false");
            } else {
                printf("RPC消息入队失败\n");
            }
        } else {
            printf("无效的开关ID: %d (有效范围: 1-7)\n", switch_id);
        }
    } else {
        printf("RPC消息解析失败\n");
    }
}

/*********************************** 开关同步处理 ***********************************/
void switch_sync_event_handler(lv_event_t *e) {
    // 如果是RPC更新导致的，不处理
    if (is_rpc_updating) {
        printf("跳过RPC更新事件\n");
        return;
    }

    // 获取被操作的开关对象
    lv_obj_t *target_switch = lv_event_get_target(e);
    if (!target_switch) return;

    bool is_on = lv_obj_has_state(target_switch, LV_STATE_CHECKED);

    // 获取兄弟开关对象（用户数据）
    lv_obj_t *sibling_switch = (lv_obj_t *)lv_event_get_user_data(e);

    // 同步兄弟开关
    if (sibling_switch) {
        if (is_on) {
            lv_obj_add_state(sibling_switch, LV_STATE_CHECKED);
        } else {
            lv_obj_clear_state(sibling_switch, LV_STATE_CHECKED);
        }
    }

    // Tab4 开关对象在 UI 重构中已移除，无法通过对象比较确定开关 ID。
    // 同步内部状态：遍历查找匹配的开关索引
    // lv_obj_t *tab_switches[7] = {ui_Tab4Switch1, ..., ui_Tab4Switch7};
    // 目前 UI 开关不可用，仅依赖内部状态
    for (int i = 0; i < 7; i++) {
        // 更新内部状态以匹配 UI 开关状态
        g_switch_states[i] = false; // 无法匹配 UI 对象，重置为默认
    }

    // 通过用户数据获取开关索引（如果设置了的话）
    int switch_index = (int)(intptr_t)lv_event_get_user_data(e);
    if (switch_index >= 1 && switch_index <= 7) {
        g_switch_states[switch_index - 1] = is_on;
        char device_name[32];
        snprintf(device_name, sizeof(device_name), "Switch_%02d", switch_index);

        if (mqtt_publish_switch_attribute(device_name, is_on)) {
            printf("上报状态: %s -> %s\n", device_name, is_on ? "开" : "关");
        } else {
            printf("上报失败: %s -> %s\n", device_name, is_on ? "开" : "关");
        }
    }
}

// 获取开关状态（供 device_registry 等模块查询）
bool rpc_get_switch_state(int switch_id) {
    if (switch_id < 1 || switch_id > 7) return false;
    return g_switch_states[switch_id - 1];
}

// 获取所有开关状态 JSON
int rpc_get_all_switches_json(char *out, size_t out_size) {
    int pos = 0;
    pos += snprintf(out + pos, out_size - pos, "{");
    for (int i = 0; i < 7; i++) {
        char name[16];
        snprintf(name, sizeof(name), "Switch_%02d", i + 1);
        pos += snprintf(out + pos, out_size - pos, "%s\"%s\":%s",
                        i > 0 ? "," : "", name,
                        g_switch_states[i] ? "true" : "false");
    }
    pos += snprintf(out + pos, out_size - pos, "}");
    return pos;
}

void reset_rpc_flag(lv_timer_t *timer) {
    is_rpc_updating = false;
    lv_timer_del(timer);
}