// tb_rest_api.c - 修复版，正确解析REST API数据并更新UI
#include "tb_rest_api.h"
#include "sensor_data_manager.h"
#include "device_manager.h"
#include "http_client.h"
#include "cjson/cJSON.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <pthread.h>
#include <unistd.h>
#include <errno.h>
#include "ui_queue_manager.h"

// 全局配置
static tb_rest_config_t g_rest_config = {0};

// 线程管理变量
static pthread_t g_rest_api_thread = 0;
static pthread_mutex_t g_rest_api_mutex = PTHREAD_MUTEX_INITIALIZER;
static volatile bool g_rest_api_running = false;
static volatile rest_api_state_t g_rest_api_state = REST_API_DISCONNECTED;
static volatile time_t g_last_fetch_time = 0;
static volatile int g_fetch_interval = 300; // 默认5分钟

// 传感器到字段名的映射
typedef struct {
    sensor_type_t sensor_type;
    const char* device_name;
    const char* v1_field;
    const char* v2_field;
    const char* v3_field;
} sensor_field_mapping_t;

// 传感器字段映射表
static const sensor_field_mapping_t sensor_mappings[] = {
    {SENSOR_TEMPERATURE,      "GateWay", "temperature",      NULL,       NULL},
    {SENSOR_HUMIDITY,         "GateWay", "humidity",         NULL,       NULL},
    {SENSOR_LIGHT,            "GateWay", "light_intensity",  NULL,       NULL},
    {SENSOR_DISSOLVED_OXYGEN, "GateWay", "dissolved_oxygen", NULL,       NULL},
    {SENSOR_PH,               "GateWay", "ph",               NULL,       NULL},
    {SENSOR_TURBIDITY,        "GateWay", "turbidity",        NULL,       NULL},
    {None, NULL, NULL, NULL, NULL} // 结束标记
};

// 从JSON数组中的第一个对象提取数值
// 从 ThingsBoard timeseries JSON 数组中提取最新值和对应的时间戳
// 响应格式: [{"ts": 1680000000000, "value": "25.5"}, ...]
static float extract_value_and_ts(cJSON *array_item, long long *ts_out) {
    *ts_out = 0;
    if (!array_item || !cJSON_IsArray(array_item)) {
        return -1.0f;
    }

    cJSON *first_item = cJSON_GetArrayItem(array_item, 0);
    if (!first_item) {
        return -1.0f;
    }

    // 提取时间戳（毫秒）
    cJSON *ts_item = cJSON_GetObjectItem(first_item, "ts");
    if (ts_item && cJSON_IsNumber(ts_item)) {
        *ts_out = (long long)ts_item->valuedouble;
    }

    cJSON *value_item = cJSON_GetObjectItem(first_item, "value");
    if (!value_item) {
        return -1.0f;
    }

    if (cJSON_IsNumber(value_item)) {
        return (float)value_item->valuedouble;
    } else if (cJSON_IsString(value_item)) {
        return (float)atof(value_item->valuestring);
    }

    return -1.0f;
}

bool tb_rest_init(const char *server_url, const char *username, const char *password) {
    if (!server_url || !username || !password) {
        printf("REST API初始化参数无效\n");
        return false;
    }
    
    // 保存配置
    strncpy(g_rest_config.server_url, server_url, sizeof(g_rest_config.server_url) - 1);
    strncpy(g_rest_config.username, username, sizeof(g_rest_config.username) - 1);
    strncpy(g_rest_config.password, password, sizeof(g_rest_config.password) - 1);
    g_rest_config.token_expire_time = 0;
    
    printf("REST API初始化成功: %s\n", server_url);
    return true;
}

