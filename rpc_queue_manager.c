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

    // 获取对应开关对象
    int index = switch_id - 1;

    // Tab4中的开关
    lv_obj_t *tab_switches[7] = {ui_Tab4Switch1, ui_Tab4Switch2, ui_Tab4Switch3, ui_Tab4Switch4, 
                                 ui_Tab4Switch5, ui_Tab4Switch6, ui_Tab4Switch7};

    // 快速控制面板中的开关
    lv_obj_t *quick_switches[7] = {ui_comp_get_child(ui_QuickControlerPump, 2),     
                                   ui_comp_get_child(ui_QuickControlerFertilizer, 2), 
                                   ui_comp_get_child(ui_QuickControlerPesticide, 2), 
                                   ui_comp_get_child(ui_QuickControlerLight, 2),
                                   ui_comp_get_child(ui_QuickControlerCurlDoor, 2), 
                                   ui_comp_get_child(ui_QuickControlerDustDown, 2),   
                                   ui_comp_get_child(ui_QuickControlerCO2, 2)};

    // 更新开关状态
    if (state) {
        lv_obj_add_state(tab_switches[index], LV_STATE_CHECKED);
        lv_obj_add_state(quick_switches[index], LV_STATE_CHECKED);
    } else {
        lv_obj_clear_state(tab_switches[index], LV_STATE_CHECKED);
        lv_obj_clear_state(quick_switches[index], LV_STATE_CHECKED);
    }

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

    // 找出是哪个开关被操作了
    lv_obj_t *tab_switches[7] = {ui_Tab4Switch1, ui_Tab4Switch2, ui_Tab4Switch3, ui_Tab4Switch4, 
                                 ui_Tab4Switch5, ui_Tab4Switch6, ui_Tab4Switch7};

    lv_obj_t *quick_switches[7] = {ui_comp_get_child(ui_QuickControlerPump, 2),     
                                   ui_comp_get_child(ui_QuickControlerFertilizer, 2), 
                                   ui_comp_get_child(ui_QuickControlerPesticide, 2), 
                                   ui_comp_get_child(ui_QuickControlerLight, 2),
                                   ui_comp_get_child(ui_QuickControlerCurlDoor, 2), 
                                   ui_comp_get_child(ui_QuickControlerDustDown, 2),   
                                   ui_comp_get_child(ui_QuickControlerCO2, 2)};

    for (int i = 0; i < 7; i++) {
        if (target_switch == tab_switches[i] || target_switch == quick_switches[i]) {
            // 使用统一的Switch_XX格式
            char device_name[32];
            snprintf(device_name, sizeof(device_name), "Switch_%02d", i + 1);
            
            // 这里需要调用MQTT发布函数，但为了简化先注释
            if (mqtt_publish_switch_attribute(device_name, is_on)) {
                printf("上报状态: %s -> %s\n", device_name, is_on ? "开" : "关");
            } else {
                printf("上报失败: %s -> %s\n", device_name, is_on ? "开" : "关");
            }
            break;
        }
    }
}

void reset_rpc_flag(lv_timer_t *timer) {
    is_rpc_updating = false;
    lv_timer_del(timer);
}