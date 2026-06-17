// mqtt_manager.c - 集成RPC处理的简化版
#include "mqtt_manager.h"
#include "config_manager.h"
#include "rpc_queue_manager.h"  // 添加RPC队列头文件
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>
#include <errno.h>
#include <cjson/cJSON.h>  // 添加JSON解析

// Paho MQTT C库头文件
#include "MQTTClient.h"

// 内部状态结构
typedef struct {
    MQTTClient client;
    mqtt_state_t state;
    pthread_mutex_t mutex;
    volatile bool running;
    mqtt_config_t config;
    rpc_callback_t rpc_callback;
    mqtt_connection_callback_t connection_callback;
    int reconnect_attempts;
    pthread_t connect_thread;       // 后台连接线程
    volatile bool should_stop;      // 通知连接线程停止
} mqtt_context_t;

// 全局MQTT上下文
static mqtt_context_t g_mqtt_ctx = {0};

/*********************************** 配置加载 ***********************************/
static bool load_mqtt_config_from_manager(config_manager_t *config) {
    if (!config) {
        return false;
    }
    
    char buffer[256];

    // 服务器地址
    if (!config_read_string(config, "mqtt_server", buffer, sizeof(buffer))) {
        strcpy(g_mqtt_ctx.config.server, "localhost");
    } else {
        strncpy(g_mqtt_ctx.config.server, buffer, sizeof(g_mqtt_ctx.config.server) - 1);
    }

    // 端口
    int port = 0;
    if (!config_read_int(config, "mqtt_port", &port) || port <= 0) {
        g_mqtt_ctx.config.port = 1883;
    } else {
        g_mqtt_ctx.config.port = port;
    }

    // 客户端ID (网关ID)
    if (!config_read_string(config, "mqtt_gateway_id", buffer, sizeof(buffer))) {
        strcpy(g_mqtt_ctx.config.client_id, "GateWay1");
    } else {
        strncpy(g_mqtt_ctx.config.client_id, buffer, sizeof(g_mqtt_ctx.config.client_id) - 1);
    }

    // Token认证: 使用网关令牌作为MQTT用户名，密码留空
    if (!config_read_string(config, "mqtt_gateway_token", buffer, sizeof(buffer))) {
        g_mqtt_ctx.config.username[0] = '\0';
    } else {
        strncpy(g_mqtt_ctx.config.username, buffer, sizeof(g_mqtt_ctx.config.username) - 1);
    }
    g_mqtt_ctx.config.password[0] = '\0';

    // 主题设置
    if (!config_read_string(config, "mqtt_topic", buffer, sizeof(buffer))) {
        strcpy(g_mqtt_ctx.config.telemetry_topic, "v1/gateway/telemetry");
    } else {
        strncpy(g_mqtt_ctx.config.telemetry_topic, buffer, sizeof(g_mqtt_ctx.config.telemetry_topic) - 1);
    }
    strcpy(g_mqtt_ctx.config.attributes_topic, "v1/gateway/attributes");
    strcpy(g_mqtt_ctx.config.rpc_topic, "v1/gateway/rpc");

    printf("MQTT配置加载完成:\n");
    printf("  服务器: %s:%d\n", g_mqtt_ctx.config.server, g_mqtt_ctx.config.port);
    printf("  客户端ID: %s\n", g_mqtt_ctx.config.client_id);
    printf("  Token: %s\n", g_mqtt_ctx.config.username[0] ? "已设置" : "未设置");
    printf("  RPC主题: %s\n", g_mqtt_ctx.config.rpc_topic);
    
    return true;
}

/*********************************** MQTT回调函数 ***********************************/
static void connection_lost(void *context, char *cause) {
    printf("MQTT连接丢失: %s\n", cause ? cause : "未知原因");

    pthread_mutex_lock(&g_mqtt_ctx.mutex);
    g_mqtt_ctx.state = MQTT_STATE_DISCONNECTED;
    g_mqtt_ctx.reconnect_attempts = 0;
    pthread_mutex_unlock(&g_mqtt_ctx.mutex);

    // 不再从 Paho 内部线程直接调用 connection_callback，
    // 由主线程的 monitor_mqtt_connection 定时器检测状态变化后安全调用
}