// 安全的设备遥测数据获取
static bool safe_fetch_device_telemetry(const char *device_name, sensor_telemetry_t *telemetry) {
    if (!device_name || !telemetry) {
        printf("参数无效\n");
        return false;
    }

    // 线程正在停止时立即退出，不再发起新的 HTTP 请求
    if (!g_rest_api_running) {
        return false;
    }

    // 检查token
    if (!tb_rest_is_token_valid()) {
        printf("令牌无效，需要重新登录\n");
        return false;
    }
    
    // 构建URL - 列出所有租户设备
    char url[1024];
    snprintf(url, sizeof(url),
             "%s/api/tenant/devices?pageSize=50&page=0",
             g_rest_config.server_url);

    // 设置请求头（模仿 Python requests 库）
    char headers[2048];
    snprintf(headers, sizeof(headers),
             "X-Authorization: Bearer %s\r\n"
             "Accept: application/json\r\n"
             "Accept-Encoding: identity\r\n",
             g_rest_config.jwt_token);


    // 发送GET请求
    http_response_t *response = http_get(url, headers, 10);
    
    if (!response) {
        printf("获取设备信息请求失败\n");
        return false;
    }
    
    if (response->status_code != 200) {
        printf("获取设备信息失败，状态码: %d\n", response->status_code);
        if (response->body) printf("[REST] 响应内容: %s\n", response->body);
        http_response_free(response);
        return false;
    }
    
    // 解析设备列表，找到目标设备 ID
    cJSON *root = cJSON_Parse(response->body);
    http_response_free(response);

    if (!root) {
        printf("解析设备列表失败\n");
        return false;
    }

    char device_id[128] = {0};

    cJSON *data = cJSON_GetObjectItem(root, "data");
    if (data && cJSON_IsArray(data)) {
        int count = cJSON_GetArraySize(data);
        for (int i = 0; i < count; i++) {
            cJSON *item = cJSON_GetArrayItem(data, i);
            if (item) {
                cJSON *name_obj = cJSON_GetObjectItem(item, "name");
                if (name_obj && cJSON_IsString(name_obj)) {
                    if (strcmp(name_obj->valuestring, device_name) == 0) {
                        cJSON *id_obj = cJSON_GetObjectItem(item, "id");
                        if (id_obj) {
                            cJSON *id_str = cJSON_GetObjectItem(id_obj, "id");
                            if (id_str && cJSON_IsString(id_str)) {
                                strncpy(device_id, id_str->valuestring, sizeof(device_id) - 1);
                            }
                        }
                    }
                }
            }
        }
    }

    cJSON_Delete(root);

    if (strlen(device_id) == 0) {
        printf("未找到设备: %s（请在 ThingsBoard Cloud 中创建该设备）\n", device_name);
        return false;
    }

    printf("找到设备: %s, ID: %s\n", device_name, device_id);
    
    // 获取设备最新遥测数据
    snprintf(url, sizeof(url), 
             "%s/api/plugins/telemetry/DEVICE/%s/values/timeseries",
             g_rest_config.server_url, device_id);
    
    response = http_get(url, headers, 10);
    
    if (!response) {
        printf("获取遥测数据请求失败\n");
        return false;
    }
    
    if (response->status_code != 200) {
        printf("获取遥测数据失败，状态码: %d\n", response->status_code);
        http_response_free(response);
        return false;
    }
    
    // 检查响应体是否有效
    if (!response->body || response->body_len == 0) {
        printf("遥测数据为空\n");
        http_response_free(response);
        return false;
    }
    
    // 解析遥测数据
    cJSON *data_root = cJSON_Parse(response->body);
    http_response_free(response);
    
    if (!data_root) {
        printf("解析遥测数据失败\n");
        return false;
    }
    
    // 初始化telemetry结构
    memset(telemetry, 0, sizeof(sensor_telemetry_t));
    strncpy(telemetry->device_name, device_name, sizeof(telemetry->device_name) - 1);

    // 提取各字段的值和真实时间戳
    telemetry->temperature       = extract_value_and_ts(cJSON_GetObjectItem(data_root, "temperature"),       &telemetry->ts_temperature);
    telemetry->humidity          = extract_value_and_ts(cJSON_GetObjectItem(data_root, "humidity"),          &telemetry->ts_humidity);
    telemetry->ph                = extract_value_and_ts(cJSON_GetObjectItem(data_root, "ph"),                &telemetry->ts_ph);
    telemetry->dissolved_oxygen  = extract_value_and_ts(cJSON_GetObjectItem(data_root, "dissolved_oxygen"), &telemetry->ts_dissolved_oxygen);
    telemetry->light             = extract_value_and_ts(cJSON_GetObjectItem(data_root, "light_intensity"),  &telemetry->ts_light);
    telemetry->turbidity         = extract_value_and_ts(cJSON_GetObjectItem(data_root, "turbidity"),        &telemetry->ts_turbidity);

    // 设置标志
    telemetry->has_temperature = (telemetry->temperature >= 0);
    telemetry->has_humidity = (telemetry->humidity >= 0);
    telemetry->has_ph = (telemetry->ph >= 0);
    telemetry->has_dissolved_oxygen = (telemetry->dissolved_oxygen >= 0);
    telemetry->has_light = (telemetry->light >= 0);
    telemetry->has_turbidity = (telemetry->turbidity >= 0);

    cJSON_Delete(data_root);
    return true;
}

