// ai_tools.c — AI function calling 工具实现
#include "ai_tools.h"
#include "device_registry.h"
#include "sensor_data_manager.h"
#include "rpc_queue_manager.h"
#include "cjson/cJSON.h"
#include <stdio.h>
#include <string.h>
#include <time.h>

// 传感器名称映射
static const char *sensor_type_names[] = {
    NULL, "temperature", "humidity", "light", "dissolved_oxygen", "ph", "turbidity"
};

// ─── 工具定义数组 ───

static const ai_tool_definition_t g_tools[] = {
    {
        "get_sensor_values",
        "查询指定传感器或所有传感器的当前数值",
        "{\"type\":\"object\",\"properties\":{\"sensor_name\":{\"type\":\"string\",\"description\":\"传感器名称(温度/湿度/光照/溶解氧/PH/浊度)，留空则查询所有\"}},\"additionalProperties\":false}",
        ai_tool_get_sensor_values
    },
    {
        "get_historical_data",
        "查询指定传感器在指定日期范围内的历史数据",
        "{\"type\":\"object\",\"properties\":{\"sensor_name\":{\"type\":\"string\",\"description\":\"传感器名称\"},\"date\":{\"type\":\"string\",\"description\":\"日期，格式YYYY-MM-DD\"}},\"required\":[\"sensor_name\",\"date\"],\"additionalProperties\":false}",
        ai_tool_get_historical_data
    },
    {
        "get_switch_states",
        "查询所有开关设备的当前状态",
        "{\"type\":\"object\",\"properties\":{},\"additionalProperties\":false}",
        ai_tool_get_switch_states
    },
    {
        "control_switch",
        "控制指定开关设备",
        "{\"type\":\"object\",\"properties\":{\"switch_name\":{\"type\":\"string\",\"description\":\"开关名称（电机电源/摄像头电源/温度传感器/湿度传感器/光照传感器/溶解氧传感器/PH传感器/浊度传感器）\"},\"value\":{\"type\":\"boolean\",\"description\":\"true为开，false为关\"}},\"required\":[\"switch_name\",\"value\"],\"additionalProperties\":false}",
        ai_tool_control_switch
    },
    {
        "get_camera_status",
        "查询摄像头设备状态",
        "{\"type\":\"object\",\"properties\":{},\"additionalProperties\":false}",
        ai_tool_get_camera_status
    },
    {
        "list_all_devices",
        "列出系统所有设备及其当前状态",
        "{\"type\":\"object\",\"properties\":{},\"additionalProperties\":false}",
        ai_tool_list_all_devices
    },
};

const ai_tool_definition_t* ai_tools_get_all(void) { return g_tools; }
int ai_tools_get_count(void) { return sizeof(g_tools) / sizeof(g_tools[0]); }

const ai_tool_definition_t* ai_tools_find(const char *name) {
    for (int i = 0; i < ai_tools_get_count(); i++) {
        if (strcmp(g_tools[i].name, name) == 0) return &g_tools[i];
    }
    return NULL;
}

// ─── 工具实现 ───

// 根据中文名获取 sensor_type
static int sensor_name_to_type(const char *name) {
    if (!name) return -1;
    if (strstr(name, "温度") || strcmp(name, "temperature") == 0) return SENSOR_TEMPERATURE;
    if (strstr(name, "湿度") || strcmp(name, "humidity") == 0) return SENSOR_HUMIDITY;
    if (strstr(name, "光照") || strcmp(name, "light") == 0) return SENSOR_LIGHT;
    if (strstr(name, "溶解氧") || strcmp(name, "dissolved_oxygen") == 0) return SENSOR_DISSOLVED_OXYGEN;
    if (strstr(name, "PH") || strstr(name, "ph") || strcmp(name, "ph") == 0) return SENSOR_PH;
    if (strstr(name, "浊度") || strcmp(name, "turbidity") == 0) return SENSOR_TURBIDITY;
    return -1;
}

