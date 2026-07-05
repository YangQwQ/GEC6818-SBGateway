// mqtt_manager.c - 集成RPC处理的简化版
#include "mqtt_manager.h"
#include "config_manager.h"
#include "rpc_queue_manager.h"  // 添加RPC队列头文件
#include "ui_global.h"          // safe_add_log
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
    volatile bool conn_lost;        // Paho 内部已判定断线，跳过 disconnect
    volatile bool stopping;         // 用户主动停止中，避免 connection_lost 重复处理
    // 异步 publish 队列
    pthread_mutex_t publish_mutex;
    pthread_cond_t  publish_cond;
    struct mqtt_publish_task_t *publish_head;
    struct mqtt_publish_task_t *publish_tail;
    pthread_t publish_thread;
    volatile bool publish_running;
} mqtt_context_t;

// 发布任务链表节点
typedef struct mqtt_publish_task_t {
    char *topic;
    char *payload;
    int payloadlen;
    int qos;
    int retained;
    struct mqtt_publish_task_t *next;
} mqtt_publish_task_t;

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

    // 客户端ID — 附加 PID 确保唯一性（避免与 Python 模拟器等程序冲突）
    if (!config_read_string(config, "mqtt_client_id", buffer, sizeof(buffer)) || buffer[0] == '\0') {
        snprintf(g_mqtt_ctx.config.client_id, sizeof(g_mqtt_ctx.config.client_id),
                 "GW_%d", (int)getpid());
    } else {
        snprintf(g_mqtt_ctx.config.client_id, sizeof(g_mqtt_ctx.config.client_id),
                 "%s_%d", buffer, (int)getpid());
    }

    // Token认证: 使用网关令牌作为MQTT用户名，密码留空
    if (!config_read_string(config, "mqtt_gateway_token", buffer, sizeof(buffer))) {
        g_mqtt_ctx.config.username[0] = '\0';
    } else {
        strncpy(g_mqtt_ctx.config.username, buffer, sizeof(g_mqtt_ctx.config.username) - 1);
    }
    g_mqtt_ctx.config.password[0] = '\0';

    // MQTT 主题 — Device 级，全部硬编码
    strcpy(g_mqtt_ctx.config.telemetry_topic, "v1/devices/me/telemetry");
    strcpy(g_mqtt_ctx.config.attributes_topic, "v1/devices/me/attributes");
    strcpy(g_mqtt_ctx.config.rpc_topic, "v1/devices/me/rpc/request/+");

    printf("MQTT配置加载完成:\n");
    printf("  服务器: %s:%d\n", g_mqtt_ctx.config.server, g_mqtt_ctx.config.port);
    printf("  客户端ID: %s\n", g_mqtt_ctx.config.client_id);
    printf("  Token: %s\n", g_mqtt_ctx.config.username[0] ? "已设置" : "未设置");
    printf("  RPC主题: %s\n", g_mqtt_ctx.config.rpc_topic);
    
    return true;
}

/*********************************** 异步发布队列 ***********************************/
// 入队一个发布任务（主线程安全调用，不阻塞）
static bool publish_enqueue(const char *topic, const char *payload,
                             int payloadlen, int qos, int retained) {
    if (!topic || !payload) return false;

    mqtt_publish_task_t *task = malloc(sizeof(mqtt_publish_task_t));
    if (!task) return false;

    task->topic = strdup(topic);
    task->payload = malloc(payloadlen + 1);
    if (!task->topic || !task->payload) {
        free(task->topic);
        free(task->payload);
        free(task);
        return false;
    }
    memcpy(task->payload, payload, payloadlen);
    task->payload[payloadlen] = '\0';
    task->payloadlen = payloadlen;
    task->qos = qos;
    task->retained = retained;
    task->next = NULL;

    pthread_mutex_lock(&g_mqtt_ctx.publish_mutex);

    if (g_mqtt_ctx.publish_tail) {
        g_mqtt_ctx.publish_tail->next = task;
    } else {
        g_mqtt_ctx.publish_head = task;
    }
    g_mqtt_ctx.publish_tail = task;

    pthread_cond_signal(&g_mqtt_ctx.publish_cond);
    pthread_mutex_unlock(&g_mqtt_ctx.publish_mutex);

    return true;
}

