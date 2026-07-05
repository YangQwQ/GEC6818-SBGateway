// ai_agent.c — OpenAI 兼容 API 客户端
#include "ai_agent.h"
#include "ai_tools.h"
#include "http_client.h"
#include "ui_queue_manager.h"
#include "cjson/cJSON.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <pthread.h>

// ─── 供应商映射 ───
static const ai_supplier_mapping_t g_suppliers[] = {
    {"DeepSeek",  "DeepSeek",  "deepseek-v4-flash",
     "https://api.deepseek.com/v1/chat/completions"},
    {"DouBao",    "DouBao",    "DouBao-lite",
     "https://ark.cn-beijing.volces.com/api/v3/chat/completions"},
    {"ChatGPT",   "ChatGPT",   "gpt-3.5-turbo",
     "https://api.openai.com/v1/chat/completions"},
    {"Moonshot",  "Moonshot",  "moonshot-v1-8k",
     "https://api.moonshot.cn/v1/chat/completions"},
    {"Zhipu",     "Zhipu",    "glm-4-flash",
     "https://open.bigmodel.cn/api/paas/v4/chat/completions"},
    {"Qwen",      "Qwen",     "qwen-turbo",
     "https://dashscope.aliyuncs.com/compatible-mode/v1/chat/completions"},
    {NULL, NULL, NULL, NULL}
};

const ai_supplier_mapping_t* ai_agent_get_suppliers(void) { return g_suppliers; }
int ai_agent_get_supplier_count(void) {
    int c = 0;
    while (g_suppliers[c].supplier) c++;
    return c;
}

const ai_supplier_mapping_t* ai_agent_find_supplier(const char *name) {
    if (!name) return NULL;
    for (int i = 0; i < ai_agent_get_supplier_count(); i++) {
        if (strcmp(g_suppliers[i].supplier, name) == 0) return &g_suppliers[i];
    }
    return NULL;
}

const char* ai_agent_get_model_for_supplier(const char *supplier) {
    const ai_supplier_mapping_t *m = ai_agent_find_supplier(supplier);
    return m ? m->default_model : "gpt-3.5-turbo";
}

// ─── 全局 Agent 实例 ───
ai_agent_t g_ai_agent = {0};

// ─── 生命周期 ───
bool ai_agent_init(config_manager_t *config) {
    memset(&g_ai_agent, 0, sizeof(g_ai_agent));
    g_ai_agent.timeout_sec = 30;
    g_ai_agent.initialized = true;
    return ai_agent_load_config(config);
}

void ai_agent_reset(void) {
    g_ai_agent.msg_count = 0;
    g_ai_agent.busy = false;
    memset(g_ai_agent.history, 0, sizeof(g_ai_agent.history));
}

bool ai_agent_load_config(config_manager_t *config) {
    if (!config) return false;

    // 读取 API Key
    char api_key[256];
    if (!config_read_string(config, "agent_api_key", api_key, sizeof(api_key))
        || strlen(api_key) == 0) {
        printf("AI Agent: API Key 未配置\n");
        return false;
    }
    strncpy(g_ai_agent.api_key, api_key, sizeof(g_ai_agent.api_key) - 1);

    // 读取供应商
    char supplier[32];
    if (!config_read_string(config, "agent_supplier", supplier, sizeof(supplier))) {
        strcpy(supplier, "DeepSeek");
    }
    strncpy(g_ai_agent.supplier, supplier, sizeof(g_ai_agent.supplier) - 1);

    // 查找模型
    const ai_supplier_mapping_t *m = ai_agent_find_supplier(supplier);
    if (m) {
        strncpy(g_ai_agent.model, m->default_model, sizeof(g_ai_agent.model) - 1);

        // 构建 API URL
        snprintf(g_ai_agent.api_url, sizeof(g_ai_agent.api_url), "%s", m->base_url);
    } else {
        strncpy(g_ai_agent.model, "gpt-3.5-turbo", sizeof(g_ai_agent.model) - 1);
        snprintf(g_ai_agent.api_url, sizeof(g_ai_agent.api_url),
                 "https://api.openai.com/v1/chat/completions");
    }

    printf("AI Agent 配置加载: supplier=%s model=%s url=%s\n",
           g_ai_agent.supplier, g_ai_agent.model, g_ai_agent.api_url);
    safe_add_log("AI配置: %s / %s\n", g_ai_agent.supplier, g_ai_agent.model);
    return true;
}

