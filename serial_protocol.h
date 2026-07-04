// serial_protocol.h - 统一串口数据协议（UART/蓝牙）
//
// 本模块定义了统一的 JSON 数据格式，用于：
//   1. 板子直连串口 (UART) 读取传感器数据
//   2. 蓝牙串口模块 (JDY BLE) 收发数据
//
// 报文格式说明：
//
// === 类型 1: 传感器数据上报 (设备 → 网关) ===
// {
//   "type": "data",
//   "ts": 1751571234,
//   "values": {
//     "temperature": 25.5,
//     "humidity": 68.0,
//     "light_intensity": 850.0,
//     "dissolved_oxygen": 7.2,
//     "ph": 7.0,
//     "turbidity": 12.5
//   }
// }
// 注: values 中只需包含有效的传感器字段，不需要全部 6 个都出现。
//     ts 为 Unix 时间戳（秒），可选（省略则使用接收时间）。
//
// === 类型 2: 控制指令 → 设备 ===
// 视频控制:
//   {"type":"ctrl","target":"video","cmd":"play"}
//   {"type":"ctrl","target":"video","cmd":"vol","value":80}
// 开关控制 (预留):
//   {"type":"ctrl","target":"switch","id":1,"state":true}
//
// === 类型 3: 状态/心跳 ===
//   {"type":"status","msg":"connected"}
//
// === 类型 4: 响应 (网关 → 外部) ===
//   {"type":"resp","ok":true,"msg":"ok"}

#ifndef SERIAL_PROTOCOL_H
#define SERIAL_PROTOCOL_H

#include "cjson/cJSON.h"
#include "ui_global.h"
#include <stdbool.h>
#include <time.h>

/*********************************** 消息类型 ***********************************/
typedef enum {
    SP_MSG_DATA    = 0,   // 传感器数据
    SP_MSG_CTRL    = 1,   // 控制指令
    SP_MSG_STATUS  = 2,   // 状态/心跳
    SP_MSG_RESP    = 3,   // 响应
    SP_MSG_UNKNOWN = -1   // 无法识别
} sp_msg_type_t;

/*********************************** 传感器数据解析结果 ***********************************/
#define SP_MAX_SENSOR_VALUES 6

typedef struct {
    sensor_type_t type;
    float value;
} sp_sensor_value_t;

typedef struct {
    time_t ts;                                  // 时间戳（0 表示未提供）
    sp_sensor_value_t values[SP_MAX_SENSOR_VALUES];
    int value_count;
} sp_sensor_data_t;

/*********************************** 控制指令解析结果 ***********************************/
typedef struct {
    char target[16];    // "video" / "switch"
    char cmd[16];       // 具体命令
    int  id;            // 开关 ID（switch 目标时有效）
    bool state;         // 开关状态（switch 目标时有效）
    int  value;         // 数值参数（vol / seek 等命令时有效）
} sp_ctrl_msg_t;

/*********************************** 状态/响应解析结果 ***********************************/
typedef struct {
    bool ok;
    char msg[128];
} sp_resp_msg_t;

/*********************************** API 函数 ***********************************/

// ─── 类型识别 ───

/** 从 JSON 字符串判断消息类型 */
static inline sp_msg_type_t sp_parse_type(const char *json_str) {
    if (!json_str || json_str[0] != '{') return SP_MSG_UNKNOWN;

    cJSON *root = cJSON_Parse(json_str);
    if (!root) return SP_MSG_UNKNOWN;

    sp_msg_type_t result = SP_MSG_UNKNOWN;
    cJSON *type = cJSON_GetObjectItem(root, "type");
    if (type && cJSON_IsString(type)) {
        const char *t = type->valuestring;
        if (strcmp(t, "data") == 0)      result = SP_MSG_DATA;
        else if (strcmp(t, "ctrl") == 0) result = SP_MSG_CTRL;
        else if (strcmp(t, "status") == 0) result = SP_MSG_STATUS;
        else if (strcmp(t, "resp") == 0)  result = SP_MSG_RESP;
    }

    cJSON_Delete(root);
    return result;
}

/** 判断一行文本是否为 JSON 格式（以 '{' 开头） */
static inline bool sp_is_json(const char *line) {
    if (!line) return false;
    // 跳过前导空白
    while (*line == ' ' || *line == '\t') line++;
    return (*line == '{');
}

// ─── 传感器数据解析 ───

/** 解析传感器数据 JSON → sp_sensor_data_t
 *  返回 true 表示解析成功（至少有一个有效值）
 */
static inline bool sp_parse_sensor_data(const char *json_str, sp_sensor_data_t *out) {
    if (!json_str || !out) return false;
    memset(out, 0, sizeof(*out));

    cJSON *root = cJSON_Parse(json_str);
    if (!root) return false;

    // 获取时间戳
    cJSON *ts = cJSON_GetObjectItem(root, "ts");
    if (ts && cJSON_IsNumber(ts)) {
        out->ts = (time_t)ts->valuedouble;
    }

    // 解析 values 对象
    cJSON *values = cJSON_GetObjectItem(root, "values");
    if (!values || !cJSON_IsObject(values)) {
        cJSON_Delete(root);
        return false;
    }

    // 传感器字段名 → sensor_type_t 映射
    static const struct {
        const char *name;
        sensor_type_t type;
    } field_map[] = {
        {"temperature",       SENSOR_TEMPERATURE},
        {"humidity",          SENSOR_HUMIDITY},
        {"light_intensity",   SENSOR_LIGHT},
        {"dissolved_oxygen",  SENSOR_DISSOLVED_OXYGEN},
        {"ph",                SENSOR_PH},
        {"turbidity",         SENSOR_TURBIDITY},
    };

    out->value_count = 0;
    for (int i = 0; i < 6 && out->value_count < SP_MAX_SENSOR_VALUES; i++) {
        cJSON *item = cJSON_GetObjectItem(values, field_map[i].name);
        if (item && cJSON_IsNumber(item)) {
            out->values[out->value_count].type  = field_map[i].type;
            out->values[out->value_count].value = (float)item->valuedouble;
            out->value_count++;
        }
    }

    cJSON_Delete(root);
    return (out->value_count > 0);
}