// 根据传感器类型处理数据：保留 ThingsBoard 返回的真实时间戳写入本地 DB
static void process_and_update_sensor_data(sensor_type_t sensor_type, sensor_telemetry_t *telemetry) {
    if (!telemetry) return;

    float v1 = -1.0f;
    long long ts_ms = 0;
    bool has_data = false;

    switch (sensor_type) {
        case SENSOR_TEMPERATURE:
            if (telemetry->has_temperature) { v1 = telemetry->temperature; ts_ms = telemetry->ts_temperature; has_data = true; }
            break;
        case SENSOR_HUMIDITY:
            if (telemetry->has_humidity) { v1 = telemetry->humidity; ts_ms = telemetry->ts_humidity; has_data = true; }
            break;
        case SENSOR_PH:
            if (telemetry->has_ph) { v1 = telemetry->ph; ts_ms = telemetry->ts_ph; has_data = true; }
            break;
        case SENSOR_DISSOLVED_OXYGEN:
            if (telemetry->has_dissolved_oxygen) { v1 = telemetry->dissolved_oxygen; ts_ms = telemetry->ts_dissolved_oxygen; has_data = true; }
            break;
        case SENSOR_LIGHT:
            if (telemetry->has_light) { v1 = telemetry->light; ts_ms = telemetry->ts_light; has_data = true; }
            break;
        case SENSOR_TURBIDITY:
            if (telemetry->has_turbidity) { v1 = telemetry->turbidity; ts_ms = telemetry->ts_turbidity; has_data = true; }
            break;
        default:
            break;
    }

    if (!has_data) return;

    // 用 ThingsBoard 返回的真实时间戳写入本地数据库
    if (ts_ms > 0) {
        time_t real_time = (time_t)(ts_ms / 1000);
        struct tm *tm_info = localtime(&real_time);
        char date_str[11];
        strftime(date_str, sizeof(date_str), "%Y-%m-%d", tm_info);
        int hour_slot = get_data_index_by_hour(tm_info->tm_hour);
        update_sensor_data_at_time(sensor_type, v1, -1.0f, -1.0f, date_str, hour_slot, true);
        // 记录 REST 数据的时间戳，用于在线状态判断
        if (sensor_type > None && sensor_type <= SENSOR_TURBIDITY) {
            sensors[sensor_type - 1].last_data_ts = real_time;
            long age = (long)(time(NULL) - real_time);
            printf("[REST] %s: value=%.1f, data_age=%lds (ts_ms=%lld)\n",
                   get_sensor_name(sensor_type), (double)v1, age, ts_ms);
        }
    } else {
        // 无时间戳时回退到当前时间
        update_sensor_data(sensor_type, v1, -1.0f, -1.0f, true);
    }

    // 面板刷新由 worker 线程批量处理完所有传感器后统一调用
}