bool ai_agent_is_busy(void) {
    return g_ai_agent.busy;
}

// ─── 从 AI 回复中解析选项 ───
int ai_agent_parse_options(const char *text, char options[][AI_OPTION_TEXT_LEN], int max_options) {
    if (!text) return 0;

    const char *start = strstr(text, "<<<OPTIONS>>>");
    if (!start) return 0;

    start += 13; // skip "<<<OPTIONS>>>"
    const char *end = strstr(start, "<<<END>>>");
    if (!end) return 0;

    // 提取 JSON 数组
    char json_buf[2048];
    int json_len = end - start;
    if (json_len <= 0 || json_len >= (int)sizeof(json_buf)) return 0;
    memcpy(json_buf, start, json_len);
    json_buf[json_len] = '\0';

    // 去除首尾空白
    char *p = json_buf;
    while (*p == ' ' || *p == '\n' || *p == '\r') p++;
    char *e = p + strlen(p) - 1;
    while (e > p && (*e == ' ' || *e == '\n' || *e == '\r')) { *e = '\0'; e--; }

    cJSON *arr = cJSON_Parse(p);
    if (!arr || !cJSON_IsArray(arr)) {
        if (arr) cJSON_Delete(arr);
        return 0;
    }

    int count = 0;
    int arr_size = cJSON_GetArraySize(arr);
    for (int i = 0; i < arr_size && count < max_options; i++) {
        cJSON *item = cJSON_GetArrayItem(arr, i);
        if (!item) continue;
        cJSON *text_obj = cJSON_GetObjectItem(item, "text");
        if (text_obj && cJSON_IsString(text_obj)) {
            strncpy(options[count], text_obj->valuestring, AI_OPTION_TEXT_LEN - 1);
            options[count][AI_OPTION_TEXT_LEN - 1] = '\0';
            count++;
        }
    }

    cJSON_Delete(arr);
    return count;
}

// ─── 构建系统提示 ───
static int build_system_prompt(char *out, size_t out_size) {
    int pos = 0;
    pos += snprintf(out + pos, out_size - pos,
        "你是一个智能水产养殖网关助手。你可以查询传感器数据、历史记录、"
        "开关状态，提供数据分析以及控制开关设备。回答简洁友好。\n\n"
		"请勿使用 Markdown 语法、HTML 标签或其他富文本格式。\n"
		"需要展示表格数据时，请使用以下标记格式（列用 | 分隔，"
		"不需要加空格对齐，首行为表头）：\n"
		"[TABLE]\n"
		"列名1|列名2|列名3\n"
		"数据1|数据2|数据3\n"
		"[/TABLE]\n"
		"表格前后请各留一个空行，以便正常排版。\n"
        "在每次回复的最后，必须附加一个选项 JSON 块，格式如下：\n"
        "<<<OPTIONS>>>\n"
        "[{\"text\":\"选项1\",\"type\":\"affirmative\"},{\"text\":\"不了\",\"type\":\"negative\"}]\n"
        "<<<END>>>\n"
        "每个选项的 text 应该简洁明了（不超过 10 个中文字），type 为 affirmative（肯定/继续）"
        "或 negative（否定/结束）。选项数量不限，不要强行截断文字。\n"
        "必须包含至少一个 affirmative 和一个 negative 选项。\n\n"
        "当前可用的传感器：温度(°C)、湿度(%)、光照(Lux)、溶解氧(mg/L)、PH、浊度(NTU)。\n"
        "可控开关（虚拟）：电机电源、摄像头电源、温度传感器、湿度传感器、"
        "光照传感器、溶解氧传感器、PH传感器、浊度传感器。\n"
        "摄像头：Camera-01。");

    return pos;
}