static void send_rpc_response(int rpc_id, bool success, const char *message) {
    if (!mqtt_is_connected()) {
        return;
    }
    
    char response_topic[128];
    snprintf(response_topic, sizeof(response_topic), "v1/gateway/rpc/%d", rpc_id);
    
    char response_json[256];
    snprintf(response_json, sizeof(response_json), 
             "{\"success\": %s, \"message\": \"%s\"}", 
             success ? "true" : "false", message);
    
    MQTTClient_deliveryToken token;
    int rc = MQTTClient_publish(g_mqtt_ctx.client, response_topic, 
                                (int)strlen(response_json), response_json, 1, 0, &token);
    
    if (rc == MQTTCLIENT_SUCCESS) {
        printf("已发送RPC响应: rpc_id=%d, success=%d\n", rpc_id, success);
    }
}

static int message_arrived(void *context, char *topicName, int topicLen, MQTTClient_message *message) {
    printf("收到消息，主题: %s\n", topicName);
    printf("消息: %.*s\n", message->payloadlen, (char *)message->payload);
    
    if (strstr(topicName, "rpc") != NULL) {
        char *payload = (char *)message->payload;
        cJSON *root = NULL;
        cJSON *data = NULL;
        cJSON *params = NULL;
        cJSON *id_item = NULL;
        cJSON *state_item = NULL;
        cJSON *rpc_id_item = NULL;
        
        root = cJSON_Parse(payload);
        if (!root) {
            printf("JSON解析失败\n");
            goto cleanup;
        }

        // 获取RPC ID用于响应
        rpc_id_item = cJSON_GetObjectItem(root, "id");
        int rpc_id = -1;
        if (rpc_id_item && cJSON_IsNumber(rpc_id_item)) {
            rpc_id = rpc_id_item->valueint;
        }

        data = cJSON_GetObjectItem(root, "data");
        if (!data) {
            printf("未找到data字段\n");
            // 发送错误响应
            if (rpc_id > 0) {
                send_rpc_response(rpc_id, false, "No data field");
            }
            goto cleanup;
        }

        params = cJSON_GetObjectItem(data, "params");
        if (!params) {
            printf("未找到params字段\n");
            if (rpc_id > 0) {
                send_rpc_response(rpc_id, false, "No params field");
            }
            goto cleanup;
        }

        id_item = cJSON_GetObjectItem(params, "id");
        state_item = cJSON_GetObjectItem(params, "state");
        
        if (id_item && state_item) {
            int switch_id = id_item->valueint;
            bool state = cJSON_IsTrue(state_item);
            
            printf("解析成功: switch_id=%d, state=%d, rpc_id=%d\n", switch_id, state, rpc_id);
            
            // 发送成功响应
            if (rpc_id > 0) {
                send_rpc_response(rpc_id, true, "Command received");
            }
            
            // 使用安全的入队函数
            // extern void enqueue_rpc_message(int switch_id, bool state);
            enqueue_rpc_message(switch_id, state);
        } else {
            printf("缺少id或state字段\n");
            if (rpc_id > 0) {
                send_rpc_response(rpc_id, false, "Missing id or state field");
            }
        }
        
    cleanup:
        if (root) cJSON_Delete(root);
    }
    
    // 确保正确释放MQTT资源
    MQTTClient_freeMessage(&message);
    MQTTClient_free(topicName);
    return 1;
}

/*********************************** 核心MQTT函数 ***********************************/