bool ai_tool_get_sensor_values(const char *params_json, char *result, size_t result_size) {
    dev_reg_refresh();

    // 解析参数
    int target_type = -1;
    if (params_json && strlen(params_json) > 2) {
        cJSON *params = cJSON_Parse(params_json);
        if (params) {
            cJSON *name = cJSON_GetObjectItem(params, "sensor_name");
            if (name && cJSON_IsString(name)) {
                target_type = sensor_name_to_type(name->valuestring);
            }
            cJSON_Delete(params);
        }
    }

    int pos = 0;
    pos += snprintf(result + pos, result_size - pos, "{\"sensors\":[");

    bool first = true;
    int count = dev_reg_get_count();
    for (int i = 0; i < count; i++) {
        device_entry_t *d = dev_reg_get_by_index(i);
        if (d->type != DEV_TYPE_SENSOR) continue;
        if (target_type >= 0 && d->sensor_type_id != target_type) continue;

        pos += snprintf(result + pos, result_size - pos,
            "%s{\"name\":\"%s\",\"value\":\"%s\",\"online\":%s}",
            first ? "" : ",", d->name, d->current_value,
            d->is_online ? "true" : "false");
        first = false;
    }
    pos += snprintf(result + pos, result_size - pos, "]}");

    printf("AI工具: get_sensor_values → %s\n", result);
    return true;
}

bool ai_tool_get_historical_data(const char *params_json, char *result, size_t result_size) {
    if (!params_json) return false;

    cJSON *params = cJSON_Parse(params_json);
    if (!params) return false;

    cJSON *name = cJSON_GetObjectItem(params, "sensor_name");
    cJSON *date = cJSON_GetObjectItem(params, "date");

    int sensor_type = -1;
    char date_str[11] = {0};

    if (name && cJSON_IsString(name)) {
        sensor_type = sensor_name_to_type(name->valuestring);
    }
    if (date && cJSON_IsString(date)) {
        strncpy(date_str, date->valuestring, sizeof(date_str) - 1);
    }
    cJSON_Delete(params);

    if (sensor_type <= 0 || date_str[0] == '\0') {
        snprintf(result, result_size, "{\"error\":\"缺少必要参数(sensor_name, date)\"}");
        return false;
    }

    // 从 sensor_data_manager 获取图表数据
    float v1[DATA_POINTS_PER_DAY], v2[DATA_POINTS_PER_DAY], v3[DATA_POINTS_PER_DAY];
    get_chart_data_for_date(date_str, (sensor_type_t)sensor_type, v1, v2, v3);

    // 收集有效数据点（最多返回 13 个摘要点，避免响应过大）
    int pos = snprintf(result, result_size,
        "{\"sensor\":\"%s\",\"date\":\"%s\",\"data_points\":[",
        sensor_type_names[sensor_type] ? sensor_type_names[sensor_type] : "unknown", date_str);

    int point_count = 0;
    bool first = true;
    for (int h = 0; h < DATA_POINTS_PER_DAY && point_count < 13; h++) {
        if (v1[h] >= 0) {
            pos += snprintf(result + pos, result_size - pos,
                "%s{\"slot\":%d,\"value\":%.1f}", first ? "" : ",", h, v1[h]);
            first = false;
            point_count++;
        }
    }
    pos += snprintf(result + pos, result_size - pos, "]}");

    printf("AI工具: get_historical_data → %d data points\n", point_count);
    return true;
}

bool ai_tool_get_switch_states(const char *params_json, char *result, size_t result_size) {
    (void)params_json;
    rpc_get_all_switches_json(result, result_size);
    printf("AI工具: get_switch_states → %s\n", result);
    return true;
}

// 按中文名或键名匹配开关
static int switch_name_to_index(const char *name) {
    if (!name || name[0] == '\0') return -1;
    // 1. 精确匹配键名（如 "motor_power"）
    int idx = switch_key_to_index(name);
    if (idx >= 0) return idx;
    // 2. 精确匹配中文名（如 "电机电源"）
    for (int i = 0; i < SWITCH_COUNT; i++) {
        if (strcmp(name, g_switch_defs[i].name) == 0)
            return i;
    }
    // 3. 别名映射（常见缩写）
    if (strstr(name, "DO") || strstr(name, "do"))   return 5; // DO传感器 → 溶解氧
    if (strstr(name, "溶氧") || strstr(name, "溶解")) return 5;
    // 4. 中文名包含输入（如 "溶解氧" 匹配 "溶解氧传感器"）
    //    只做单向匹配，避免 "电源" 误匹配 "电机电源"
    for (int i = 0; i < SWITCH_COUNT; i++) {
        if (strstr(g_switch_defs[i].name, name))
            return i;
    }
    return -1;
}