// ─── 构建请求 JSON（使用 cJSON 正确转义）───
static char* build_chat_request_json(void) {
    cJSON *root = cJSON_CreateObject();
    if (!root) return NULL;

    cJSON_AddStringToObject(root, "model", g_ai_agent.model);

    // messages 数组
    cJSON *messages = cJSON_AddArrayToObject(root, "messages");

    // 系统消息
    char sys_prompt[2048];
    build_system_prompt(sys_prompt, sizeof(sys_prompt));
    cJSON *sys_msg = cJSON_CreateObject();
    cJSON_AddStringToObject(sys_msg, "role", "system");
    cJSON_AddStringToObject(sys_msg, "content", sys_prompt);
    cJSON_AddItemToArray(messages, sys_msg);

    // 对话历史
    for (int i = 0; i < g_ai_agent.msg_count; i++) {
        ai_conversation_msg_t *msg = &g_ai_agent.history[i];
        cJSON *m = cJSON_CreateObject();

        switch (msg->role) {
        case AI_MSG_USER:
            cJSON_AddStringToObject(m, "role", "user");
            cJSON_AddStringToObject(m, "content", msg->content);
            break;
        case AI_MSG_ASSISTANT:
            cJSON_AddStringToObject(m, "role", "assistant");
            if (msg->content[0]) {
                cJSON_AddStringToObject(m, "content", msg->content);
            }
            // 如果有 tool_calls，解析并附加到消息中
            if (msg->tool_calls_json[0]) {
                cJSON *tc = cJSON_Parse(msg->tool_calls_json);
                if (tc) {
                    cJSON_AddItemToObject(m, "tool_calls", tc);
                }
            }
            break;
        case AI_MSG_TOOL:
            cJSON_AddStringToObject(m, "role", "tool");
            cJSON_AddStringToObject(m, "tool_call_id", msg->tool_call_id);
            cJSON_AddStringToObject(m, "content", msg->content);
            break;
        default:
            cJSON_Delete(m);
            continue;
        }
        cJSON_AddItemToArray(messages, m);
    }

    // tools 定义
    char tools_json[4096];
    ai_tools_build_tool_defs_json(tools_json, sizeof(tools_json));
    cJSON *tools = cJSON_Parse(tools_json);
    if (tools) {
        cJSON_AddItemToObject(root, "tools", tools);
    }
    cJSON_AddStringToObject(root, "tool_choice", "auto");

    char *json_str = cJSON_PrintUnformatted(root);
    cJSON_Delete(root);

    // 校验并清理控制字符，防止 HTTP 400
    if (json_str) {
        int cleaned = 0;
        for (int i = 0; json_str[i]; i++) {
            unsigned char c = (unsigned char)json_str[i];
            if (c < 0x20 && c != '\n' && c != '\r' && c != '\t') {
                printf("[AI] JSON含控制字符 0x%02X 位于字节 %d (上下文: %.20s)，已替换\n",
                       c, i, json_str + (i > 10 ? i - 10 : 0));
                json_str[i] = ' ';  // 用空格替换控制字符
                cleaned++;
            }
        }
        if (cleaned > 0) {
            printf("[AI] JSON已清理 %d 个控制字符，最终长度=%d\n", cleaned, (int)strlen(json_str));
        } else {
            printf("[AI] JSON校验通过，长度=%d\n", (int)strlen(json_str));
        }
    }

    return json_str;  // 调用者负责 cJSON_free
}

// ─── 构建请求头 ───
static int build_auth_header(char *out, size_t out_size) {
    return snprintf(out, out_size,
        "Content-Type: application/json\r\n"
        "Authorization: Bearer %s\r\n", g_ai_agent.api_key);
}