// 后台连接线程 — 所有阻塞网络操作在此线程中执行，避免卡死 UI
static void* mqtt_connect_thread_func(void* arg) {
    (void)arg;

    // 构建MQTT服务器地址
    char server_uri[512];
    snprintf(server_uri, sizeof(server_uri), "tcp://%s:%d",
             g_mqtt_ctx.config.server, g_mqtt_ctx.config.port);

    printf("[MQTT线程] 开始连接: %s\n", server_uri);

    // 创建MQTT客户端
    MQTTClient_connectOptions conn_opts = MQTTClient_connectOptions_initializer;
    int rc;

    rc = MQTTClient_create(&g_mqtt_ctx.client, server_uri,
                          g_mqtt_ctx.config.client_id,
                          MQTTCLIENT_PERSISTENCE_NONE, NULL);
    if (rc != MQTTCLIENT_SUCCESS) {
        printf("[MQTT线程] 客户端创建失败: %d\n", rc);
        pthread_mutex_lock(&g_mqtt_ctx.mutex);
        g_mqtt_ctx.state = MQTT_STATE_ERROR;
        g_mqtt_ctx.running = false;
        pthread_mutex_unlock(&g_mqtt_ctx.mutex);
        goto exit_thread;
    }

    if (g_mqtt_ctx.should_stop) {
        MQTTClient_destroy(&g_mqtt_ctx.client);
        g_mqtt_ctx.client = NULL;
        goto exit_thread;
    }

    // 设置回调
    MQTTClient_setCallbacks(g_mqtt_ctx.client, NULL, connection_lost,
                           message_arrived, NULL);

    // 设置连接选项
    conn_opts.keepAliveInterval = 30;
    conn_opts.cleansession = 1;
    conn_opts.connectTimeout = 5;

    if (strlen(g_mqtt_ctx.config.username) > 0) {
        conn_opts.username = g_mqtt_ctx.config.username;
    }

    if (strlen(g_mqtt_ctx.config.password) > 0) {
        conn_opts.password = g_mqtt_ctx.config.password;
    }

    // 连接服务器 — 阻塞调用，但在后台线程中，不影响 UI
    rc = MQTTClient_connect(g_mqtt_ctx.client, &conn_opts);
    if (rc != MQTTCLIENT_SUCCESS) {
        printf("[MQTT线程] 连接失败: %d\n", rc);
        MQTTClient_destroy(&g_mqtt_ctx.client);
        g_mqtt_ctx.client = NULL;

        pthread_mutex_lock(&g_mqtt_ctx.mutex);
        g_mqtt_ctx.state = MQTT_STATE_ERROR;
        g_mqtt_ctx.running = false;
        pthread_mutex_unlock(&g_mqtt_ctx.mutex);
        goto exit_thread;
    }

    if (g_mqtt_ctx.should_stop) {
        MQTTClient_disconnect(g_mqtt_ctx.client, 1000);
        MQTTClient_destroy(&g_mqtt_ctx.client);
        g_mqtt_ctx.client = NULL;
        goto exit_thread;
    }

    // 订阅RPC主题
    rc = MQTTClient_subscribe(g_mqtt_ctx.client, g_mqtt_ctx.config.rpc_topic, 1);
    if (rc != MQTTCLIENT_SUCCESS) {
        printf("[MQTT线程] 订阅RPC主题失败: %d\n", rc);
    } else {
        printf("[MQTT线程] 已订阅RPC主题: %s\n", g_mqtt_ctx.config.rpc_topic);
    }

    pthread_mutex_lock(&g_mqtt_ctx.mutex);
    g_mqtt_ctx.state = MQTT_STATE_CONNECTED;
    g_mqtt_ctx.running = true;
    pthread_mutex_unlock(&g_mqtt_ctx.mutex);

    printf("[MQTT线程] 连接成功\n");

exit_thread:
    // 通知主线程连接线程已结束
    pthread_mutex_lock(&g_mqtt_ctx.mutex);
    g_mqtt_ctx.connect_thread = 0;
    pthread_mutex_unlock(&g_mqtt_ctx.mutex);
    return NULL;
}

bool mqtt_manager_init(void *config_manager) {
    // 初始化互斥锁
    if (pthread_mutex_init(&g_mqtt_ctx.mutex, NULL) != 0) {
        printf("MQTT互斥锁初始化失败\n");
        return false;
    }
    
    // 加载配置
    if (!load_mqtt_config_from_manager((config_manager_t *)config_manager)) {
        printf("MQTT配置加载失败\n");
        return false;
    }
    
    // 初始化状态
    g_mqtt_ctx.state = MQTT_STATE_DISCONNECTED;
    g_mqtt_ctx.running = false;
    g_mqtt_ctx.rpc_callback = NULL;
    g_mqtt_ctx.connection_callback = NULL;
    g_mqtt_ctx.reconnect_attempts = 0;
    g_mqtt_ctx.client = NULL;
    
    printf("MQTT管理器初始化完成\n");
    return true;
}

