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
    {SENSOR_TEMP_HUMI, "Sensor1", "temperature", "humidity", NULL},
    {SENSOR_PH,        "Sensor2", "ph",          NULL,       NULL},
    {SENSOR_ELEMENTS,  "Sensor3", "element1",    "element2", "element3"},
    {SENSOR_LIGHT,     "Sensor4", "light_intensity", NULL,   NULL},
    {SENSOR_PM25,      "Sensor5", "pm25",        NULL,       NULL},
    {SENSOR_CO2,       "Sensor6", "co2",         NULL,       NULL},
    {None, NULL, NULL, NULL, NULL} // 结束标记
};

// 从JSON数组中的第一个对象提取数值
static float extract_value_from_array(cJSON* array_item) {
    if (!array_item || !cJSON_IsArray(array_item)) {
        return -1.0f;
    }
    
    cJSON* first_item = cJSON_GetArrayItem(array_item, 0);
    if (!first_item) {
        return -1.0f;
    }
    
    cJSON* value_item = cJSON_GetObjectItem(first_item, "value");
    if (!value_item) {
        return -1.0f;
    }
    
    if (cJSON_IsNumber(value_item)) {
        return (float)value_item->valuedouble;
    } else if (cJSON_IsString(value_item)) {
        // 处理字符串形式的数值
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
    
    // 检查token
    if (!tb_rest_is_token_valid()) {
        printf("令牌无效，需要重新登录\n");
        return false;
    }
    
    // 构建URL - 获取设备ID
    char url[1024];
    snprintf(url, sizeof(url), 
             "%s/api/tenant/devices?deviceName=%s", 
             g_rest_config.server_url, device_name);
    
    // 设置请求头
    char headers[2048];
    snprintf(headers, sizeof(headers), 
             "X-Authorization: Bearer %s\r\n"
             "Accept: application/json\r\n",
             g_rest_config.jwt_token);
    
    // 发送GET请求
    http_response_t *response = http_get(url, headers, 10);
    
    if (!response) {
        printf("获取设备信息请求失败\n");
        return false;
    }
    
    if (response->status_code != 200) {
        printf("获取设备信息失败，状态码: %d\n", response->status_code);
        http_response_free(response);
        return false;
    }
    
    // 解析设备ID
    cJSON *root = cJSON_Parse(response->body);
    http_response_free(response);
    
    if (!root) {
        printf("解析设备信息失败\n");
        return false;
    }
    
    char device_id[128] = {0};
    
    // 从响应中提取设备ID
    // ThingsBoard返回的是一个对象，不是数组
    cJSON *id_obj = cJSON_GetObjectItem(root, "id");
    if (id_obj) {
        cJSON *id_str = cJSON_GetObjectItem(id_obj, "id");
        if (id_str && cJSON_IsString(id_str)) {
            strncpy(device_id, id_str->valuestring, sizeof(device_id) - 1);
        }
    }
    
    cJSON_Delete(root);
    
    if (strlen(device_id) == 0) {
        printf("未找到设备: %s\n", device_name);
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
    
    printf("遥测数据原始JSON: %s\n", response->body);
    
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
    telemetry->timestamp = time(NULL) * 1000; // 毫秒时间戳
    
    // 调试：打印所有可用字段
    printf("可用遥测字段:\n");
    cJSON *item = data_root->child;
    while (item) {
        printf("  %s\n", item->string);
        item = item->next;
    }
    
    // 检查各个传感器字段
    telemetry->temperature = extract_value_from_array(cJSON_GetObjectItem(data_root, "temperature"));
    telemetry->humidity = extract_value_from_array(cJSON_GetObjectItem(data_root, "humidity"));
    telemetry->ph = extract_value_from_array(cJSON_GetObjectItem(data_root, "ph"));
    telemetry->nitrogen = extract_value_from_array(cJSON_GetObjectItem(data_root, "element1"));
    telemetry->phosphorus = extract_value_from_array(cJSON_GetObjectItem(data_root, "element2"));
    telemetry->potassium = extract_value_from_array(cJSON_GetObjectItem(data_root, "element3"));
    telemetry->light = extract_value_from_array(cJSON_GetObjectItem(data_root, "light_intensity"));
    telemetry->pm25 = extract_value_from_array(cJSON_GetObjectItem(data_root, "pm25"));
    telemetry->co2 = extract_value_from_array(cJSON_GetObjectItem(data_root, "co2"));
    
    // 设置标志
    telemetry->has_temp_humi = (telemetry->temperature >= 0 && telemetry->humidity >= 0);
    telemetry->has_ph = (telemetry->ph >= 0);
    telemetry->has_elements = (telemetry->nitrogen >= 0 || telemetry->phosphorus >= 0 || telemetry->potassium >= 0);
    telemetry->has_light = (telemetry->light >= 0);
    telemetry->has_pm25 = (telemetry->pm25 >= 0);
    telemetry->has_co2 = (telemetry->co2 >= 0);
    
    printf("解析结果:\n");
    printf("  temperature: %.2f, humidity: %.2f\n", telemetry->temperature, telemetry->humidity);
    printf("  ph: %.2f\n", telemetry->ph);
    printf("  elements: N=%.2f, P=%.2f, K=%.2f\n", telemetry->nitrogen, telemetry->phosphorus, telemetry->potassium);
    printf("  light: %.2f, pm25: %.2f, co2: %.2f\n", telemetry->light, telemetry->pm25, telemetry->co2);
    
    cJSON_Delete(data_root);
    return true;
}

// 根据传感器类型处理数据并更新UI
static void process_and_update_sensor_data(sensor_type_t sensor_type, sensor_telemetry_t *telemetry) {
    if (!telemetry) return;
    
    float v1 = -1.0f, v2 = -1.0f, v3 = -1.0f;
    int32_t ui_v1 = 0, ui_v2 = 0, ui_v3 = 0;
    
    switch (sensor_type) {
        case SENSOR_TEMP_HUMI:
            if (telemetry->has_temp_humi) {
                v1 = telemetry->temperature;
                v2 = telemetry->humidity;
                ui_v1 = (int32_t)telemetry->temperature;
                ui_v2 = (int32_t)telemetry->humidity;
                // printf("温度湿度数据: %.1f°C, %.1f%%\n", v1, v2);
                // safe_add_log("温度湿度: %.1f°C, %.1f%%\n", v1, v2);
            }
            break;
            
        case SENSOR_PH:
            if (telemetry->has_ph) {
                v1 = telemetry->ph;
                ui_v1 = (int32_t)(telemetry->ph);
                // printf("PH数据: %.1f\n", v1);
                // safe_add_log("PH值: %.1f\n", v1);
            }
            break;
            
        case SENSOR_ELEMENTS:
            if (telemetry->has_elements) {
                v1 = telemetry->nitrogen;
                v2 = telemetry->phosphorus;
                v3 = telemetry->potassium;
                ui_v1 = (int32_t)telemetry->nitrogen;
                ui_v2 = (int32_t)telemetry->phosphorus;
                ui_v3 = (int32_t)telemetry->potassium;
                // printf("元素数据: N=%.1f, P=%.1f, K=%.1f\n", v1, v2, v3);
                // safe_add_log("元素含量: N=%.1f, P=%.1f, K=%.1f\n", v1, v2, v3);
            }
            break;
            
        case SENSOR_LIGHT:
            if (telemetry->has_light) {
                v1 = telemetry->light;
                ui_v1 = (int32_t)telemetry->light;
                // printf("光照数据: %.1f\n", v1);
                // safe_add_log("光照强度: %.1f\n", v1);
            }
            break;
            
        case SENSOR_PM25:
            if (telemetry->has_pm25) {
                v1 = telemetry->pm25;
                ui_v1 = (int32_t)telemetry->pm25;
                // printf("PM2.5数据: %.1f\n", v1);
                // safe_add_log("PM2.5浓度: %.1f\n", v1);
            }
            break;
            
        case SENSOR_CO2:
            if (telemetry->has_co2) {
                v1 = telemetry->co2;
                ui_v1 = (int32_t)telemetry->co2;
                // printf("CO2数据: %.1f\n", v1);
                // safe_add_log("CO2浓度: %.1f\n", v1);
            }
            break;
            
        default:
            break;
    }
    
    // 更新传感器数据管理器
    if (v1 >= 0 || v2 >= 0 || v3 >= 0) {
        update_sensor_data(sensor_type, v1, v2, v3);
    }
    
    // 使用线程安全的方式更新UI
    if (ui_v1 > 0 || ui_v2 > 0 || ui_v3 > 0) {
        safe_device_set_value(sensor_type, ui_v1, ui_v2, ui_v3);
        // printf("UI更新已排队: type=%d, v1=%d, v2=%d, v3=%d\n", 
        //        sensor_type, ui_v1, ui_v2, ui_v3);
    }
}

// REST API工作线程函数
static void* rest_api_worker_thread(void* arg) {
    printf("REST API线程启动 (线程ID: %lu)\n", pthread_self());
    
    pthread_mutex_lock(&g_rest_api_mutex);
    g_rest_api_state = REST_API_CONNECTING;
    pthread_mutex_unlock(&g_rest_api_mutex);
    
    // 初始登录
    if (!tb_rest_login()) {
        printf("REST API初始登录失败\n");
        pthread_mutex_lock(&g_rest_api_mutex);
        g_rest_api_state = REST_API_ERROR;
        pthread_mutex_unlock(&g_rest_api_mutex);
        return NULL;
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
        
        // 遍历所有传感器
        const sensor_field_mapping_t *mapping = sensor_mappings;
        bool any_success = false;
        
        while (mapping->sensor_type != None) {
            if (!g_rest_api_running) break;
            
            printf("获取设备数据: %s (类型: %d)\n", 
                   mapping->device_name, mapping->sensor_type);
            
            sensor_telemetry_t telemetry;
            memset(&telemetry, 0, sizeof(sensor_telemetry_t));
            
            if (safe_fetch_device_telemetry(mapping->device_name, &telemetry)) {
                process_and_update_sensor_data(mapping->sensor_type, &telemetry);
                any_success = true;
            }
            
            // 避免请求过快
            if (g_rest_api_running) {
                usleep(500000); // 500ms
            }
            
            mapping++;
        }
        
        if (any_success) {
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
    if (g_rest_api_thread != 0) {
        // 检查线程是否还在运行
        int kill_rc = pthread_kill(g_rest_api_thread, 0);
        if (kill_rc == 0) {
            printf("REST API线程已经在运行\n");
            return true;
        } else {
            printf("REST API线程已结束，重置状态\n");
            g_rest_api_thread = 0;
        }
    }
    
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
    
    // 等待线程结束（最多5秒）
    for (int i = 0; i < 50 && g_rest_api_thread != 0; i++) {
        usleep(100000); // 100ms
    }
    
    if (g_rest_api_thread != 0) {
        printf("强制取消REST API线程\n");
        pthread_cancel(g_rest_api_thread);
        g_rest_api_thread = 0;
    }
    
    printf("REST API线程已停止\n");
}

bool tb_rest_login(void) {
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
        return false;
    }
    
    if (response->status_code != 200) {
        printf("登录失败，状态码: %d\n", response->status_code);
        http_response_free(response);
        return false;
    }
    
    // 检查响应体
    if (!response->body || response->body_len == 0) {
        printf("登录响应为空\n");
        http_response_free(response);
        return false;
    }
    
    // 解析响应
    cJSON *root = cJSON_Parse(response->body);
    http_response_free(response);
    
    if (!root) {
        printf("解析登录响应失败\n");
        return false;
    }
    
    cJSON *token_item = cJSON_GetObjectItem(root, "token");
    if (!token_item || !cJSON_IsString(token_item)) {
        printf("未找到token字段\n");
        cJSON_Delete(root);
        return false;
    }
    
    // 保存token
    strncpy(g_rest_config.jwt_token, token_item->valuestring, 
            sizeof(g_rest_config.jwt_token) - 1);
    
    // 设置过期时间(当前时间 + 2小时)
    g_rest_config.token_expire_time = time(NULL) + 7200;
    
    printf("REST API登录成功，Token: %.20s...\n", g_rest_config.jwt_token);
    cJSON_Delete(root);
    return true;
}

bool tb_rest_is_token_valid(void) {
    if (strlen(g_rest_config.jwt_token) == 0) {
        return false;
    }
    
    // 检查是否过期(提前5分钟刷新)
    time_t now = time(NULL);
    if (now >= (g_rest_config.token_expire_time - 300)) {
        printf("令牌即将过期\n");
        return false;
    }
    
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
    
    const sensor_field_mapping_t *mapping = sensor_mappings;
    bool any_success = false;
    
    while (mapping->sensor_type != None) {
        sensor_telemetry_t telemetry;
        if (safe_fetch_device_telemetry(mapping->device_name, &telemetry)) {
            process_and_update_sensor_data(mapping->sensor_type, &telemetry);
            any_success = true;
        }
        mapping++;
    }
    
    pthread_mutex_unlock(&g_rest_api_mutex);
    return any_success;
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

void tb_rest_cleanup(void) {
    // 停止线程
    tb_rest_stop_thread();
    
    // 清空配置
    memset(&g_rest_config, 0, sizeof(tb_rest_config_t));
}

tb_rest_config_t* tb_rest_get_config(void) {
    return &g_rest_config;
}