// ─── 控制指令解析 ───

/** 解析控制指令 JSON → sp_ctrl_msg_t
 *  返回 true 表示解析成功
 */
static inline bool sp_parse_ctrl(const char *json_str, sp_ctrl_msg_t *out) {
    if (!json_str || !out) return false;
    memset(out, 0, sizeof(*out));

    cJSON *root = cJSON_Parse(json_str);
    if (!root) return false;

    bool ok = false;

    cJSON *target = cJSON_GetObjectItem(root, "target");
    cJSON *cmd    = cJSON_GetObjectItem(root, "cmd");
    cJSON *id     = cJSON_GetObjectItem(root, "id");
    cJSON *state  = cJSON_GetObjectItem(root, "state");
    cJSON *value  = cJSON_GetObjectItem(root, "value");

    if (target && cJSON_IsString(target))
        strncpy(out->target, target->valuestring, sizeof(out->target) - 1);

    if (cmd && cJSON_IsString(cmd)) {
        strncpy(out->cmd, cmd->valuestring, sizeof(out->cmd) - 1);
        ok = true;
    }

    if (id && cJSON_IsNumber(id))
        out->id = id->valueint;

    if (state && cJSON_IsBool(state))
        out->state = (bool)state->valueint;
    else if (state && cJSON_IsNumber(state))
        out->state = (state->valueint != 0);

    if (value && cJSON_IsNumber(value))
        out->value = value->valueint;

    cJSON_Delete(root);
    return ok;
}

// ─── 状态解析 ───

static inline bool sp_parse_status(const char *json_str, sp_resp_msg_t *out) {
    if (!json_str || !out) return false;
    memset(out, 0, sizeof(*out));

    cJSON *root = cJSON_Parse(json_str);
    if (!root) return false;

    cJSON *msg = cJSON_GetObjectItem(root, "msg");
    if (msg && cJSON_IsString(msg))
        strncpy(out->msg, msg->valuestring, sizeof(out->msg) - 1);

    out->ok = true;

    cJSON *ok_item = cJSON_GetObjectItem(root, "ok");
    if (ok_item && cJSON_IsBool(ok_item))
        out->ok = (bool)ok_item->valueint;

    cJSON_Delete(root);
    return true;
}

// ─── 构建消息 ───

/** 构建传感器数据 JSON（调用方需 cJSON_free 返回的字符串） */
static inline char *sp_build_sensor_data(time_t ts, float temperature, float humidity,
                                          float light, float dissolved_oxygen,
                                          float ph, float turbidity) {
    cJSON *root = cJSON_CreateObject();
    cJSON_AddStringToObject(root, "type", "data");
    if (ts > 0) cJSON_AddNumberToObject(root, "ts", (double)ts);

    cJSON *values = cJSON_CreateObject();
    if (temperature      != INVALID_VALUE) cJSON_AddNumberToObject(values, "temperature",      temperature);
    if (humidity         != INVALID_VALUE) cJSON_AddNumberToObject(values, "humidity",         humidity);
    if (light            != INVALID_VALUE) cJSON_AddNumberToObject(values, "light_intensity",   light);
    if (dissolved_oxygen != INVALID_VALUE) cJSON_AddNumberToObject(values, "dissolved_oxygen", dissolved_oxygen);
    if (ph               != INVALID_VALUE) cJSON_AddNumberToObject(values, "ph",               ph);
    if (turbidity        != INVALID_VALUE) cJSON_AddNumberToObject(values, "turbidity",        turbidity);
    cJSON_AddItemToObject(root, "values", values);

    char *result = cJSON_PrintUnformatted(root);
    cJSON_Delete(root);
    return result;
}

/** 构建视频控制指令 JSON */
static inline char *sp_build_ctrl_video(const char *cmd, int value) {
    cJSON *root = cJSON_CreateObject();
    cJSON_AddStringToObject(root, "type", "ctrl");
    cJSON_AddStringToObject(root, "target", "video");
    cJSON_AddStringToObject(root, "cmd", cmd);
    if (value >= 0) cJSON_AddNumberToObject(root, "value", value);

    char *result = cJSON_PrintUnformatted(root);
    cJSON_Delete(root);
    return result;
}

/** 构建响应 JSON */
static inline char *sp_build_resp(bool ok, const char *msg) {
    cJSON *root = cJSON_CreateObject();
    cJSON_AddStringToObject(root, "type", "resp");
    cJSON_AddBoolToObject(root, "ok", ok);
    if (msg) cJSON_AddStringToObject(root, "msg", msg);

    char *result = cJSON_PrintUnformatted(root);
    cJSON_Delete(root);
    return result;
}

#endif // SERIAL_PROTOCOL_H