bool mqtt_start_connection(void) {
    pthread_mutex_lock(&g_mqtt_ctx.mutex);

    if (g_mqtt_ctx.running && g_mqtt_ctx.state == MQTT_STATE_CONNECTED) {
        printf("MQTT已连接\n");
        pthread_mutex_unlock(&g_mqtt_ctx.mutex);
        return true;
    }

    // 如果已有连接线程在运行，先等待它结束
    if (g_mqtt_ctx.connect_thread != 0) {
        pthread_t old_thread = g_mqtt_ctx.connect_thread;
        g_mqtt_ctx.connect_thread = 0;
        pthread_mutex_unlock(&g_mqtt_ctx.mutex);
        pthread_join(old_thread, NULL);
        pthread_mutex_lock(&g_mqtt_ctx.mutex);
    }

    g_mqtt_ctx.state = MQTT_STATE_CONNECTING;
    g_mqtt_ctx.should_stop = false;
    pthread_mutex_unlock(&g_mqtt_ctx.mutex);

    // 在后台线程中执行阻塞的网络连接，避免卡死 UI
    int ret = pthread_create(&g_mqtt_ctx.connect_thread, NULL,
                            mqtt_connect_thread_func, NULL);
    if (ret != 0) {
        printf("创建MQTT连接线程失败: %d\n", ret);
        pthread_mutex_lock(&g_mqtt_ctx.mutex);
        g_mqtt_ctx.state = MQTT_STATE_ERROR;
        g_mqtt_ctx.connect_thread = 0;
        pthread_mutex_unlock(&g_mqtt_ctx.mutex);
        return false;
    }

    // 线程不 detach，由 mqtt_stop_connection 负责 join 回收资源
    printf("MQTT连接线程已启动（后台）\n");
    return true;
}

bool mqtt_publish_switch_attribute(const char *device_name, bool state) {
    pthread_mutex_lock(&g_mqtt_ctx.mutex);
    MQTTClient client = g_mqtt_ctx.client;
    pthread_mutex_unlock(&g_mqtt_ctx.mutex);
    
    if (!client) {
        printf("MQTT客户端未连接\n");
        return false;
    }
    
    // 构建属性JSON
    char payload[512];
    snprintf(payload, sizeof(payload),
             "{\"%s\": {\"switch_state\": %s}}",
             device_name, state ? "true" : "false");
    
    printf("发布开关属性: %s\n", payload);
    
    MQTTClient_message pubmsg = MQTTClient_message_initializer;
    MQTTClient_deliveryToken token;
    
    pubmsg.payload = payload;
    pubmsg.payloadlen = (int)strlen(payload);
    pubmsg.qos = 1;
    pubmsg.retained = 0;
    
    int rc = MQTTClient_publishMessage(client, g_mqtt_ctx.config.attributes_topic, 
                                       &pubmsg, &token);
    if (rc != MQTTCLIENT_SUCCESS) {
        printf("发布属性失败: %d\n", rc);
        return false;
    }
    
    return true;
}

// 停止MQTT连接
void mqtt_stop_connection(void) {
    // 通知连接线程停止
    g_mqtt_ctx.should_stop = true;

    // 等待后台连接线程结束（如果正在运行）
    pthread_mutex_lock(&g_mqtt_ctx.mutex);
    pthread_t ct = g_mqtt_ctx.connect_thread;
    g_mqtt_ctx.connect_thread = 0;
    pthread_mutex_unlock(&g_mqtt_ctx.mutex);

    if (ct != 0) {
        pthread_join(ct, NULL);  // 等待连接线程结束（最多 connectTimeout 秒）
    }

    // 连接线程已结束，安全清理
    pthread_mutex_lock(&g_mqtt_ctx.mutex);

    if (g_mqtt_ctx.client) {
        MQTTClient_disconnect(g_mqtt_ctx.client, 1000);
        MQTTClient_destroy(&g_mqtt_ctx.client);
        g_mqtt_ctx.client = NULL;
    }

    g_mqtt_ctx.state = MQTT_STATE_DISCONNECTED;
    g_mqtt_ctx.running = false;

    pthread_mutex_unlock(&g_mqtt_ctx.mutex);
    printf("MQTT连接已停止\n");
}