// REST API工作线程函数
static void* rest_api_worker_thread(void* arg) {
    printf("REST API线程启动 (线程ID: %lu)\n", pthread_self());
    
    pthread_mutex_lock(&g_rest_api_mutex);
    g_rest_api_state = REST_API_CONNECTING;
    pthread_mutex_unlock(&g_rest_api_mutex);
    
    // 初始登录（带重试，类似 MQTT 重连机制）
    #define REST_LOGIN_RETRY_MIN  5
    #define REST_LOGIN_RETRY_MAX 60
    int retry_interval = REST_LOGIN_RETRY_MIN;
    while (!tb_rest_login()) {
        printf("REST API初始登录失败，%ds后重试...\n", retry_interval);
        pthread_mutex_lock(&g_rest_api_mutex);
        g_rest_api_state = REST_API_ERROR;
        pthread_mutex_unlock(&g_rest_api_mutex);

        // 分段 sleep，以便及时响应线程停止
        for (int i = 0; i < retry_interval && g_rest_api_running; i++)
            sleep(1);
        if (!g_rest_api_running) return NULL;

        if (retry_interval < REST_LOGIN_RETRY_MAX)
            retry_interval *= 2;
    }
    
    pthread_mutex_lock(&g_rest_api_mutex);
    g_rest_api_state = REST_API_IDLE;
    pthread_mutex_unlock(&g_rest_api_mutex);
    
    int fetch_counter = 0;

    while (g_rest_api_running) {
        // 检查是否需要重新登录
        if (!tb_rest_is_token_valid()) {
            printf("令牌过期，重新登录...\n");
            if (!tb_rest_login()) {
                printf("重新登录失败\n");
                sleep(10); // 等待10秒后重试
                continue;
            }
        }
        
        pthread_mutex_lock(&g_rest_api_mutex);
        g_rest_api_state = REST_API_FETCHING;
        pthread_mutex_unlock(&g_rest_api_mutex);
        
        fetch_counter++;
        printf("REST API线程第%d次获取传感器数据...\n", fetch_counter);
        
        // 从网关设备一次性获取全部传感器数据（所有传感器存在同一个设备上）
        sensor_telemetry_t telemetry;
        memset(&telemetry, 0, sizeof(sensor_telemetry_t));

        if (safe_fetch_device_telemetry("GateWay", &telemetry)) {
            // 一个响应中包含所有 6 种传感器字段，分别处理
            const sensor_field_mapping_t *mapping = sensor_mappings;
            while (mapping->sensor_type != None) {
                process_and_update_sensor_data(mapping->sensor_type, &telemetry);
                mapping++;
            }
            safe_refresh_panels();
            safe_update_charts();
            g_last_fetch_time = time(NULL);
            printf("REST API线程: 传感器数据获取并处理成功\n");
        } else {
            printf("REST API线程: 传感器数据获取失败或无数据\n");
        }

        pthread_mutex_lock(&g_rest_api_mutex);
        g_rest_api_state = REST_API_IDLE;
        pthread_mutex_unlock(&g_rest_api_mutex);
        
        // 等待下一次获取
        int wait_seconds = g_fetch_interval;
        while (wait_seconds > 0 && g_rest_api_running) {
            sleep(1);
            wait_seconds--;
        }
    }
    
    printf("REST API线程结束 (线程ID: %lu)\n", pthread_self());
    pthread_mutex_lock(&g_rest_api_mutex);
    g_rest_api_state = REST_API_DISCONNECTED;
    pthread_mutex_unlock(&g_rest_api_mutex);
    
    return NULL;
}

bool tb_rest_start_thread(int fetch_interval_sec) {
    // 使用 g_rest_api_running 标志检查线程状态，
    // 避免 pthread_kill（非 POSIX 标准，ARM 工具链上可能导致段错误）
    if (g_rest_api_running) {
        printf("REST API线程已经在运行\n");
        return true;
    }

    // 清理可能残留的旧线程句柄
    g_rest_api_thread = 0;
    
    if (fetch_interval_sec > 0) {
        g_fetch_interval = fetch_interval_sec;
    }
    
    g_rest_api_running = true;
    
    pthread_mutex_lock(&g_rest_api_mutex);
    g_rest_api_state = REST_API_DISCONNECTED;
    pthread_mutex_unlock(&g_rest_api_mutex);
    
    int result = pthread_create(&g_rest_api_thread, NULL, rest_api_worker_thread, NULL);
    if (result != 0) {
        printf("创建REST API线程失败: %d\n", result);
        g_rest_api_running = false;
        return false;
    }
    
    // 分离线程，让它在结束时自动回收资源
    pthread_detach(g_rest_api_thread);
    
    printf("REST API线程启动成功，获取间隔: %d秒\n", g_fetch_interval);
    return true;
}