// ─── 将工具结果加入对话历史 ───
static void add_tool_message(const char *call_id, const char *tool_name, const char *result) {
    if (g_ai_agent.msg_count >= AI_MAX_HISTORY) {
        // 移除最旧的非系统消息
        memmove(&g_ai_agent.history[0], &g_ai_agent.history[2],
                (AI_MAX_HISTORY - 2) * sizeof(ai_conversation_msg_t));
        g_ai_agent.msg_count -= 2;
    }

    ai_conversation_msg_t *msg = &g_ai_agent.history[g_ai_agent.msg_count++];
    memset(msg, 0, sizeof(*msg));
    msg->role = AI_MSG_TOOL;
    strncpy(msg->tool_call_id, call_id, AI_TOOL_CALL_ID_LEN - 1);
    strncpy(msg->tool_name, tool_name, sizeof(msg->tool_name) - 1);
    strncpy(msg->content, result, AI_MAX_TEXT - 1);
}

// ─── 核心：发送消息到 AI API ───

void ai_agent_process_message(const char *user_message) {
    if (!g_ai_agent.initialized || g_ai_agent.busy) {
        safe_add_log("AI: 未初始化或正忙\n");
        return;
    }

    if (!user_message || strlen(user_message) == 0) return;

    g_ai_agent.busy = true;
    safe_add_log("AI请求: %s\n", user_message);

    // 添加用户消息到历史
    if (g_ai_agent.msg_count >= AI_MAX_HISTORY) {
        memmove(&g_ai_agent.history[0], &g_ai_agent.history[2],
                (AI_MAX_HISTORY - 2) * sizeof(ai_conversation_msg_t));
        g_ai_agent.msg_count -= 2;
    }
    ai_conversation_msg_t *user_msg = &g_ai_agent.history[g_ai_agent.msg_count++];
    memset(user_msg, 0, sizeof(*user_msg));
    user_msg->role = AI_MSG_USER;
    strncpy(user_msg->content, user_message, AI_MAX_TEXT - 1);

    // 主循环：处理 AI 响应和可能的 tool calls
    int max_iter = 5;
    int iter;
    for (iter = 0; iter < max_iter; iter++) {
        // 构建请求（cJSON 自动转义特殊字符）
        char *request_body = build_chat_request_json();
        if (!request_body) {
            safe_add_log("AI: 无法构建请求\n");
            goto done;
        }

        char auth_header[1024];
        build_auth_header(auth_header, sizeof(auth_header));

        printf("AI请求[%d]: %s\n", iter, g_ai_agent.api_url);

        // 发送 HTTPS 请求
        http_response_t *resp = http_post_json(
            g_ai_agent.api_url, request_body, auth_header,
            g_ai_agent.timeout_sec);
        cJSON_free(request_body);

        if (!resp) {
            safe_add_log("AI API 请求失败: 网络错误\n");
            goto done;
        }

        if (resp->status_code != 200) {
            char err_buf[256];
            snprintf(err_buf, sizeof(err_buf),
                     "AI API 错误 (HTTP %d)", resp->status_code);
            if (resp->body && resp->body_len > 0 && resp->body_len < 200) {
                snprintf(err_buf + strlen(err_buf),
                         sizeof(err_buf) - strlen(err_buf),
                         ": %s", resp->body);
            }
            safe_add_log("%s\n", err_buf);
            printf("AI响应体: %s\n", resp->body ? resp->body : "(空)");
            http_response_free(resp);
            goto done;
        }

        // 解析响应
        cJSON *root = cJSON_Parse(resp->body);
        if (!root) {
            printf("[AI] JSON 解析失败, body: %.200s\n", resp->body ? resp->body : "(空)");
            safe_add_log("AI 响应解析失败\n");
            http_response_free(resp);
            goto done;
        }

        cJSON *choices = cJSON_GetObjectItem(root, "choices");
        if (!choices || !cJSON_IsArray(choices)) {
            cJSON_Delete(root);
            http_response_free(resp);
            safe_add_log("AI 响应格式错误\n");
            goto done;
        }

        cJSON *choice = cJSON_GetArrayItem(choices, 0);
        if (!choice) {
            cJSON_Delete(root);
            http_response_free(resp);
            goto done;
        }

        cJSON *message = cJSON_GetObjectItem(choice, "message");
        cJSON *content = cJSON_GetObjectItem(message, "content");
        cJSON *tool_calls = cJSON_GetObjectItem(message, "tool_calls");

        // 添加助手消息到历史
        if (g_ai_agent.msg_count < AI_MAX_HISTORY) {
            ai_conversation_msg_t *asst = &g_ai_agent.history[g_ai_agent.msg_count++];
            memset(asst, 0, sizeof(*asst));
            asst->role = AI_MSG_ASSISTANT;

            if (content && cJSON_IsString(content) && content->valuestring) {
                strncpy(asst->content, content->valuestring, AI_MAX_TEXT - 1);
            }

            // 保存 tool_calls JSON 到助手消息（下次请求需要）
            if (tool_calls && cJSON_IsArray(tool_calls) && cJSON_GetArraySize(tool_calls) > 0) {
                char *tc_str = cJSON_PrintUnformatted(tool_calls);
                if (tc_str) {
                    size_t tc_len = strlen(tc_str);
                    if (tc_len >= sizeof(asst->tool_calls_json)) {
                        printf("[AI] 警告: tool_calls_json 长度 %zu 超过缓冲区 %zu，将截断\n",
                               tc_len, sizeof(asst->tool_calls_json));
                    }
                    strncpy(asst->tool_calls_json, tc_str,
                            sizeof(asst->tool_calls_json) - 1);
                    asst->tool_calls_json[sizeof(asst->tool_calls_json) - 1] = '\0';
                    cJSON_free(tc_str);
                }
            }
        }

        // 处理 tool_calls
        if (tool_calls && cJSON_IsArray(tool_calls) && cJSON_GetArraySize(tool_calls) > 0) {
            int tc_count = cJSON_GetArraySize(tool_calls);
            safe_add_log("AI 请求执行 %d 个工具...\n", tc_count);

            for (int t = 0; t < tc_count; t++) {
                cJSON *tc = cJSON_GetArrayItem(tool_calls, t);
                cJSON *func = cJSON_GetObjectItem(tc, "function");
                cJSON *func_name = cJSON_GetObjectItem(func, "name");
                cJSON *func_args = cJSON_GetObjectItem(func, "arguments");
                cJSON *call_id = cJSON_GetObjectItem(tc, "id");

                if (!func_name || !call_id) continue;

                const ai_tool_definition_t *tool_def =
                    ai_tools_find(func_name->valuestring);

                char tool_result[2048] = {0};
                if (tool_def && tool_def->handler) {
                    // DeepSeek 可能返回 string 或 object 格式的 arguments
                    const char *args = "{}";
                    char *args_str = NULL;
                    if (func_args && cJSON_IsString(func_args)) {
                        args = func_args->valuestring;
                    } else if (func_args && cJSON_IsObject(func_args)) {
                        args_str = cJSON_PrintUnformatted(func_args);
                        args = args_str;
                    }
                    printf("AI tool call: %s(%s)\n", func_name->valuestring, args);
                    bool tool_ok = tool_def->handler(args, tool_result, sizeof(tool_result));
                    printf("AI tool result[%s]: ok=%d, result=%.200s\n",
                           func_name->valuestring, tool_ok, tool_result);
                    safe_add_log("工具[%s]: %s\n", func_name->valuestring,
                                 tool_ok ? "成功" : "失败");
                    if (args_str) free(args_str);
                } else {
                    snprintf(tool_result, sizeof(tool_result),
                             "{\"error\":\"未知工具: %s\"}", func_name->valuestring);
                }

                add_tool_message(call_id->valuestring,
                                 func_name->valuestring, tool_result);
            }

            cJSON_Delete(root);
            http_response_free(resp);
            continue;  // 继续循环，将工具结果发送给 AI
        }

        // 没有 tool_calls — 最终文本响应
        const char *raw_text = "";
        if (content && cJSON_IsString(content) && content->valuestring) {
            raw_text = content->valuestring;
        }

        // 解析选项
        char options[AI_MAX_OPTIONS][AI_OPTION_TEXT_LEN];
        memset(options, 0, sizeof(options));
        int opt_count = ai_agent_parse_options(raw_text, options, AI_MAX_OPTIONS);

        // 过滤 OPTIONS 块 — 显示时去掉 <<<OPTIONS>>>...<<<END>>>
        char final_text[AI_MAX_TEXT];
        const char *opt_start = strstr(raw_text, "<<<OPTIONS>>>");
        if (opt_start) {
            int display_len = opt_start - raw_text;
            if (display_len >= AI_MAX_TEXT) display_len = AI_MAX_TEXT - 1;
            memcpy(final_text, raw_text, display_len);
            final_text[display_len] = '\0';
            // 去掉末尾多余空白
            char *end = final_text + strlen(final_text) - 1;
            while (end >= final_text && (*end == '\n' || *end == '\r' || *end == ' ')) {
                *end = '\0'; end--;
            }
        } else {
            strncpy(final_text, raw_text, AI_MAX_TEXT - 1);
            final_text[AI_MAX_TEXT - 1] = '\0';
        }
        if (opt_count == 0) {
            // 默认选项
            strcpy(options[0], "查询传感器");
            strcpy(options[1], "控制开关");
            strcpy(options[2], "不用了");
            opt_count = 3;
        }

        // 通过 UI 队列推送响应
        ui_update_msg_t msg;
        memset(&msg, 0, sizeof(msg));
        msg.type = UI_UPDATE_AGENT_RESPONSE;
        strncpy(msg.agent_response, final_text, sizeof(msg.agent_response) - 1);
        msg.agent_option_count = opt_count;
        for (int i = 0; i < opt_count && i < AI_MAX_OPTIONS; i++) {
            strncpy(msg.agent_options[i], options[i],
                    sizeof(msg.agent_options[i]) - 1);
        }

        ui_update_queue_push(&msg);
        safe_add_log("AI: 响应完成 (%d 个选项)\n", opt_count);

        cJSON_Delete(root);
        http_response_free(resp);
        break;  // 完成
    }

    if (iter >= max_iter) {
        safe_add_log("AI: 达到最大轮次限制(%d)，强制结束\n", max_iter);
        ui_update_msg_t msg;
        memset(&msg, 0, sizeof(msg));
        msg.type = UI_UPDATE_AGENT_RESPONSE;
        strncpy(msg.agent_response, "抱歉，处理超时，请重试。", sizeof(msg.agent_response) - 1);
        strcpy(msg.agent_options[0], "重试");
        strcpy(msg.agent_options[1], "不用了");
        msg.agent_option_count = 2;
        ui_update_queue_push(&msg);
    }

done:
    g_ai_agent.busy = false;
}

// ─── 后台线程包装 ───
static void *ai_initial_thread(void *arg) {
    (void)arg;
    ai_agent_reset();  // 清空历史，开始新对话
    ai_agent_process_message("你好");
    return NULL;
}

void ai_agent_start_initial(void) {
    if (!g_ai_agent.initialized) {
        safe_add_log("AI: 未配置，请先保存 API Key 和供应商\n");
        return;
    }
    if (g_ai_agent.busy) {
        safe_add_log("AI: 正在处理中，请稍候\n");
        return;
    }

    pthread_t thread;
    int ret = pthread_create(&thread, NULL, ai_initial_thread, NULL);
    if (ret != 0) {
        safe_add_log("AI: 无法创建初始请求线程\n");
        return;
    }
    pthread_detach(thread);
    safe_add_log("AI: 正在连接并生成操作选项...\n");
}