// 后台发布线程
static void *publish_worker(void *arg) {
    (void)arg;

    while (g_mqtt_ctx.publish_running) {
        pthread_mutex_lock(&g_mqtt_ctx.publish_mutex);

        // 等待队列非空或线程停止
        while (g_mqtt_ctx.publish_running && g_mqtt_ctx.publish_head == NULL) {
            pthread_cond_wait(&g_mqtt_ctx.publish_cond, &g_mqtt_ctx.publish_mutex);
        }

        if (!g_mqtt_ctx.publish_running) {
            pthread_mutex_unlock(&g_mqtt_ctx.publish_mutex);
            break;
        }

        // 取出队头
        mqtt_publish_task_t *task = g_mqtt_ctx.publish_head;
        g_mqtt_ctx.publish_head = task->next;
        if (!g_mqtt_ctx.publish_head) g_mqtt_ctx.publish_tail = NULL;
        pthread_mutex_unlock(&g_mqtt_ctx.publish_mutex);

        // 获取 client（带锁）
        pthread_mutex_lock(&g_mqtt_ctx.mutex);
        MQTTClient client = g_mqtt_ctx.client;
        pthread_mutex_unlock(&g_mqtt_ctx.mutex);

        if (client) {
            MQTTClient_deliveryToken token;
            int rc = MQTTClient_publish(client, task->topic,
                                        task->payloadlen, task->payload,
                                        task->qos, task->retained, &token);
            if (rc != MQTTCLIENT_SUCCESS) {
                printf("[MQTT发布] 失败: %d, topic=%s\n", rc, task->topic);
            }
        }

        free(task->topic);
        free(task->payload);
        free(task);
    }

    return NULL;
}

// 启动发布线程
static void publish_worker_start(void) {
    if (g_mqtt_ctx.publish_running) return;

    g_mqtt_ctx.publish_head = NULL;
    g_mqtt_ctx.publish_tail = NULL;
    g_mqtt_ctx.publish_running = true;

    pthread_create(&g_mqtt_ctx.publish_thread, NULL, publish_worker, NULL);
}

// 停止发布线程（mutex/cond 不销毁，下次可复用）
static void publish_worker_stop(void) {
    if (!g_mqtt_ctx.publish_running) return;

    g_mqtt_ctx.publish_running = false;

    pthread_mutex_lock(&g_mqtt_ctx.publish_mutex);
    pthread_cond_signal(&g_mqtt_ctx.publish_cond);
    pthread_mutex_unlock(&g_mqtt_ctx.publish_mutex);

    if (g_mqtt_ctx.publish_thread) {
        pthread_join(g_mqtt_ctx.publish_thread, NULL);
        g_mqtt_ctx.publish_thread = 0;
    }

    // 清空剩余任务
    while (g_mqtt_ctx.publish_head) {
        mqtt_publish_task_t *task = g_mqtt_ctx.publish_head;
        g_mqtt_ctx.publish_head = task->next;
        free(task->topic);
        free(task->payload);
        free(task);
    }
    g_mqtt_ctx.publish_tail = NULL;
}

/*********************************** MQTT回调函数 ***********************************/
static void connection_lost(void *context, char *cause) {
    printf("MQTT连接丢失: %s\n", cause ? cause : "未知原因");

    pthread_mutex_lock(&g_mqtt_ctx.mutex);
    // 主动停止时不标记 conn_lost（避免重复清理逻辑）
    if (!g_mqtt_ctx.stopping) {
        g_mqtt_ctx.conn_lost = true;
    }
    g_mqtt_ctx.state = MQTT_STATE_DISCONNECTED;
    g_mqtt_ctx.running = false;               // 连接已死，标记停止
    g_mqtt_ctx.reconnect_attempts = 0;
    // 注意：不在这里销毁 client，Paho 内部线程可能还在引用它
    // 由主线程的 mqtt_start_connection / mqtt_reconnect_now 负责销毁
    pthread_mutex_unlock(&g_mqtt_ctx.mutex);

    // 不再从 Paho 内部线程直接调用 connection_callback，
    // 由主线程的 monitor_mqtt_connection 定时器检测状态变化后安全调用
}