void tb_rest_stop_thread(void) {
    if (!g_rest_api_running) {
        return;
    }

    printf("正在停止REST API线程...\n");
    g_rest_api_running = false;

    // 等待线程自然退出（最多 15 秒，覆盖 HTTP 10 秒超时）
    for (int i = 0; i < 150; i++) {
        if (g_rest_api_thread == 0) break;
        usleep(100000); // 100ms
    }

    // 线程已自然退出（rest_api_worker_thread 不会自行置 0，但这里只做保护）
    // 不再使用 pthread_cancel，避免 mbedTLS/SSL 状态被破坏
    g_rest_api_thread = 0;
    g_rest_api_running = false;

    printf("REST API线程已停止\n");
}

bool tb_rest_login(void) {
    pthread_mutex_lock(&g_rest_api_mutex);

    // 构建登录URL
    char url[512];
    snprintf(url, sizeof(url), "%s/api/auth/login", g_rest_config.server_url);
    
    // 构建登录JSON
    char json_data[512];
    snprintf(json_data, sizeof(json_data), 
             "{\"username\":\"%s\",\"password\":\"%s\"}", 
             g_rest_config.username, g_rest_config.password);
    
    printf("REST API登录: %s\n", url);
    
    // 发送POST请求
    http_response_t *response = http_post_json(url, json_data, NULL, 5);
    
    if (!response) {
        printf("登录请求失败\n");
        pthread_mutex_unlock(&g_rest_api_mutex);
        return false;
    }

    if (response->status_code != 200) {
        printf("登录失败，状态码: %d\n", response->status_code);
        http_response_free(response);
        pthread_mutex_unlock(&g_rest_api_mutex);
        return false;
    }

    // 检查响应体
    if (!response->body || response->body_len == 0) {
        printf("登录响应为空\n");
        http_response_free(response);
        pthread_mutex_unlock(&g_rest_api_mutex);
        return false;
    }

    // 解析响应
    cJSON *root = cJSON_Parse(response->body);
    http_response_free(response);

    if (!root) {
        printf("解析登录响应失败\n");
        pthread_mutex_unlock(&g_rest_api_mutex);
        return false;
    }

    cJSON *token_item = cJSON_GetObjectItem(root, "token");
    if (!token_item || !cJSON_IsString(token_item)) {
        printf("未找到token字段\n");
        cJSON_Delete(root);
        pthread_mutex_unlock(&g_rest_api_mutex);
        return false;
    }

    // 保存token
    strncpy(g_rest_config.jwt_token, token_item->valuestring,
            sizeof(g_rest_config.jwt_token) - 1);

    // 设置过期时间(当前时间 + 2小时)
    g_rest_config.token_expire_time = time(NULL) + 7200;

    printf("REST API登录成功，Token: %.20s...\n", g_rest_config.jwt_token);
    cJSON_Delete(root);
    pthread_mutex_unlock(&g_rest_api_mutex);
    return true;
}

bool tb_rest_is_token_valid(void) {
    pthread_mutex_lock(&g_rest_api_mutex);

    if (strlen(g_rest_config.jwt_token) == 0) {
        pthread_mutex_unlock(&g_rest_api_mutex);
        return false;
    }

    // 检查是否过期(提前5分钟刷新)
    time_t now = time(NULL);
    if (now >= (g_rest_config.token_expire_time - 300)) {
        printf("令牌即将过期\n");
        pthread_mutex_unlock(&g_rest_api_mutex);
        return false;
    }

    pthread_mutex_unlock(&g_rest_api_mutex);
    return true;
}

// 原有的同步函数，供外部调用
bool tb_rest_get_device_telemetry(const char *device_name, sensor_telemetry_t *telemetry) {
    pthread_mutex_lock(&g_rest_api_mutex);
    bool result = safe_fetch_device_telemetry(device_name, telemetry);
    pthread_mutex_unlock(&g_rest_api_mutex);
    return result;
}

