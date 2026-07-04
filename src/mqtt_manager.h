// mqtt_manager.h - 添加RPC完整功能
#ifndef MQTT_MANAGER_H
#define MQTT_MANAGER_H

#include <stdbool.h>
#include <pthread.h>
#include "ui_global.h"

// MQTT连接状态
typedef enum {
    MQTT_STATE_DISCONNECTED,
    MQTT_STATE_CONNECTING,
    MQTT_STATE_CONNECTED,
    MQTT_STATE_ERROR
} mqtt_state_t;

// MQTT配置结构
typedef struct {
    char server[256];
    int port;
    char client_id[64];
    char username[128];
    char password[128];
    char telemetry_topic[256];
    char attributes_topic[256];
    char rpc_topic[256];
} mqtt_config_t;

// RPC消息结构
typedef struct {
    char switch_key[32];  // 开关属性键名，如 "motor_power"
    bool state;           // 开关状态
    int rpc_id;           // RPC消息ID
    char method[64];      // RPC方法名
} rpc_message_t;

// RPC回调函数类型
typedef void (*rpc_callback_t)(rpc_message_t *msg);

// 连接状态回调
typedef void (*mqtt_connection_callback_t)(bool connected);

// 初始化MQTT管理器
bool mqtt_manager_init(void *config_manager);

// 启动MQTT连接
bool mqtt_start_connection(void);

// 停止MQTT连接
void mqtt_stop_connection(void);

// 强制终止连接（用于登出）
void mqtt_abort_connection(void);

// 获取MQTT连接状态
mqtt_state_t mqtt_get_connection_state(void);

// 检查MQTT是否已连接
bool mqtt_is_connected(void);

// 一次性发布所有开关状态为网关自身属性（扁平格式: {"key1":bool, "key2":bool, ...}）
bool mqtt_publish_all_switches(void);

// 设置RPC回调函数
void mqtt_set_rpc_callback(rpc_callback_t callback);

// 设置连接状态回调
void mqtt_set_connection_callback(mqtt_connection_callback_t callback);

// 获取状态字符串
const char *mqtt_get_state_string(void);

// 清理MQTT资源
void mqtt_cleanup(void);

// 从配置文件加载MQTT配置
bool mqtt_load_config_from_file(void);

// 强制重连
void mqtt_reconnect_now(void);

// RPC消息处理函数
void mqtt_handle_rpc_message(const char *topic, const char *payload);

// 发布单个传感器遥测数据到 v1/devices/me/telemetry
bool mqtt_publish_sensor_telemetry(sensor_type_t type, float value);

#endif // MQTT_MANAGER_H