// ai_agent.h — OpenAI 兼容 API 的 AI Agent
#ifndef AI_AGENT_H
#define AI_AGENT_H

#include <stdbool.h>
#include <stddef.h>
#include "config_manager.h"

#define AI_MAX_HISTORY  20
#define AI_MAX_TEXT     2048
#define AI_TOOL_CALL_ID_LEN 64
#define AI_MAX_OPTIONS  10
#define AI_OPTION_TEXT_LEN 48

typedef enum {
    AI_MSG_SYSTEM = 0,
    AI_MSG_USER,
    AI_MSG_ASSISTANT,
    AI_MSG_TOOL
} ai_msg_role_t;

typedef struct {
    ai_msg_role_t role;
    char content[AI_MAX_TEXT];
    char tool_call_id[AI_TOOL_CALL_ID_LEN];
    char tool_name[64];
    char tool_args[512];
    // 仅 AI_MSG_ASSISTANT: 保存 tool_calls JSON 数组 (如 [{"id":"...","type":"function","function":{...}}])
    char tool_calls_json[2048];
} ai_conversation_msg_t;

// 供应商映射
typedef struct {
    const char *supplier;       // 配置键中使用的名称
    const char *display_name;   // UI 中显示
    const char *default_model;
    const char *base_url;
} ai_supplier_mapping_t;

typedef struct {
    bool initialized;
    bool busy;
    char api_key[256];
    char api_url[256];
    char supplier[32];
    char model[64];
    int  timeout_sec;
    ai_conversation_msg_t history[AI_MAX_HISTORY];
    int  msg_count;
} ai_agent_t;

extern ai_agent_t g_ai_agent;

bool ai_agent_init(config_manager_t *config);
void ai_agent_reset(void);
bool ai_agent_load_config(config_manager_t *config);

// 后台线程中运行 — 发送用户消息，处理 AI 响应并推入 UI 队列
void ai_agent_process_message(const char *user_message);

// 启动初始对话（保存配置后调用），在后台线程中运行
void ai_agent_start_initial(void);

bool ai_agent_is_busy(void);

// 供应商列表
const ai_supplier_mapping_t* ai_agent_get_suppliers(void);
int ai_agent_get_supplier_count(void);
const ai_supplier_mapping_t* ai_agent_find_supplier(const char *name);
const char* ai_agent_get_model_for_supplier(const char *supplier);

// 选项解析 — 从 AI 回复文本中提取 <<<OPTIONS>>> 块
int ai_agent_parse_options(const char *response_text,
                           char options[][AI_OPTION_TEXT_LEN], int max_options);

#endif
