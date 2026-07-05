// rpc_queue_manager.c - 完整的RPC队列管理模块
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <pthread.h>
#include "config_manager.h"

// config 全局指针（main.c 中定义，初始化后非空）
extern config_manager_t *config;
#include <cjson/cJSON.h>

#include "rpc_queue_manager.h"
#include "ui_global.h"
#include "./ui/ui.h"

// ─── 开关定义表（全局）───
const switch_def_t g_switch_defs[SWITCH_COUNT] = {
    {"motor_power",            "电机电源"},
    {"camera_power",           "摄像头电源"},
    {"temp_sensor_power",      "温度传感器"},
    {"humidity_sensor_power",  "湿度传感器"},
    {"light_sensor_power",     "光照传感器"},
    {"do_sensor_power",        "溶解氧传感器"},
    {"ph_sensor_power",        "PH传感器"},
    {"turbidity_sensor_power", "浊度传感器"},
};

// ─── 辅助函数：键名 ↔ 索引转换 ───
int switch_key_to_index(const char *key) {
    if (!key) return -1;
    for (int i = 0; i < SWITCH_COUNT; i++) {
        if (strcmp(g_switch_defs[i].key, key) == 0) return i;
    }
    return -1;
}

const char* switch_index_to_key(int index) {
    if (index < 0 || index >= SWITCH_COUNT) return NULL;
    return g_switch_defs[index].key;
}

// ─── 全局队列变量 ───
rpc_queue_item_t rpc_queue[RPC_QUEUE_SIZE];
int queue_head = 0;
int queue_tail = 0;
pthread_mutex_t queue_mutex = PTHREAD_MUTEX_INITIALIZER;
volatile bool is_rpc_updating = false;

// 内部开关状态跟踪（8 个虚拟开关）
static bool g_switch_states[SWITCH_COUNT] = {false};
static bool g_switch_dirty = false;       // 状态变更标记（延迟写入 DB）

/*********************************** RPC队列管理 ***********************************/
bool enqueue_rpc_message(const char *switch_key, bool state) {
    if (!switch_key || switch_key_to_index(switch_key) < 0) {
        printf("RPC: 无效的开关键名: %s\n", switch_key ? switch_key : "(null)");
        return false;
    }

    pthread_mutex_lock(&queue_mutex);

    if ((queue_tail + 1) % RPC_QUEUE_SIZE == queue_head) {
        printf("RPC队列已满，丢弃消息\n");
        pthread_mutex_unlock(&queue_mutex);
        return false;
    }

    strncpy(rpc_queue[queue_tail].switch_key, switch_key, SWITCH_KEY_LEN - 1);
    rpc_queue[queue_tail].switch_key[SWITCH_KEY_LEN - 1] = '\0';
    rpc_queue[queue_tail].state = state;
    queue_tail = (queue_tail + 1) % RPC_QUEUE_SIZE;

    printf("RPC消息入队: key=%s, state=%d\n", switch_key, state);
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
        update_switch_by_rpc(msg.switch_key, msg.state);
        
        // 重新加锁处理下一条消息
        pthread_mutex_lock(&queue_mutex);
    }
    
    pthread_mutex_unlock(&queue_mutex);
}

void update_switch_by_rpc(const char *switch_key, bool state) {
    int index = switch_key_to_index(switch_key);
    if (index < 0) {
        printf("无效的开关键名: %s\n", switch_key ? switch_key : "(null)");
        return;
    }

    printf("RPC更新开关 %s: %s\n", switch_key, state ? "开" : "关");

    // 标记为RPC更新中
    is_rpc_updating = true;

    // 更新内部状态
    g_switch_states[index] = state;
    g_switch_dirty = true;  // RPC 变更也标记脏，延迟写入

    // 同步更新 UI 开关组件（避免 RPC 触发 LV_EVENT_VALUE_CHANGED 后重复发布）
    lv_obj_t *ui_sw = NULL;
    switch (index) {
        case 0: ui_sw = ui_MotorPowerSwitch; break;
        case 2: ui_sw = ui_TempSensorSwitch; break;
        case 3: ui_sw = ui_HumiSensorSwitch; break;
        case 4: ui_sw = ui_LightSensorSwitch; break;
        case 5: ui_sw = ui_OxygenSensorSwitch; break;
        case 6: ui_sw = ui_PHSensorSwitch; break;
        case 7: ui_sw = ui_TurbiditySensorSwitch; break;
        default: break;  // 摄像头电源(index=1)是按钮，跳过
    }
    if (ui_sw) {
        if (state) {
            lv_obj_add_state(ui_sw, LV_STATE_CHECKED);
        } else {
            lv_obj_clear_state(ui_sw, LV_STATE_CHECKED);
        }
    }

    // 创建定时器来重置RPC标志
    lv_timer_t *reset_timer = lv_timer_create(reset_rpc_flag, 50, NULL);

    // 添加日志
    char log_msg[128];
    snprintf(log_msg, sizeof(log_msg), "RPC控制: %s -> %s\n",
             g_switch_defs[index].name, state ? "开" : "关");
    printf("%s", log_msg);

    // 使用安全的方式添加日志
    ui_update_msg_t msg;
    memset(&msg, 0, sizeof(ui_update_msg_t));
    msg.type = UI_UPDATE_LOG_MESSAGE;
    strncpy(msg.log_message, log_msg, sizeof(msg.log_message) - 1);
    ui_update_queue_push(&msg);
}