bool ai_tool_control_switch(const char *params_json, char *result, size_t result_size) {
    safe_add_log("工具调用: control_switch\n");
    if (!params_json) {
        safe_add_log("工具错误: params_json 为空\n");
        return false;
    }

    printf("AI工具: control_switch 收到参数: %s\n", params_json);
    cJSON *params = cJSON_Parse(params_json);
    if (!params) {
        printf("AI工具: control_switch JSON解析失败: %s\n", params_json);
        safe_add_log("工具错误: JSON解析失败\n");
        snprintf(result, result_size, "{\"error\":\"参数JSON解析失败\"}");
        return false;
    }

    cJSON *name = cJSON_GetObjectItem(params, "switch_name");
    cJSON *value = cJSON_GetObjectItem(params, "value");

    if (!name || !cJSON_IsString(name) || !value) {
        printf("AI工具: control_switch 参数缺失 (name=%p, value=%p, isBool=%d)\n",
               (void*)name, (void*)value, value ? (int)cJSON_IsBool(value) : -1);
        safe_add_log("工具错误: 参数缺失 name=%p value=%p\n", (void*)name, (void*)value);
        cJSON_Delete(params);
        snprintf(result, result_size, "{\"error\":\"缺少必要参数(switch_name, value)\"}");
        return false;
    }

    const char *sw_name = name->valuestring;
    bool sw_state = cJSON_IsTrue(value);

    int sw_idx = switch_name_to_index(sw_name);

    if (sw_idx < 0) {
        printf("AI工具: control_switch 无效开关名: %s\n", sw_name);
        safe_add_log("工具错误: 无效开关名 '%s'\n", sw_name);
        snprintf(result, result_size, "{\"error\":\"无效的开关名称: %s\"}", sw_name);
        cJSON_Delete(params);
        return false;
    }

    const char *key = g_switch_defs[sw_idx].key;
    // dev_reg_set_switch_by_index 内部已调用 enqueue_rpc_message + mqtt_publish_all_switches
    dev_reg_set_switch_by_index(sw_idx, sw_state);

    printf("AI工具: control_switch raw='%s' → %s(%s) = %s\n",
           sw_name, g_switch_defs[sw_idx].name, key, sw_state ? "ON" : "OFF");
    safe_add_log("开关已设置: %s(%s) = %s\n", g_switch_defs[sw_idx].name, key, sw_state ? "ON" : "OFF");

    snprintf(result, result_size, "{\"success\":true,\"switch\":\"%s\",\"key\":\"%s\",\"value\":%s}",
             g_switch_defs[sw_idx].name, key, sw_state ? "true" : "false");
    cJSON_Delete(params);  // 必须在所有 valustring 引用之后释放
    return true;
}

bool ai_tool_get_camera_status(const char *params_json, char *result, size_t result_size) {
    (void)params_json;
    bool powered = dev_reg_get_camera_power();
    snprintf(result, result_size, "{\"camera\":\"Camera-01\",\"powered\":%s,\"status\":\"%s\"}",
             powered ? "true" : "false", powered ? "运行中" : "已关闭");
    printf("AI工具: get_camera_status → %s\n", result);
    return true;
}

bool ai_tool_list_all_devices(const char *params_json, char *result, size_t result_size) {
    (void)params_json;
    dev_reg_list_all_json(result, result_size);
    printf("AI工具: list_all_devices → done\n");
    return true;
}

// ─── 构建 OpenAI tools JSON ───

int ai_tools_build_tool_defs_json(char *output, size_t output_size) {
    int pos = 0;
    pos += snprintf(output + pos, output_size - pos, "[");
    for (int i = 0; i < ai_tools_get_count(); i++) {
        const ai_tool_definition_t *t = &g_tools[i];
        pos += snprintf(output + pos, output_size - pos,
            "%s{\"type\":\"function\",\"function\":{"
            "\"name\":\"%s\","
            "\"description\":\"%s\","
            "\"parameters\":%s"
            "}}",
            i > 0 ? "," : "",
            t->name, t->description, t->parameters_json);
    }
    pos += snprintf(output + pos, output_size - pos, "]");
    return pos;
}
