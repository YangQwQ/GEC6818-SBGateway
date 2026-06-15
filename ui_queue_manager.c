// ui_queue_manager.c - UI更新队列管理器
#include "ui_global.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdarg.h>

// 全局UI更新队列
ui_update_queue_t g_ui_update_queue;

// 初始化UI更新队列
void ui_update_queue_init(void) {
    memset(&g_ui_update_queue, 0, sizeof(ui_update_queue_t));
    pthread_mutex_init(&g_ui_update_queue.mutex, NULL);
    g_ui_update_queue.head = 0;
    g_ui_update_queue.tail = 0;
    g_ui_update_queue.count = 0;
}

// 向队列推送UI更新消息
bool ui_update_queue_push(ui_update_msg_t *msg) {
    if (!msg) return false;
    
    pthread_mutex_lock(&g_ui_update_queue.mutex);
    
    if (g_ui_update_queue.count >= MAX_UI_UPDATES) {
        printf("UI更新队列已满\n");
        pthread_mutex_unlock(&g_ui_update_queue.mutex);
        return false;
    }
    
    // 复制消息
    memcpy(&g_ui_update_queue.messages[g_ui_update_queue.tail], msg, sizeof(ui_update_msg_t));
    
    // 更新队列指针
    g_ui_update_queue.tail = (g_ui_update_queue.tail + 1) % MAX_UI_UPDATES;
    g_ui_update_queue.count++;
    
    pthread_mutex_unlock(&g_ui_update_queue.mutex);
    return true;
}

// 从队列弹出UI更新消息
bool ui_update_queue_pop(ui_update_msg_t *msg) {
    if (!msg) return false;
    
    pthread_mutex_lock(&g_ui_update_queue.mutex);
    
    if (g_ui_update_queue.count <= 0) {
        pthread_mutex_unlock(&g_ui_update_queue.mutex);
        return false;
    }
    
    // 复制消息
    memcpy(msg, &g_ui_update_queue.messages[g_ui_update_queue.head], sizeof(ui_update_msg_t));
    
    // 更新队列指针
    g_ui_update_queue.head = (g_ui_update_queue.head + 1) % MAX_UI_UPDATES;
    g_ui_update_queue.count--;
    
    pthread_mutex_unlock(&g_ui_update_queue.mutex);
    return true;
}

// 线程安全的设备数值设置
void safe_device_set_value(sensor_type_t deviceType, int32_t value1, int32_t value2, int32_t value3) {
    ui_update_msg_t msg;
    memset(&msg, 0, sizeof(ui_update_msg_t));
    
    msg.type = UI_UPDATE_SENSOR_DATA;
    msg.sensor_type = deviceType;
    msg.value1 = value1;
    msg.value2 = value2;
    msg.value3 = value3;
    
    if (!ui_update_queue_push(&msg)) {
        printf("无法将设备更新消息加入队列\n");
    }
}

// 线程安全的日志添加
void safe_add_log(const char *format, ...) {
    ui_update_msg_t msg;
    memset(&msg, 0, sizeof(ui_update_msg_t));
    
    msg.type = UI_UPDATE_LOG_MESSAGE;
    
    va_list args;
    va_start(args, format);
    vsnprintf(msg.log_message, sizeof(msg.log_message), format, args);
    va_end(args);
    
    if (!ui_update_queue_push(&msg)) {
        printf("无法将日志消息加入队列: %s\n", msg.log_message);
    }
}

// 处理队列中的所有UI更新消息
void ui_update_queue_process(void) {
    ui_update_msg_t msg;
    
    // 处理所有待处理的消息
    while (ui_update_queue_pop(&msg)) {
        switch (msg.type) {
            case UI_UPDATE_SENSOR_DATA:
                // 在主线程中安全地更新设备数值
                device_set_value(msg.sensor_type, msg.value1, msg.value2, msg.value3);
                break;
                
            case UI_UPDATE_LOG_MESSAGE:
                // 在主线程中安全地添加日志
                if (ui_LogDisplayer) {
                    lv_textarea_set_cursor_pos(ui_LogDisplayer, LV_TEXTAREA_CURSOR_LAST);
                    lv_textarea_add_text(ui_LogDisplayer, msg.log_message);
                }
                break;
                
            case UI_UPDATE_CHART_DATA:
                // 如果需要更新图表，在这里处理
                break;
                
            default:
                printf("未知的UI更新消息类型: %d\n", msg.type);
                break;
        }
    }
}