/*********************************** JSON解析辅助函数 ***********************************/
static bool parse_json_rpc_message(const char *json_str, char *switch_key_out, size_t key_size, bool *state) {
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

    // 只处理 setSwitch 方法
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

    // params 可能是 JSON 字符串（ThingsBoard 双重编码），需要二次解析
    cJSON *parsed_params = NULL;
    if (cJSON_IsString(params)) {
        parsed_params = cJSON_Parse(params->valuestring);
        if (parsed_params) {
            params = parsed_params;
        } else {
            printf("params字符串解析失败\n");
            cJSON_Delete(root);
            return false;
        }
    }

    // 解析 switch（字符串键名，如 "motor_power"）
    cJSON *switch_obj = cJSON_GetObjectItem(params, "switch");
    if (!switch_obj || !cJSON_IsString(switch_obj)) {
        printf("找不到switch字段\n");
        cJSON_Delete(root);
        return false;
    }

    // 解析 value（布尔状态）
    cJSON *value_obj = cJSON_GetObjectItem(params, "value");
    if (!value_obj) {
        printf("找不到value字段\n");
        cJSON_Delete(root);
        return false;
    }

    // 设置返回值
    strncpy(switch_key_out, switch_obj->valuestring, key_size - 1);
    switch_key_out[key_size - 1] = '\0';
    *state = cJSON_IsTrue(value_obj) ? true : false;

    if (parsed_params) cJSON_Delete(parsed_params);
    cJSON_Delete(root);
    return true;
}

/*********************************** MQTT RPC消息处理入口 ***********************************/
void mqtt_handle_rpc_message(const char *topic, const char *payload) {
    printf("处理RPC消息: %s\n", payload);

    char switch_key[SWITCH_KEY_LEN] = {0};
    bool state = false;

    if (parse_json_rpc_message(payload, switch_key, sizeof(switch_key), &state)) {
        if (switch_key_to_index(switch_key) >= 0) {
            if (enqueue_rpc_message(switch_key, state)) {
                printf("RPC消息已加入队列: key=%s, state=%s\n",
                       switch_key, state ? "true" : "false");
            } else {
                printf("RPC消息入队失败\n");
            }
        } else {
            printf("无效的开关键名: %s\n", switch_key);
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

    // UI 开关对象在重构中已移除，当前仅依赖内部状态数组。
    // 此函数保留用于将来 UI 开关恢复时的同步逻辑。
}

// 按键名查询开关状态
bool rpc_get_switch_state_by_key(const char *key) {
    int index = switch_key_to_index(key);
    if (index < 0) return false;
    return g_switch_states[index];
}

// 按索引查询开关状态
bool rpc_get_switch_state_by_index(int index) {
    if (index < 0 || index >= SWITCH_COUNT) return false;
    return g_switch_states[index];
}

// 直接设置开关状态（本地 UI 触发，不含 RPC 标记）
void rpc_set_switch_state(int index, bool state) {
    if (index < 0 || index >= SWITCH_COUNT) return;
    g_switch_states[index] = state;
    g_switch_dirty = true;  // 标记脏，由 scheduler 延迟写入
    printf("本地切换开关 %s: %s\n", g_switch_defs[index].name, state ? "开" : "关");
}

// 延迟保存：仅在脏标志为真时写入 DB（由 task_scheduler 每秒调用）
void rpc_save_switches_if_dirty(config_manager_t *cfg) {
    if (!g_switch_dirty || !cfg) return;
    rpc_save_switch_states(cfg);
    g_switch_dirty = false;
}

// 查询传感器电源是否开启（用于设备列表状态显示）
bool rpc_is_sensor_powered_on(sensor_type_t type) {
    switch (type) {
        case SENSOR_TEMPERATURE:      return rpc_get_switch_state_by_key("temp_sensor_power");
        case SENSOR_HUMIDITY:         return rpc_get_switch_state_by_key("humidity_sensor_power");
        case SENSOR_LIGHT:            return rpc_get_switch_state_by_key("light_sensor_power");
        case SENSOR_DISSOLVED_OXYGEN: return rpc_get_switch_state_by_key("do_sensor_power");
        case SENSOR_PH:               return rpc_get_switch_state_by_key("ph_sensor_power");
        case SENSOR_TURBIDITY:        return rpc_get_switch_state_by_key("turbidity_sensor_power");
        default: return true;  // 非传感器类型（None/电机/摄像头），默认视为开启
    }
}

// ─── 开关状态本地持久化 ───

void rpc_save_switch_states(config_manager_t *cfg) {
    if (!cfg) return;
    for (int i = 0; i < SWITCH_COUNT; i++) {
        char key[64];
        snprintf(key, sizeof(key), "sw_%s", g_switch_defs[i].key);
        config_write_bool(cfg, key, g_switch_states[i]);
    }
    config_save(cfg);
    printf("开关状态已保存到本地\n");
}

void rpc_load_switch_states(config_manager_t *cfg) {
    if (!cfg) return;
    for (int i = 0; i < SWITCH_COUNT; i++) {
        char key[64];
        snprintf(key, sizeof(key), "sw_%s", g_switch_defs[i].key);
        bool val = false;
        if (config_read_bool(cfg, key, &val)) {
            g_switch_states[i] = val;
            printf("加载开关 %s: %s\n", g_switch_defs[i].name, val ? "开" : "关");
        }
    }
}

// 获取所有开关状态 JSON（使用新命名）
int rpc_get_all_switches_json(char *out, size_t out_size) {
    int pos = 0;
    pos += snprintf(out + pos, out_size - pos, "{");
    for (int i = 0; i < SWITCH_COUNT; i++) {
        pos += snprintf(out + pos, out_size - pos, "%s\"%s\":%s",
                        i > 0 ? "," : "",
                        g_switch_defs[i].key,
                        g_switch_states[i] ? "true" : "false");
    }
    pos += snprintf(out + pos, out_size - pos, "}");
    return pos;
}

void reset_rpc_flag(lv_timer_t *timer) {
    is_rpc_updating = false;
    lv_timer_del(timer);
}