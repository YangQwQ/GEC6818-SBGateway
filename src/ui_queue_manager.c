// ui_queue_manager.c - UI更新队列管理器
#include "ui_global.h"
#include "./ui/ui.h"
#include "ai_agent.h"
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
// 通知主线程从本地 DB 刷新全部面板（后台线程安全调用）
// 通知主线程刷新图表（后台线程安全调用）
void safe_update_charts(void) {
    ui_update_msg_t msg;
    memset(&msg, 0, sizeof(ui_update_msg_t));
    msg.type = UI_UPDATE_CHART_DATA;
    if (!ui_update_queue_push(&msg)) {
        printf("无法将更新图表消息加入队列\n");
    }
}

void safe_refresh_panels(void) {
    ui_update_msg_t msg;
    memset(&msg, 0, sizeof(ui_update_msg_t));
    msg.type = UI_UPDATE_REFRESH_PANELS;
    if (!ui_update_queue_push(&msg)) {
        printf("无法将刷新面板消息加入队列\n");
    }
}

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

    // 终端即时输出（线程安全）
    printf("%s", msg.log_message);

    if (!ui_update_queue_push(&msg)) {
        printf("无法将日志消息加入队列: %s\n", msg.log_message);
    }
}

// "新建对话" 按钮回调 — 重置对话历史并重新开始
static void on_new_conversation_click(lv_event_t *e)
{
    lv_event_code_t code = lv_event_get_code(e);
    if (code != LV_EVENT_CLICKED) return;
    if (ai_agent_is_busy()) return;

    ai_agent_reset();
    if (ui_AgentChatContainer) {
        lv_obj_clean(ui_AgentChatContainer);
    }
    // lv_obj_clean 会删除 ui_ChatBubble，需要重新创建
    ui_ChatBubble = lv_label_create(ui_AgentChatContainer);
    lv_obj_set_width(ui_ChatBubble, lv_pct(100));
    lv_obj_set_height(ui_ChatBubble, LV_SIZE_CONTENT);
    lv_obj_set_align(ui_ChatBubble, LV_ALIGN_CENTER);
    lv_label_set_text(ui_ChatBubble, "请在下方选择合适的操作");
    if (font) lv_obj_set_style_text_font(ui_ChatBubble, font, 0);
    ai_agent_start_initial();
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
                update_all_charts();
                break;

            case UI_UPDATE_AGENT_RESPONSE: {
                // 隐藏初始提示气泡
                if (ui_ChatBubble && !lv_obj_has_flag(ui_ChatBubble, LV_OBJ_FLAG_HIDDEN)) {
                    lv_obj_add_flag(ui_ChatBubble, LV_OBJ_FLAG_HIDDEN);
                }

                // 创建新的 AI 回复气泡
                if (ui_AgentChatContainer) {
                    lv_obj_t *ai_label = lv_label_create(ui_AgentChatContainer);
                    lv_label_set_text(ai_label, msg.agent_response);
					lv_obj_set_width(ai_label, lv_pct(100));
                    lv_obj_set_style_bg_color(ai_label, lv_color_hex(0x2A4A5C), 0);
                    lv_obj_set_style_text_color(ai_label, lv_color_hex(0xFFFFFF), 0);
                    if (font) lv_obj_set_style_text_font(ai_label, font, 0);
                    lv_obj_set_style_bg_opa(ai_label, LV_OPA_COVER, 0);
                    lv_obj_set_style_pad_all(ai_label, 10, 0);
                    lv_obj_set_style_radius(ai_label, 8, 0);
                    lv_obj_scroll_to_view(ai_label, LV_ANIM_ON);
                }

                // 动态更新选项按钮
                if (ui_AgentCtrlBtns) {
                    // 清除旧按钮
                    lv_obj_clean(ui_AgentCtrlBtns);

                    lv_obj_t *opt_btns[AI_MAX_OPTIONS] = {0};
                    int count = msg.agent_option_count;
                    if (count > AI_MAX_OPTIONS) count = AI_MAX_OPTIONS;

                    for (int i = 0; i < count; i++) {
                        if (strlen(msg.agent_options[i]) == 0) continue;

                        lv_obj_t *btn = lv_button_create(ui_AgentCtrlBtns);
                        lv_obj_set_height(btn, 40);
                        lv_obj_set_width(btn, LV_SIZE_CONTENT);
                        lv_obj_set_style_pad_hor(btn, 12, 0);
                        lv_obj_add_flag(btn, LV_OBJ_FLAG_SCROLL_ON_FOCUS);
                        lv_obj_remove_flag(btn, LV_OBJ_FLAG_SCROLLABLE);
                        lv_obj_set_style_bg_color(btn, lv_color_hex(0x3256DC), 0);
                        lv_obj_set_style_bg_opa(btn, LV_OPA_COVER, 0);

                        lv_obj_t *label = lv_label_create(btn);
                        lv_obj_set_width(label, LV_SIZE_CONTENT);
                        lv_obj_set_height(label, LV_SIZE_CONTENT);
                        lv_obj_set_align(label, LV_ALIGN_CENTER);
                        lv_label_set_text(label, msg.agent_options[i]);
                        if (font) lv_obj_set_style_text_font(label, font, 0);

                        lv_obj_add_event_cb(btn, ui_event_AgentCtrlOptBtn,
                                           LV_EVENT_ALL, (void *)(intptr_t)i);
                        opt_btns[i] = btn;
                    }

                    // 确保容器可滚动
                    if (count > 3) {
                        lv_obj_set_flex_flow(ui_AgentCtrlBtns, LV_FLEX_FLOW_ROW);
                    }

                    // 始终追加一个"新建对话"按钮（无论 AI 给什么选项都能重启对话）
                    {
                        lv_obj_t *btn = lv_button_create(ui_AgentCtrlBtns);
                        lv_obj_set_height(btn, 36);
                        lv_obj_set_width(btn, LV_SIZE_CONTENT);
                        lv_obj_set_style_pad_hor(btn, 12, 0);
                        lv_obj_add_flag(btn, LV_OBJ_FLAG_SCROLL_ON_FOCUS);
                        lv_obj_remove_flag(btn, LV_OBJ_FLAG_SCROLLABLE);
                        lv_obj_set_style_bg_color(btn, lv_color_hex(0x4A6A5C), 0);
                        lv_obj_set_style_bg_opa(btn, LV_OPA_COVER, 0);

                        lv_obj_t *label = lv_label_create(btn);
                        lv_obj_set_width(label, LV_SIZE_CONTENT);
                        lv_obj_set_height(label, LV_SIZE_CONTENT);
                        lv_obj_set_align(label, LV_ALIGN_CENTER);
                        lv_label_set_text(label, "+ 新对话");
                        if (font) lv_obj_set_style_text_font(label, font, 0);

                        lv_obj_add_event_cb(btn, on_new_conversation_click, LV_EVENT_ALL, NULL);
                    }
                }
                break;
            }

            case UI_UPDATE_CAMERA_STATUS:
                break;

            case UI_UPDATE_REFRESH_PANELS:
                // 从本地 DB 读取最新数据统一刷新全部传感器面板
                device_refresh_panels_from_db();
                break;

            default:
                printf("未知的UI更新消息类型: %d\n", msg.type);
                break;
        }
    }
}