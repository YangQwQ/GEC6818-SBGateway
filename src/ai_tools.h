// ai_tools.h — AI function calling 工具定义
#ifndef AI_TOOLS_H
#define AI_TOOLS_H

#include <stdbool.h>
#include <stddef.h>

// 工具处理函数签名
typedef bool (*ai_tool_fn_t)(const char *params_json, char *result, size_t result_size);

// 工具定义结构
typedef struct {
    const char *name;
    const char *description;
    const char *parameters_json;  // JSON Schema 字符串
    ai_tool_fn_t handler;
} ai_tool_definition_t;

const ai_tool_definition_t* ai_tools_get_all(void);
int ai_tools_get_count(void);
const ai_tool_definition_t* ai_tools_find(const char *name);

// 各工具处理函数
bool ai_tool_get_sensor_values(const char *params_json, char *result, size_t result_size);
bool ai_tool_get_historical_data(const char *params_json, char *result, size_t result_size);
bool ai_tool_get_switch_states(const char *params_json, char *result, size_t result_size);
bool ai_tool_control_switch(const char *params_json, char *result, size_t result_size);
bool ai_tool_get_camera_status(const char *params_json, char *result, size_t result_size);
bool ai_tool_list_all_devices(const char *params_json, char *result, size_t result_size);

// 构建 OpenAI function calling 的 tools 数组 JSON
int ai_tools_build_tool_defs_json(char *output, size_t output_size);

#endif