static void send_rpc_response(int rpc_id, bool success, const char *message) {
    if (!mqtt_is_connected()) {
        return;
    }

    char response_topic[128];
    snprintf(response_topic, sizeof(response_topic), "v1/devices/me/rpc/response/%d", rpc_id);

    char response_json[256];
    snprintf(response_json, sizeof(response_json),
             "{\"success\": %s, \"message\": \"%s\"}",
             success ? "true" : "false", message);

    // 使用异步 publish 队列，不阻塞 UI 线程
    publish_enqueue(response_topic, response_json, (int)strlen(response_json), 1, 0);
}

static int message_arrived(void *context, char *topicName, int topicLen, MQTTClient_message *message) {
    printf("收到消息，主题: %s\n", topicName);
    printf("消息: %.*s\n", message->payloadlen, (char *)message->payload);

    if (strstr(topicName, "rpc") != NULL) {
        char *payload = (char *)message->payload;

        // 从 topic 中提取 RPC request ID（device RPC 格式: v1/devices/me/rpc/request/{id}）
        int rpc_id = -1;
        const char *prefix = "v1/devices/me/rpc/request/";
        const char *pos = strstr(topicName, prefix);
        if (pos) {
            rpc_id = atoi(pos + strlen(prefix));
        }

        // Device RPC 格式: {"method":"setSwitch","params":{"switch":"...","value":bool}}
        // 没有 gateway RPC 的 data 和外层 id 包装
        cJSON *root = cJSON_Parse(payload);
        if (!root) {
            printf("RPC JSON解析失败\n");
            if (rpc_id > 0) send_rpc_response(rpc_id, false, "Invalid JSON");
            goto cleanup;
        }

        cJSON *method = cJSON_GetObjectItem(root, "method");
        cJSON *params = cJSON_GetObjectItem(root, "params");

        if (!method || !cJSON_IsString(method)) {
            printf("RPC: 缺少method字段\n");
            if (rpc_id > 0) send_rpc_response(rpc_id, false, "No method");
            cJSON_Delete(root);
            goto cleanup;
        }

        if (strcmp(method->valuestring, "setSwitch") != 0) {
            printf("RPC: 未知方法 %s\n", method->valuestring);
            if (rpc_id > 0) send_rpc_response(rpc_id, false, "Unknown method");
            cJSON_Delete(root);
            goto cleanup;
        }

        if (!params) {
            printf("RPC: 缺少params字段\n");
            if (rpc_id > 0) send_rpc_response(rpc_id, false, "No params");
            cJSON_Delete(root);
            goto cleanup;
        }

        // params 可能是 JSON 字符串（ThingsBoard 双重编码），需要二次解析
        cJSON *parsed_params = NULL;
        if (cJSON_IsString(params)) {
            parsed_params = cJSON_Parse(params->valuestring);
            if (parsed_params) {
                params = parsed_params;
            } else {
                printf("RPC: params字符串解析失败\n");
                if (rpc_id > 0) send_rpc_response(rpc_id, false, "Invalid params JSON");
                cJSON_Delete(root);
                goto cleanup;
            }
        }

        cJSON *switch_obj = cJSON_GetObjectItem(params, "switch");
        cJSON *value_obj = cJSON_GetObjectItem(params, "value");

        if (switch_obj && cJSON_IsString(switch_obj) && value_obj) {
            const char *switch_key = switch_obj->valuestring;
            bool state = cJSON_IsTrue(value_obj);

            printf("RPC: switch=%s, state=%d, rpc_id=%d\n", switch_key, state, rpc_id);

            if (rpc_id > 0) send_rpc_response(rpc_id, true, "OK");

            enqueue_rpc_message(switch_key, state);
        } else {
            printf("RPC: 缺少switch或value字段\n");
            if (rpc_id > 0) send_rpc_response(rpc_id, false, "Missing switch/value");
        }

        if (parsed_params) cJSON_Delete(parsed_params);
        cJSON_Delete(root);

    cleanup:
        ;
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

    // 先启动发布线程（确保 RPC 响应和心跳 publish 可用）
    publish_worker_start();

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
    g_mqtt_ctx.conn_lost = false;
    g_mqtt_ctx.stopping = false;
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
    pthread_mutex_init(&g_mqtt_ctx.publish_mutex, NULL);
    pthread_cond_init(&g_mqtt_ctx.publish_cond, NULL);
    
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

    // 清理残留的旧 client 对象（连接丢失后 Paho 内部线程可能还在引用，
    // 但 client 句柄本身已无效，必须销毁后再建新的，否则会泄漏/冲突）
    if (g_mqtt_ctx.client != NULL) {
        MQTTClient old = g_mqtt_ctx.client;
        g_mqtt_ctx.client = NULL;
        pthread_mutex_unlock(&g_mqtt_ctx.mutex);
        // 不调 disconnect（已经断了），直接销毁
        MQTTClient_destroy(&old);
        printf("[MQTT] 已清理旧客户端\n");
        pthread_mutex_lock(&g_mqtt_ctx.mutex);
    }

    g_mqtt_ctx.state = MQTT_STATE_CONNECTING;
    g_mqtt_ctx.should_stop = false;
    g_mqtt_ctx.conn_lost = false;
    g_mqtt_ctx.stopping = false;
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

bool mqtt_publish_all_switches(void) {
    if (!mqtt_is_connected()) {
        printf("MQTT客户端未连接\n");
        return false;
    }

    // 构建扁平属性 JSON: {"motor_power":true,"camera_power":false,...}
    // 不再为每个开关创建虚拟设备，所有开关作为网关自身属性上报
    char payload[512];
    int pos = 0;
    pos += snprintf(payload + pos, sizeof(payload) - pos, "{");
    for (int i = 0; i < SWITCH_COUNT; i++) {
        pos += snprintf(payload + pos, sizeof(payload) - pos,
                        "%s\"%s\":%s",
                        i > 0 ? "," : "",
                        g_switch_defs[i].key,
                        rpc_get_switch_state_by_index(i) ? "true" : "false");
    }
    pos += snprintf(payload + pos, sizeof(payload) - pos, "}");

    // 使用异步 publish 队列，不阻塞 UI 线程
    return publish_enqueue(g_mqtt_ctx.config.attributes_topic, payload,
                           (int)strlen(payload), 1, 0);
}

// 停止MQTT连接
void mqtt_stop_connection(void) {
    // 标记为主动停止（防止 connection_lost 设置 conn_lost）
    g_mqtt_ctx.stopping = true;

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

    // 先停止发布线程（在 client 销毁之前）
    publish_worker_stop();

    // 连接线程已结束，安全清理
    pthread_mutex_lock(&g_mqtt_ctx.mutex);

    if (g_mqtt_ctx.client) {
        MQTTClient_disconnect(g_mqtt_ctx.client, 1000);
        MQTTClient_destroy(&g_mqtt_ctx.client);
        g_mqtt_ctx.client = NULL;
    }

    g_mqtt_ctx.state = MQTT_STATE_DISCONNECTED;
    g_mqtt_ctx.running = false;
    g_mqtt_ctx.conn_lost = false;
    g_mqtt_ctx.stopping = false;

    pthread_mutex_unlock(&g_mqtt_ctx.mutex);
    printf("MQTT连接已停止\n");
}

// 强制终止连接（用于登出）
void mqtt_abort_connection(void) {
    // 标记为主动停止（防止 connection_lost 设置 conn_lost）
    g_mqtt_ctx.stopping = true;

    // 先停止发布线程
    publish_worker_stop();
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
    g_mqtt_ctx.conn_lost = false;
    g_mqtt_ctx.stopping = false;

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

// 发布单个传感器遥测数据（传感器类型 → ThingsBoard key → JSON → 异步入队）
bool mqtt_publish_sensor_telemetry(sensor_type_t type, float value) {
    static int skip_count = 0;
    static bool was_connected = false;

    if (!mqtt_is_connected()) {
        // 连接状态从已连接→断开时重置计数器
        if (was_connected) {
            skip_count = 0;
            was_connected = false;
        }
        // 限频日志：首次 + 每 30 次尝试输出一次，避免刷屏
        if (skip_count == 0 || skip_count % 30 == 0) {
            safe_add_log("MQTT: 未连接，跳过传感器数据上传 (x%d)\n", skip_count + 1);
        }
        skip_count++;
        return false;
    }

    // 连接成功时重置计数器
    was_connected = true;
    skip_count = 0;

    const char *key = NULL;
    switch (type) {
        case SENSOR_TEMPERATURE:      key = "temperature"; break;
        case SENSOR_HUMIDITY:         key = "humidity"; break;
        case SENSOR_LIGHT:            key = "light_intensity"; break;
        case SENSOR_DISSOLVED_OXYGEN: key = "dissolved_oxygen"; break;
        case SENSOR_PH:               key = "ph"; break;
        case SENSOR_TURBIDITY:        key = "turbidity"; break;
        default: return false;
    }

    char json[128];
    snprintf(json, sizeof(json), "{\"%s\":%.1f}", key, (double)value);

    return publish_enqueue(g_mqtt_ctx.config.telemetry_topic,
                           json, (int)strlen(json), 1, 0);
}

// 清理MQTT资源
void mqtt_cleanup(void) {
    mqtt_stop_connection();
    pthread_mutex_destroy(&g_mqtt_ctx.mutex);
    pthread_mutex_destroy(&g_mqtt_ctx.publish_mutex);
    pthread_cond_destroy(&g_mqtt_ctx.publish_cond);
    printf("MQTT资源已清理\n");
}

// 从配置文件加载MQTT配置
bool mqtt_load_config_from_file(void) {
    // 此函数应在有全局config时调用
    // 这里简单返回true，实际实现应从配置文件重新加载
    return true;
}

// 强制重连（处理 Paho 内部断线后的快速清理路径）
void mqtt_reconnect_now(void) {
    printf("强制MQTT重连 (conn_lost=%d)\n", g_mqtt_ctx.conn_lost);

    if (g_mqtt_ctx.conn_lost) {
        // Paho 内部已判定断线 → 跳过 MQTTClient_disconnect，只清理和重建
        g_mqtt_ctx.conn_lost = false;

        // 停止发布线程
        publish_worker_stop();

        // 等待旧连接线程结束（如果有的话）
        pthread_mutex_lock(&g_mqtt_ctx.mutex);
        pthread_t ct = g_mqtt_ctx.connect_thread;
        g_mqtt_ctx.connect_thread = 0;
        pthread_mutex_unlock(&g_mqtt_ctx.mutex);
        if (ct != 0) {
            pthread_join(ct, NULL);
        }

        // 直接销毁旧 client（不调 disconnect，因为已经断了）
        pthread_mutex_lock(&g_mqtt_ctx.mutex);
        if (g_mqtt_ctx.client) {
            MQTTClient_destroy(&g_mqtt_ctx.client);
            g_mqtt_ctx.client = NULL;
        }
        g_mqtt_ctx.state = MQTT_STATE_DISCONNECTED;
        g_mqtt_ctx.running = false;
        pthread_mutex_unlock(&g_mqtt_ctx.mutex);
    } else {
        // 正常路径：完整停止再重连
        mqtt_stop_connection();
    }

    mqtt_start_connection();
}