// 强制终止连接（用于登出）
void mqtt_abort_connection(void) {
    // 通知连接线程停止
    g_mqtt_ctx.should_stop = true;

    // 等待后台连接线程结束（如果正在运行）
    pthread_mutex_lock(&g_mqtt_ctx.mutex);
    pthread_t ct = g_mqtt_ctx.connect_thread;
    g_mqtt_ctx.connect_thread = 0;
    pthread_mutex_unlock(&g_mqtt_ctx.mutex);

    if (ct != 0) {
        pthread_join(ct, NULL);
    }

    pthread_mutex_lock(&g_mqtt_ctx.mutex);

    if (g_mqtt_ctx.client) {
        MQTTClient_disconnect(g_mqtt_ctx.client, 100);
        MQTTClient_destroy(&g_mqtt_ctx.client);
        g_mqtt_ctx.client = NULL;
    }

    g_mqtt_ctx.state = MQTT_STATE_DISCONNECTED;
    g_mqtt_ctx.running = false;
    g_mqtt_ctx.reconnect_attempts = 0;

    pthread_mutex_unlock(&g_mqtt_ctx.mutex);
    printf("MQTT连接已强制终止\n");
}

// 获取MQTT连接状态
mqtt_state_t mqtt_get_connection_state(void) {
    pthread_mutex_lock(&g_mqtt_ctx.mutex);
    mqtt_state_t state = g_mqtt_ctx.state;
    pthread_mutex_unlock(&g_mqtt_ctx.mutex);
    return state;
}

// 检查MQTT是否已连接
bool mqtt_is_connected(void) {
    pthread_mutex_lock(&g_mqtt_ctx.mutex);
    bool connected = (g_mqtt_ctx.state == MQTT_STATE_CONNECTED);
    pthread_mutex_unlock(&g_mqtt_ctx.mutex);
    return connected;
}

// 设置RPC回调函数
void mqtt_set_rpc_callback(rpc_callback_t callback) {
    pthread_mutex_lock(&g_mqtt_ctx.mutex);
    g_mqtt_ctx.rpc_callback = callback;
    pthread_mutex_unlock(&g_mqtt_ctx.mutex);
}

// 设置连接状态回调
void mqtt_set_connection_callback(mqtt_connection_callback_t callback) {
    pthread_mutex_lock(&g_mqtt_ctx.mutex);
    g_mqtt_ctx.connection_callback = callback;
    pthread_mutex_unlock(&g_mqtt_ctx.mutex);
}

// 获取状态字符串
const char *mqtt_get_state_string(void) {
    switch (mqtt_get_connection_state()) {
        case MQTT_STATE_DISCONNECTED: return "断开连接";
        case MQTT_STATE_CONNECTING: return "连接中";
        case MQTT_STATE_CONNECTED: return "已连接";
        case MQTT_STATE_ERROR: return "错误";
        default: return "未知";
    }
}

// 清理MQTT资源
void mqtt_cleanup(void) {
    mqtt_stop_connection();
    pthread_mutex_destroy(&g_mqtt_ctx.mutex);
    printf("MQTT资源已清理\n");
}

// 从配置文件加载MQTT配置
bool mqtt_load_config_from_file(void) {
    // 此函数应在有全局config时调用
    // 这里简单返回true，实际实现应从配置文件重新加载
    return true;
}

// 强制重连
void mqtt_reconnect_now(void) {
    printf("强制MQTT重连\n");
    mqtt_stop_connection();
    // mqtt_stop_connection 已等待连接线程结束，无需额外 sleep
    mqtt_start_connection();
}