bool tb_rest_fetch_all_sensors_data(void) {
    pthread_mutex_lock(&g_rest_api_mutex);

    sensor_telemetry_t telemetry;
    memset(&telemetry, 0, sizeof(sensor_telemetry_t));

    if (!safe_fetch_device_telemetry("GateWay", &telemetry)) {
        pthread_mutex_unlock(&g_rest_api_mutex);
        return false;
    }

    const sensor_field_mapping_t *mapping = sensor_mappings;
    while (mapping->sensor_type != None) {
        process_and_update_sensor_data(mapping->sensor_type, &telemetry);
        mapping++;
    }

    pthread_mutex_unlock(&g_rest_api_mutex);
    return true;
}

// ─── 按日期拉取单个传感器的历史遥测数据 ───
// 缓存 GateWay 设备 ID，避免每次重复查询
static char g_gateway_device_id[128] = {0};

bool tb_rest_fetch_historical_data(sensor_type_t sensor_type, const char *date_str)
{
    if (sensor_type <= None || sensor_type > SENSOR_TURBIDITY)
        return false;
    if (!date_str || strlen(date_str) != 10)
        return false;

    // 确保已登录
    if (!tb_rest_is_token_valid()) {
        printf("[历史数据] 令牌无效，重新登录...\n");
        if (!tb_rest_login()) {
            printf("[历史数据] 登录失败\n");
            return false;
        }
    }

    // 查找/缓存设备 ID
    if (strlen(g_gateway_device_id) == 0) {
        char url[1024];
        char headers[2048];
        snprintf(url, sizeof(url),
                 "%s/api/tenant/devices?pageSize=50&page=0",
                 g_rest_config.server_url);
        snprintf(headers, sizeof(headers),
                 "X-Authorization: Bearer %s\r\n"
                 "Accept: application/json\r\n",
                 g_rest_config.jwt_token);

        http_response_t *resp = http_get(url, headers, 10);
        if (!resp || resp->status_code != 200) {
            if (resp) http_response_free(resp);
            printf("[历史数据] 获取设备列表失败\n");
            return false;
        }

        cJSON *root = cJSON_Parse(resp->body);
        http_response_free(resp);
        if (!root) return false;

        cJSON *data = cJSON_GetObjectItem(root, "data");
        if (data && cJSON_IsArray(data)) {
            int count = cJSON_GetArraySize(data);
            for (int i = 0; i < count; i++) {
                cJSON *item = cJSON_GetArrayItem(data, i);
                if (item) {
                    cJSON *name_obj = cJSON_GetObjectItem(item, "name");
                    if (name_obj && cJSON_IsString(name_obj)
                        && strcmp(name_obj->valuestring, "GateWay") == 0) {
                        cJSON *id_obj = cJSON_GetObjectItem(item, "id");
                        if (id_obj) {
                            cJSON *id_str = cJSON_GetObjectItem(id_obj, "id");
                            if (id_str && cJSON_IsString(id_str))
                                strncpy(g_gateway_device_id, id_str->valuestring,
                                        sizeof(g_gateway_device_id) - 1);
                        }
                    }
                }
            }
        }
        cJSON_Delete(root);
        if (strlen(g_gateway_device_id) == 0) {
            printf("[历史数据] 未找到 GateWay 设备\n");
            return false;
        }
        printf("[历史数据] 设备 ID: %s\n", g_gateway_device_id);
    }

    // 映射传感器类型到 ThingsBoard 字段名
    const char *field = NULL;
    switch (sensor_type) {
    case SENSOR_TEMPERATURE:      field = "temperature";      break;
    case SENSOR_HUMIDITY:         field = "humidity";         break;
    case SENSOR_LIGHT:            field = "light_intensity";  break;
    case SENSOR_DISSOLVED_OXYGEN: field = "dissolved_oxygen"; break;
    case SENSOR_PH:               field = "ph";               break;
    case SENSOR_TURBIDITY:        field = "turbidity";        break;
    default: return false;
    }

    // 将日期字符串转为 epoch 毫秒（当天 00:00:00 到 23:59:59 UTC）
    struct tm tm_start = {0};
    sscanf(date_str, "%d-%d-%d", &tm_start.tm_year, &tm_start.tm_mon, &tm_start.tm_mday);
    tm_start.tm_year -= 1900;
    tm_start.tm_mon  -= 1;
    tm_start.tm_hour = 0;
    tm_start.tm_min  = 0;
    tm_start.tm_sec  = 0;
    time_t start_epoch = timegm(&tm_start);
    long long start_ts = (long long)start_epoch * 1000;
    long long end_ts   = start_ts + 24LL * 3600 * 1000 - 1;

    // 构建请求 URL
    char url[1024];
    char headers[2048];
    snprintf(url, sizeof(url),
             "%s/api/plugins/telemetry/DEVICE/%s/values/timeseries"
             "?keys=%s&startTs=%lld&endTs=%lld&agg=AVG&interval=3600000&limit=24",
             g_rest_config.server_url, g_gateway_device_id,
             field, start_ts, end_ts);
    snprintf(headers, sizeof(headers),
             "X-Authorization: Bearer %s\r\n"
             "Accept: application/json\r\n",
             g_rest_config.jwt_token);

    printf("[历史数据] 请求: %s %s\n", field, date_str);

    http_response_t *resp = http_get(url, headers, 15);
    if (!resp || resp->status_code != 200) {
        if (resp) {
            printf("[历史数据] HTTP %d\n", resp->status_code);
            http_response_free(resp);
        } else {
            printf("[历史数据] 请求失败\n");
        }
        return false;
    }

    if (!resp->body || resp->body_len == 0) {
        printf("[历史数据] 响应为空\n");
        http_response_free(resp);
        return false;
    }

    cJSON *root = cJSON_Parse(resp->body);
    http_response_free(resp);

    if (!root) {
        printf("[历史数据] JSON 解析失败\n");
        return false;
    }

    // 解析字段数组，写入本地 DB
    cJSON *arr = cJSON_GetObjectItem(root, field);
    int count = 0;
    if (arr && cJSON_IsArray(arr)) {
        int n = cJSON_GetArraySize(arr);
        for (int i = 0; i < n; i++) {
            cJSON *pt = cJSON_GetArrayItem(arr, i);
            if (!pt) continue;

            cJSON *ts_item = cJSON_GetObjectItem(pt, "ts");
            cJSON *val_item = cJSON_GetObjectItem(pt, "value");
            if (!ts_item || !val_item) continue;

            long long ts_ms = (long long)ts_item->valuedouble;
            float value;
            if (cJSON_IsNumber(val_item))
                value = (float)val_item->valuedouble;
            else if (cJSON_IsString(val_item))
                value = (float)atof(val_item->valuestring);
            else
                continue;

            // 跳过无效值
            if (!sensor_value_is_valid(value)) continue;

            // 将时间戳转为 date + hour_slot
            time_t t = (time_t)(ts_ms / 1000);
            struct tm *tm_info = gmtime(&t);
            char pt_date[11];
            strftime(pt_date, sizeof(pt_date), "%Y-%m-%d", tm_info);
            int hour_slot = get_data_index_by_hour(tm_info->tm_hour);

            update_sensor_data_at_time(sensor_type, value, -1.0f, -1.0f,
                                       pt_date, hour_slot, true);
            count++;
        }
    }

    cJSON_Delete(root);
    printf("[历史数据] %s 写入 %d 个数据点\n", field, count);
    return count > 0;
}

void tb_rest_set_fetch_interval(int seconds) {
    if (seconds > 0) {
        g_fetch_interval = seconds;
    }
}

rest_api_state_t tb_rest_get_state(void) {
    pthread_mutex_lock(&g_rest_api_mutex);
    rest_api_state_t state = g_rest_api_state;
    pthread_mutex_unlock(&g_rest_api_mutex);
    return state;
}

const char* tb_rest_get_state_string(void) {
    switch (tb_rest_get_state()) {
        case REST_API_IDLE: return "空闲";
        case REST_API_CONNECTING: return "连接中...";
        case REST_API_FETCHING: return "获取数据...";
        case REST_API_ERROR: return "错误";
        case REST_API_DISCONNECTED: return "断开连接";
        default: return "未知";
    }
}

time_t tb_rest_get_last_fetch_time(void) {
    return g_last_fetch_time;
}

void tb_rest_cleanup(void) {
    // 停止线程
    tb_rest_stop_thread();
    
    // 清空配置
    memset(&g_rest_config, 0, sizeof(tb_rest_config_t));
}

tb_rest_config_t* tb_rest_get_config(void) {
    return &g_rest_config;
}