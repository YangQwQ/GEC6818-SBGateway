// ui_events.c - UI事件处理模块
#include "../ai_agent.h"
#include "../config_manager.h"
#include "../device_manager.h"
#include "../mqtt_manager.h"
#include "../sensor_data_manager.h"
#include "../tb_rest_api.h"
#include "../ui_global.h"
#include "ui.h"
#include <ctype.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

/*********************************** 宏定义 ***********************************/
#define MAX_USERNAME_LEN 64
#define MAX_PASSWORD_LEN 64
#define MAX_USERS 10

// LineEdit 组件读写辅助宏
#define LINEEDIT_TEXT(c)     lv_textarea_get_text(ui_comp_get_child((c), UI_COMP_LINEEDIT_TEXTINPUT))
#define LINEEDIT_SET_TEXT(c, t) lv_textarea_set_text(ui_comp_get_child((c), UI_COMP_LINEEDIT_TEXTINPUT), (t))

/*********************************** 静态变量 ***********************************/
static bool Login = true; // true时表示在登录，否则在注册
extern config_manager_t *config;

static pthread_t g_ping_thread = 0;
static volatile bool g_ping_running = false;
static char g_ping_target[128] = "";

static lv_timer_t *mqtt_status_timer = NULL;
static lv_timer_t *fade_timer = NULL;

// 调试消息自动清除定时器
static lv_timer_t *g_debug_msg_timer = NULL;
static lv_timer_t *g_agent_msg_timer = NULL;

static void clear_debug_msg_cb(lv_timer_t *timer) {
  lv_label_set_text(ui_DebugMsgLabel, "");
  g_debug_msg_timer = NULL;
  lv_timer_del(timer);
}

static void clear_agent_msg_cb(lv_timer_t *timer) {
  lv_label_set_text(ui_AgentMsgLabel, "");
  g_agent_msg_timer = NULL;
  lv_timer_del(timer);
}

/*********************************** 静态函数声明 ***********************************/
// 用户管理
static int find_user_index(const char *username);
static int find_empty_user_slot(void);
static bool verify_user_password(const char *username, const char *password);
static bool save_new_user(const char *username, const char *password);
static void setMessage(char *str);

// MQTT配置
static void load_mqtt_config(void);
static void save_mqtt_config(void);
static void start_mqtt_status_timer(void);
static void stop_mqtt_status_timer(void);
static void mqtt_status_check_timer_cb(lv_timer_t *timer);

// AI配置
static void load_agent_config_to_ui(void);
static void load_rest_config_to_ui(void);
static void save_rest_config(void);

// Ping功能
static void wait_for_ping_thread(void);
static void *ping_thread_func(void *arg);
static int str_contains(const char *str, const char *substr);
static char *extract_time_from_ping(const char *ping_output);
static void update_ui_after_ping(lv_timer_t *timer);
static void reset_ping_button_color(lv_timer_t *timer);

// 动画处理
static void cleanup_fade_timer(void);
static void fade_out_complete_cb(lv_timer_t *timer);
static void fade_in_start_cb(lv_timer_t *timer);
static void fade_in_switch_cb(lv_timer_t *timer);
static void fade_out_switch_cb(lv_timer_t *timer);

/*********************************** 动画处理函数 ***********************************/
static void cleanup_fade_timer(void) {
  if (fade_timer) {
    lv_timer_del(fade_timer);
    fade_timer = NULL;
  }
}

static void fade_out_complete_cb(lv_timer_t *timer) {
  if (fade_timer == timer) {
    fade_timer = NULL;
  }

  lv_obj_add_flag(ui_PasswordConfirm, LV_OBJ_FLAG_HIDDEN);
  lv_timer_del(timer);
}

static void fade_in_start_cb(lv_timer_t *timer) {
  FadeInAni_Animation(ui_PasswordConfirm, 0);
  lv_timer_del(timer);
}

static void fade_in_switch_cb(lv_timer_t *timer) {
  FadeInAni_Animation(ui_PasswordConfirm, 0);
  lv_timer_del(timer);
}

static void fade_out_switch_cb(lv_timer_t *timer) {
  lv_obj_add_flag(ui_PasswordConfirm, LV_OBJ_FLAG_HIDDEN);
  lv_timer_del(timer);
}

/*********************************** 用户管理函数 ***********************************/
static int find_user_index(const char *username) {
  for (int i = 0; i < MAX_USERS; i++) {
    char key[32] = {0};
    sprintf(key, "username_%d", i);

    char stored_username[MAX_USERNAME_LEN] = {0};
    if (config_read_string(config, key, stored_username, MAX_USERNAME_LEN)) {
      if (strcmp(stored_username, username) == 0) {
        return i;
      }
    }
  }
  return -1;
}

static int find_empty_user_slot(void) {
  for (int i = 0; i < MAX_USERS; i++) {
    char key[32] = {0};
    sprintf(key, "username_%d", i);

    char stored_username[MAX_USERNAME_LEN] = {0};
    if (!config_read_string(config, key, stored_username, MAX_USERNAME_LEN) || strlen(stored_username) == 0) {
      return i;
    }
  }
  return -1;
}

static bool verify_user_password(const char *username, const char *password) {
  int user_index = find_user_index(username);
  if (user_index == -1) {
    return false;
  }

  char key[32] = {0};
  sprintf(key, "password_%d", user_index);

  char stored_password[MAX_PASSWORD_LEN] = {0};
  if (config_read_string(config, key, stored_password, MAX_PASSWORD_LEN)) {
    return (strcmp(stored_password, password) == 0);
  }

  return false;
}

static bool save_new_user(const char *username, const char *password) {
  int empty_slot = find_empty_user_slot();
  if (empty_slot == -1) {
    return false;
  }

  char username_key[32] = {0};
  sprintf(username_key, "username_%d", empty_slot);
  config_write_string(config, username_key, username);

  char password_key[32] = {0};
  sprintf(password_key, "password_%d", empty_slot);
  config_write_string(config, password_key, password);

  return config_save(config);
}

static void setMessage(char *str) {
  lv_label_set_text(ui_MsgLabel, str);
  lv_obj_remove_flag(ui_MsgWIndowShade, LV_OBJ_FLAG_HIDDEN);
}

/*********************************** UI事件回调 ***********************************/
void LoginSwitchBtnClick(lv_event_t *e) {
  Login = !Login;
  if (Login) {
    lv_label_set_text(ui_LoginSwitchBtnLabel, "注册");
    lv_label_set_text(ui_LoginConfirmBtnLabel, "登录");

    if (lv_obj_has_flag(ui_PasswordConfirm, LV_OBJ_FLAG_HIDDEN) == false) {
      FadeOutAni_Animation(ui_PasswordConfirm, 0);
      lv_timer_t *timer = lv_timer_create(fade_out_switch_cb, 500, NULL);
      lv_timer_set_repeat_count(timer, 1);
    }

    LINEEDIT_SET_TEXT(ui_PasswordConfirm, "");

  } else {
    lv_label_set_text(ui_LoginSwitchBtnLabel, "登录");
    lv_label_set_text(ui_LoginConfirmBtnLabel, "注册");

    lv_obj_remove_flag(ui_PasswordConfirm, LV_OBJ_FLAG_HIDDEN);
    lv_obj_set_style_opa(ui_PasswordConfirm, LV_OPA_TRANSP, 0);

    lv_timer_t *timer = lv_timer_create(fade_in_switch_cb, 10, NULL);
    lv_timer_set_repeat_count(timer, 1);
    lv_label_set_text(ui_MsgLabel, "");
  }
}

void LoginConfirmBtnClick(lv_event_t *e) {
  const char *InputUserName = LINEEDIT_TEXT(ui_Username);
  const char *InputPassword = LINEEDIT_TEXT(ui_Password);

  if (strlen(InputUserName) == 0 || strlen(InputPassword) == 0) {
    setMessage("帐户或密码为空");
    return;
  }

  if (Login) {
    if (verify_user_password(InputUserName, InputPassword)) {
      lv_scr_load_anim(ui_MainPage, LV_SCR_LOAD_ANIM_MOVE_TOP, 300, 0, false);
      load_mqtt_config();
      load_agent_config_to_ui();
      load_rest_config_to_ui();
    } else {
      if (find_user_index(InputUserName) == -1) {
        setMessage("帐户不存在");
      } else {
        setMessage("帐户或密码错误");
      }
    }
  } else {
    const char *RetypePassword = LINEEDIT_TEXT(ui_PasswordConfirm);

    if (find_user_index(InputUserName) != -1) {
      setMessage("帐户已存在");
      return;
    }

    if (strcmp(RetypePassword, InputPassword) != 0) {
      setMessage("两次输入的密码不一致");
      return;
    }

    if (strlen(InputPassword) < 6) {
      setMessage("密码至少需要6位");
      return;
    }

    if (save_new_user(InputUserName, InputPassword)) {
      setMessage("注册成功");

      LINEEDIT_SET_TEXT(ui_Username, "");
      LINEEDIT_SET_TEXT(ui_Password, "");
      LINEEDIT_SET_TEXT(ui_PasswordConfirm, "");

      Login = true;
      lv_label_set_text(ui_LoginSwitchBtnLabel, "注册");
      lv_label_set_text(ui_LoginConfirmBtnLabel, "登录");

      if (lv_obj_has_flag(ui_PasswordConfirm, LV_OBJ_FLAG_HIDDEN) == false) {
        FadeOutAni_Animation(ui_PasswordConfirm, 0);
        lv_timer_t *timer = lv_timer_create(fade_out_switch_cb, 500, NULL);
        lv_timer_set_repeat_count(timer, 1);
      }
    } else {
      setMessage("注册失败，用户槽位已满");
    }
  }
}

// 在退出应用或返回登录页面时清理资源 - 登出按钮函数
void OnReturnToLoginClick(lv_event_t *e) {
  add_log("用户登出，停止MQTT连接...\n");

  // 停止状态检查定时器
  //   stop_mqtt_status_timer();

  // 停止ping线程
  //   wait_for_ping_thread();

  // 重置连接按钮状态
  lv_obj_set_style_bg_color(ui_MqttConnectBtn, lv_color_hex(0x0000FF), LV_PART_MAIN);

  // 清除ping状态
  lv_label_set_text(ui_PingMsgLabel, "");

  lv_textarea_set_text(ui_LogDisplayer, "");
  add_log("已退出登录\n");
}

/*********************************** MQTT配置函数 ***********************************/
static void load_mqtt_config(void) {
  if (!config) {
    add_log("配置管理器未初始化\n");
    return;
  }

  char buffer[256];

  if (config_read_string(config, "mqtt_server", buffer, sizeof(buffer))) {
    LINEEDIT_SET_TEXT(ui_MqttServer, buffer);
  } else {
    LINEEDIT_SET_TEXT(ui_MqttServer, "");
  }

  int port = 0;
  if (config_read_int(config, "mqtt_port", &port)) {
    char port_str[16];
    sprintf(port_str, "%d", port);
    LINEEDIT_SET_TEXT(ui_MqttPort, port_str);
  } else {
    LINEEDIT_SET_TEXT(ui_MqttPort, "1883");
  }

  if (config_read_string(config, "mqtt_gateway_id", buffer, sizeof(buffer))) {
    LINEEDIT_SET_TEXT(ui_MqttGatewayID, buffer);
  } else {
    LINEEDIT_SET_TEXT(ui_MqttGatewayID, "");
  }

  if (config_read_string(config, "mqtt_gateway_token", buffer, sizeof(buffer))) {
    LINEEDIT_SET_TEXT(ui_MqttGatewayToken, buffer);
  } else {
    LINEEDIT_SET_TEXT(ui_MqttGatewayToken, "");
  }

  if (config_read_string(config, "mqtt_topic", buffer, sizeof(buffer))) {
    LINEEDIT_SET_TEXT(ui_MqttGatewayTopic, buffer);
  } else {
    LINEEDIT_SET_TEXT(ui_MqttGatewayTopic, "v1/gateway/telemetry");
  }
}

// 从 config.db 读取 AI 配置并填回 UI 输入框
static void load_agent_config_to_ui(void) {
  if (!config) return;

  char buffer[256];

  // 读 API Key 并填入 LineEdit
  if (config_read_string(config, "agent_api_key", buffer, sizeof(buffer))
      && strlen(buffer) > 0) {
    LINEEDIT_SET_TEXT(ui_ApiKey, buffer);
  }

  // 读供应商并选中下拉框对应选项
  if (config_read_string(config, "agent_supplier", buffer, sizeof(buffer))
      && strlen(buffer) > 0) {
    // 遍历下拉选项 (选项用 \n 分隔)，找到匹配的索引
    const char *opts = lv_dropdown_get_options(ui_SupplierDropdown);
    if (opts) {
      int idx = 0;
      const char *p = opts;
      while (*p) {
        // 提取当前选项
        const char *end = strchr(p, '\n');
        int len = end ? (int)(end - p) : (int)strlen(p);
        if (len > 0 && strncmp(p, buffer, len) == 0 && (int)strlen(buffer) == len) {
          lv_dropdown_set_selected(ui_SupplierDropdown, idx);
          break;
        }
        idx++;
        if (end) p = end + 1; else break;
      }
    }
  }
}

// 从 config.db 读取 REST API 配置并填回 UI 输入框
static void load_rest_config_to_ui(void) {
  if (!config) return;

  char buffer[256];

  if (config_read_string(config, "rest_server_url", buffer, sizeof(buffer)) && strlen(buffer) > 0) {
    LINEEDIT_SET_TEXT(ui_RestServer, buffer);
  } else {
    LINEEDIT_SET_TEXT(ui_RestServer, "https://thingsboard.cloud");
  }

  if (config_read_string(config, "rest_username", buffer, sizeof(buffer)) && strlen(buffer) > 0) {
    LINEEDIT_SET_TEXT(ui_RestUsername, buffer);
  } else {
    LINEEDIT_SET_TEXT(ui_RestUsername, "");
  }

  if (config_read_string(config, "rest_password", buffer, sizeof(buffer)) && strlen(buffer) > 0) {
    LINEEDIT_SET_TEXT(ui_RestPassword, buffer);
  } else {
    LINEEDIT_SET_TEXT(ui_RestPassword, "");
  }

  int interval = 300;
  config_read_int(config, "data_fetch_interval", &interval);
  char interval_str[16];
  snprintf(interval_str, sizeof(interval_str), "%d", interval);
  LINEEDIT_SET_TEXT(ui_RestFetchInterval, interval_str);
}

static void save_mqtt_config(void) {
  if (!config) {
    add_log("配置管理器未初始化\n");
    return;
  }

  const char *server = LINEEDIT_TEXT(ui_MqttServer);
  config_write_string(config, "mqtt_server", server);

  const char *port = LINEEDIT_TEXT(ui_MqttPort);
  int port_int = atoi(port);
  config_write_int(config, "mqtt_port", port_int);

  const char *gateway_id = LINEEDIT_TEXT(ui_MqttGatewayID);
  config_write_string(config, "mqtt_gateway_id", gateway_id);

  const char *gateway_token = LINEEDIT_TEXT(ui_MqttGatewayToken);
  config_write_string(config, "mqtt_gateway_token", gateway_token);

  const char *topic = LINEEDIT_TEXT(ui_MqttGatewayTopic);
  config_write_string(config, "mqtt_topic", topic);

  if (config_save(config)) {
    add_log("MQTT配置保存成功\n");
  } else {
    add_log("MQTT配置保存失败\n");
  }
}

static void save_rest_config(void) {
  if (!config) {
    add_log("配置管理器未初始化\n");
    return;
  }

  config_write_string(config, "rest_server_url", LINEEDIT_TEXT(ui_RestServer));
  config_write_string(config, "rest_username", LINEEDIT_TEXT(ui_RestUsername));
  config_write_string(config, "rest_password", LINEEDIT_TEXT(ui_RestPassword));

  const char *interval_str = LINEEDIT_TEXT(ui_RestFetchInterval);
  int interval = atoi(interval_str);
  if (interval < 10) interval = 10;
  config_write_int(config, "data_fetch_interval", interval);

  if (config_save(config)) {
    add_log("REST API 配置保存成功\n");
  } else {
    add_log("REST API 配置保存失败\n");
  }
}

/*********************************** MQTT状态定时器 ***********************************/
static void mqtt_status_check_timer_cb(lv_timer_t *timer) {
  mqtt_state_t state = mqtt_get_connection_state();
  lv_obj_t *btn = ui_MqttConnectBtn;

  switch (state) {
  case MQTT_STATE_CONNECTED:
    lv_obj_set_style_bg_color(btn, lv_color_hex(0x00FF00), LV_PART_MAIN);
    break;
  case MQTT_STATE_CONNECTING:
    lv_obj_set_style_bg_color(btn, lv_color_hex(0x0000FF), LV_PART_MAIN);
    break;
  case MQTT_STATE_ERROR:
  case MQTT_STATE_DISCONNECTED:
    lv_obj_set_style_bg_color(btn, lv_color_hex(0x0000FF), LV_PART_MAIN);
    break;
  }
}

static void start_mqtt_status_timer(void) {
  if (mqtt_status_timer == NULL) {
    mqtt_status_timer = lv_timer_create(mqtt_status_check_timer_cb, 1000, NULL);
  }
}

static void stop_mqtt_status_timer(void) {
  if (mqtt_status_timer) {
    lv_timer_del(mqtt_status_timer);
    mqtt_status_timer = NULL;
  }
}

/*********************************** MQTT相关事件 ***********************************/
void OnCfgSwBtnClick(lv_event_t *e) {
  (void)e;
  // 面板可见性已由 ui_event_CfgSwBtn 切换，这里只更新标签文字
  if (!lv_obj_has_flag(ui_RestCfgContainer, LV_OBJ_FLAG_HIDDEN)) {
    lv_label_set_text(ui_MqttCfgLabel, "REST 配置");
    lv_label_set_text(ui_MqttConnectBtnLabel, "连接REST");
  } else {
    lv_label_set_text(ui_MqttCfgLabel, "MQTT 配置");
    lv_label_set_text(ui_MqttConnectBtnLabel, "连接MQTT");
  }
}

void OnSaveMqttConfigBtnClick(lv_event_t *e) {
  // 根据当前可见的配置面板决定保存哪个
  if (!lv_obj_has_flag(ui_RestCfgContainer, LV_OBJ_FLAG_HIDDEN)) {
    save_rest_config();
  } else {
    save_mqtt_config();
  }
}

void OnConnectMqttBtnClick(lv_event_t *e) {
  // === 尝试 MQTT 连接 ===
  mqtt_state_t state = mqtt_get_connection_state();

  if (state == MQTT_STATE_CONNECTED) {
    lv_obj_set_style_bg_color(ui_MqttConnectBtn, lv_color_hex(0x00FF00), LV_PART_MAIN);
  } else if (state != MQTT_STATE_CONNECTING) {
    load_mqtt_config();

    if (mqtt_start_connection()) {
      lv_obj_set_style_bg_color(ui_MqttConnectBtn, lv_color_hex(0x0000FF), LV_PART_MAIN);
      add_log("正在连接MQTT...\n");
      start_mqtt_status_timer();
    } else {
      lv_obj_set_style_bg_color(ui_MqttConnectBtn, lv_color_hex(0xFF0000), LV_PART_MAIN);
      add_log("MQTT连接启动失败\n");
    }
  }

  // === 尝试 REST API 连接 ===
  tb_rest_stop_thread();

  const char *url = LINEEDIT_TEXT(ui_RestServer);
  const char *user = LINEEDIT_TEXT(ui_RestUsername);
  const char *pass = LINEEDIT_TEXT(ui_RestPassword);

  if (strlen(url) == 0 || strlen(user) == 0 || strlen(pass) == 0) {
    add_log("REST API: 配置不完整，跳过\n");
  } else if (tb_rest_init(url, user, pass)) {
    if (tb_rest_login()) {
      add_log("REST API 连接成功\n");

      const char *interval_str = LINEEDIT_TEXT(ui_RestFetchInterval);
      int interval = atoi(interval_str);
      if (interval < 10) interval = 10;

      if (tb_rest_start_thread(interval)) {
        add_log("REST API 数据获取已启动\n");
      }
    } else {
      add_log("REST API 登录失败，请检查服务器地址和凭据\n");
    }
  } else {
    add_log("REST API 初始化失败\n");
  }
}

/*********************************** Agent配置事件 ***********************************/
// Agent 连接测试 —— 后台 ping 供应商 API 主机，通过 timer 更新 ui_AgentMsgLabel
typedef struct {
  bool success;
  char message[64];
} agent_test_result_t;

static void agent_test_update_ui(lv_timer_t *timer)
{
  agent_test_result_t *r = (agent_test_result_t *)timer->user_data;
  if (r) {
    lv_label_set_text(ui_AgentMsgLabel, r->message);
    if (font) lv_obj_set_style_text_font(ui_AgentMsgLabel, font, 0);
    // 3 秒后清除
    if (g_agent_msg_timer) lv_timer_del(g_agent_msg_timer);
    g_agent_msg_timer = lv_timer_create(clear_agent_msg_cb, 3000, NULL);
    lv_timer_set_repeat_count(g_agent_msg_timer, 1);
    free(r);
  }
  lv_timer_del(timer);
}

static void *agent_test_thread_func(void *arg)
{
  char *host = (char *)arg;
  agent_test_result_t *result = (agent_test_result_t *)malloc(sizeof(agent_test_result_t));
  if (!result) return NULL;

  char cmd[256];
  snprintf(cmd, sizeof(cmd), "ping -c 1 -W 2 %s 2>&1", host);
  FILE *fp = popen(cmd, "r");
  bool ok = false;

  if (fp) {
    char buf[512];
    char output[1024] = {0};
    while (fgets(buf, sizeof(buf), fp)) {
      strncat(output, buf, sizeof(output) - strlen(output) - 1);
    }
    pclose(fp);
    if (strstr(output, "bytes from") || strstr(output, "ttl=") || strstr(output, "time="))
      ok = true;
  }

  result->success = ok;
  if (ok)
    snprintf(result->message, sizeof(result->message), "已连接");
  else
    snprintf(result->message, sizeof(result->message), "连接失败");

  lv_timer_create(agent_test_update_ui, 0, result);
  free(host);
  return NULL;
}

void OnAgentCfgSaveBtnClick(lv_event_t *e) {
  (void)e;
  if (!config) {
    add_log("AI配置: 配置管理器未初始化\n");
    return;
  }

  // 保存 API Key
  const char *api_key = LINEEDIT_TEXT(ui_ApiKey);
  config_write_string(config, "agent_api_key", api_key);

  // 保存供应商
  char supplier_buf[32] = {0};
  lv_dropdown_get_selected_str(ui_SupplierDropdown, supplier_buf, sizeof(supplier_buf));
  config_write_string(config, "agent_supplier", supplier_buf);

  // 根据供应商确定默认模型并保存
  const char *model = ai_agent_get_model_for_supplier(supplier_buf);
  config_write_string(config, "agent_model", model);

  if (config_save(config)) {
    safe_add_log("AI配置已保存: %s / %s\n", supplier_buf, model);
    // 重新加载 AI Agent 配置
    ai_agent_load_config(config);
    // 确认 UI 已同步
    load_agent_config_to_ui();

    // 显示测试状态
    lv_label_set_text(ui_AgentMsgLabel, "测试中...");
    if (font) lv_obj_set_style_text_font(ui_AgentMsgLabel, font, 0);

    // 后台 ping 供应商主机
    const ai_supplier_mapping_t *sup = ai_agent_find_supplier(supplier_buf);
    if (sup && sup->base_url) {
      // 从 URL 中提取主机名（https://host/path → host）
      const char *start = strstr(sup->base_url, "://");
      start = start ? start + 3 : sup->base_url;
      char host[128] = {0};
      int i = 0;
      while (start[i] && start[i] != '/' && start[i] != ':' && i < 127) {
        host[i] = start[i];
        i++;
      }
      host[i] = '\0';

      char *host_copy = strdup(host);
      if (host_copy) {
        pthread_t tid;
        if (pthread_create(&tid, NULL, agent_test_thread_func, host_copy) == 0)
          pthread_detach(tid);
        else
          free(host_copy);
      }
    } else {
      lv_label_set_text(ui_AgentMsgLabel, "未知供应商");
      if (font) lv_obj_set_style_text_font(ui_AgentMsgLabel, font, 0);
      if (g_agent_msg_timer) lv_timer_del(g_agent_msg_timer);
      g_agent_msg_timer = lv_timer_create(clear_agent_msg_cb, 3000, NULL);
      lv_timer_set_repeat_count(g_agent_msg_timer, 1);
    }

    // 自动连接 AI 生成初始操作选项
    ai_agent_start_initial();
  } else {
    lv_label_set_text(ui_AgentMsgLabel, "保存失败");
    if (font) lv_obj_set_style_text_font(ui_AgentMsgLabel, font, 0);
    if (g_agent_msg_timer) lv_timer_del(g_agent_msg_timer);
    g_agent_msg_timer = lv_timer_create(clear_agent_msg_cb, 3000, NULL);
    lv_timer_set_repeat_count(g_agent_msg_timer, 1);
    safe_add_log("AI配置保存失败\n");
  }
}

/*********************************** Ping相关函数 ***********************************/
static void wait_for_ping_thread(void) {
  if (g_ping_thread != 0) {
    pthread_cancel(g_ping_thread);

    struct timespec timeout;
    clock_gettime(CLOCK_REALTIME, &timeout);
    timeout.tv_sec += 1;

    pthread_timedjoin_np(g_ping_thread, NULL, &timeout);

    g_ping_thread = 0;
    g_ping_running = false;
  }
}

static int str_contains(const char *str, const char *substr) {
  if (!str || !substr)
    return 0;

  char str_lower[1024];
  char substr_lower[256];

  strncpy(str_lower, str, sizeof(str_lower) - 1);
  str_lower[sizeof(str_lower) - 1] = '\0';

  strncpy(substr_lower, substr, sizeof(substr_lower) - 1);
  substr_lower[sizeof(substr_lower) - 1] = '\0';

  for (int i = 0; str_lower[i]; i++) {
    str_lower[i] = tolower(str_lower[i]);
  }

  for (int i = 0; substr_lower[i]; i++) {
    substr_lower[i] = tolower(substr_lower[i]);
  }

  return strstr(str_lower, substr_lower) != NULL;
}

static char *extract_time_from_ping(const char *ping_output) {
  static char time_str[32] = {0};
  time_str[0] = '\0';

  if (!ping_output)
    return time_str;

  const char *time_marker = strstr(ping_output, "time=");
  if (!time_marker)
    time_marker = strstr(ping_output, "time =");
  if (!time_marker)
    time_marker = strstr(ping_output, "Time=");
  if (!time_marker)
    time_marker = strstr(ping_output, "Time =");

  if (time_marker) {
    time_marker += 5;
    int i = 0;
    while (*time_marker && (*time_marker == ' ' || *time_marker == '=')) {
      time_marker++;
    }

    while (*time_marker && *time_marker != ' ' && *time_marker != '\n' && *time_marker != '\r' && i < 30) {
      if (*time_marker == 'm' && *(time_marker + 1) == 's') {
        time_str[i++] = 'm';
        time_str[i++] = 's';
        break;
      }
      time_str[i++] = *time_marker;
      time_marker++;
    }
    time_str[i] = '\0';
  }

  return time_str;
}

typedef struct {
  bool success;
  char target[128];
  char message[64];
} ping_result_t;

static void *ping_thread_func(void *arg) {
  g_ping_running = true;

  char target[128];
  strncpy(target, g_ping_target, sizeof(target) - 1);
  target[sizeof(target) - 1] = '\0';

  char command[256];
  snprintf(command, sizeof(command), "ping -c 1 -W 1 %s 2>&1", target);

  FILE *fp = popen(command, "r");
  bool ping_success = false;
  char ping_output[1024] = {0};

  if (fp == NULL) {
    strncpy(ping_output, "Command failed", sizeof(ping_output) - 1);
  } else {
    char buffer[512];
    int total_read = 0;

    time_t start_time = time(NULL);
    while (time(NULL) - start_time < 2) {
      if (fgets(buffer, sizeof(buffer), fp) != NULL) {
        strncat(ping_output, buffer, sizeof(ping_output) - strlen(ping_output) - 1);
        total_read += strlen(buffer);
      } else {
        break;
      }
    }

    pclose(fp);

    if (str_contains(ping_output, "bytes from") || str_contains(ping_output, "ttl=") || str_contains(ping_output, "time=") || str_contains(ping_output, "ttl =") || str_contains(ping_output, "time =")) {
      ping_success = true;
    } else if (total_read == 0) {
      strncpy(ping_output, "Timeout (2s)", sizeof(ping_output) - 1);
    }
  }

  ping_result_t *result = (ping_result_t *)malloc(sizeof(ping_result_t));
  if (result == NULL) {
    g_ping_running = false;
    g_ping_thread = 0;
    return NULL;
  }

  result->success = ping_success;
  strncpy(result->target, target, sizeof(result->target) - 1);
  result->target[sizeof(result->target) - 1] = '\0';

  if (ping_success) {
    char *time_str = extract_time_from_ping(ping_output);
    if (time_str && time_str[0] != '\0') {
      snprintf(result->message, sizeof(result->message), "OK: %s", time_str);
    } else {
      snprintf(result->message, sizeof(result->message), "Success");
    }
  } else {
    if (str_contains(ping_output, "unknown host") || str_contains(ping_output, "name or service not known") || str_contains(ping_output, "cannot resolve")) {
      snprintf(result->message, sizeof(result->message), "Unknown host");
    } else if (str_contains(ping_output, "network is unreachable") || str_contains(ping_output, "is unreachable")) {
      snprintf(result->message, sizeof(result->message), "Unreachable");
    } else if (str_contains(ping_output, "100% packet loss") || str_contains(ping_output, "0 received")) {
      snprintf(result->message, sizeof(result->message), "100% loss");
    } else if (str_contains(ping_output, "destination host unreachable") || str_contains(ping_output, "host unreachable")) {
      snprintf(result->message, sizeof(result->message), "Host down");
    } else if (str_contains(ping_output, "request timed out") || str_contains(ping_output, "no answer")) {
      snprintf(result->message, sizeof(result->message), "Timeout");
    } else if (strstr(ping_output, "Timeout (2s)")) {
      snprintf(result->message, sizeof(result->message), "Timeout (2s)");
    } else {
      snprintf(result->message, sizeof(result->message), "Failed");
    }
  }

  lv_timer_create(update_ui_after_ping, 0, result);

  g_ping_running = false;
  g_ping_thread = 0;

  return NULL;
}

static void update_ui_after_ping(lv_timer_t *timer) {
  ping_result_t *result = (ping_result_t *)timer->user_data;

  if (result == NULL) {
    lv_timer_del(timer);
    return;
  }

  lv_label_set_text(ui_PingMsgLabel, result->message);

  if (result->success) {
    lv_obj_set_style_bg_color(ui_NetTestPingBtn, lv_color_hex(0x00FF00), LV_PART_MAIN);
  } else {
    lv_obj_set_style_bg_color(ui_NetTestPingBtn, lv_color_hex(0xFF0000), LV_PART_MAIN);
  }

  lv_timer_create(reset_ping_button_color, 3000, NULL);

  free(result);
  lv_timer_del(timer);
}

static void reset_ping_button_color(lv_timer_t *timer) {
  lv_obj_set_style_bg_color(ui_NetTestPingBtn, lv_color_hex(0x0000FF), LV_PART_MAIN);
  lv_timer_del(timer);
}

void OnPingBtnClick(lv_event_t *e) {
  wait_for_ping_thread();

  const char *target = lv_textarea_get_text(ui_NetTestUrlTextArea);

  if (target == NULL || strlen(target) == 0) {
    lv_label_set_text(ui_PingMsgLabel, "Enter target first");
    return;
  }

  strncpy(g_ping_target, target, sizeof(g_ping_target) - 1);
  g_ping_target[sizeof(g_ping_target) - 1] = '\0';

  lv_obj_set_style_bg_color(ui_NetTestPingBtn, lv_color_hex(0x808080), LV_PART_MAIN);
  lv_label_set_text(ui_PingMsgLabel, "Pinging...");

  int result = pthread_create(&g_ping_thread, NULL, ping_thread_func, NULL);
  if (result != 0) {
    lv_obj_set_style_bg_color(ui_NetTestPingBtn, lv_color_hex(0x0000FF), LV_PART_MAIN);
    lv_label_set_text(ui_PingMsgLabel, "Thread create failed");
    return;
  }

  pthread_detach(g_ping_thread);
}

/*********************************** 调试相关事件 ***********************************/
void DebugChangeSensor(lv_event_t *e) {
  // 新UI统一为单一数值输入框，所有传感器类型均无需切换输入面板
}

// 灵活的时间字符串解析：支持 1200(HHMM), 120(HMM), 12:00, 12;00, 12 00, 12.00, 12-00, 12(仅小时) 等格式
static void parse_flexible_time(const char *input, int *hour, int *minute) {
  *hour = 0;
  *minute = 0;

  if (!input || input[0] == '\0') return;

  // 跳过前导空格
  while (*input == ' ') input++;

  int len = (int)strlen(input);
  while (len > 0 && input[len - 1] == ' ') len--;

  // 提取数字并跟踪分隔符
  char digits[8] = {0};
  int dcount = 0;
  int digits_before_sep = 0;
  bool has_separator = false;

  for (int i = 0; i < len && dcount < 7; i++) {
    if (input[i] >= '0' && input[i] <= '9') {
      digits[dcount++] = input[i];
      if (!has_separator) digits_before_sep++;
    } else if (input[i] != ' ' && dcount > 0 && !has_separator) {
      has_separator = true;
    }
  }
  digits[dcount] = '\0';

  if (dcount == 0) return;

  if (has_separator && digits_before_sep > 0 && digits_before_sep < dcount) {
    // 有分隔符：拆成两个数字
    char first[4] = {0}, second[4] = {0};
    strncpy(first, digits, digits_before_sep);
    strcpy(second, digits + digits_before_sep);
    *hour = atoi(first);
    *minute = atoi(second);
  } else {
    // 无分隔符：根据位数判断 12→12:00, 120→1:20, 1200→12:00
    int n = atoi(digits);
    if (dcount <= 2) { *hour = n; *minute = 0; }
    else { *hour = n / 100; *minute = n % 100; }
  }

  if (*hour > 23) *hour = 23;
  if (*minute > 59) *minute = 59;
}

void OnDebugUpdateSensorDataBtnClick(lv_event_t *e) {
  // 获取设备类型
  sensor_type_t deviceType = lv_dropdown_get_selected(ui_DebugDeviceDropdown) + 1;

  // 读取数值（用 atof，ARM 工具链的 strtof 可能不可用）
  const char *value_str = lv_textarea_get_text(ui_DebugValueTextArea);
  float v1 = (float)atof(value_str);

  // 获取当前年份
  time_t now = time(NULL);
  struct tm *tm_info = localtime(&now);
  int year = tm_info->tm_year + 1900;

  // 读取月份（dropdown 选项索引 0-11 对应 1-12 月）
  int month = lv_dropdown_get_selected(ui_DebugMonthDropdown) + 1;

  // 读取日期（dropdown 选项索引 0-30 对应 1-31 日）
  int day = lv_dropdown_get_selected(ui_DebugDayDropdown1) + 1;

  // 读取时间（灵活格式：1200, 12:00, 12;00, 12 00, 12 等）
  const char *time_str = lv_textarea_get_text(ui_DebugTimeTextArea);
  int hour = 0, minute = 0;
  parse_flexible_time(time_str, &hour, &minute);

  // 构建日期字符串 YYYY-MM-DD
  char date_str[11];
  snprintf(date_str, sizeof(date_str), "%04d-%02d-%02d", year, month, day);

  // 计算小时槽位（0-23 对应 DATA_POINTS_PER_DAY 的索引）
  int hour_slot = get_data_index_by_hour(hour);

  // 保存到内存和数据库
  update_sensor_data_at_time(deviceType, v1, 0, 0, date_str, hour_slot);

  // 从 DB 统一刷新面板显示
  device_refresh_panels_from_db();

  // 记录日志
  static const char *sensor_names[] = {"", "温度", "湿度", "光照", "溶解氧", "PH", "浊度"};
  const char *name = (deviceType >= 1 && deviceType <= 6) ? sensor_names[deviceType] : "未知";
  char log_buf[128];
  snprintf(log_buf, sizeof(log_buf), "调试：设置 %s 在 %s %02d:%02d 的值为 %.1f",
           name, date_str, hour, minute, v1);
  add_log(log_buf);

  // 更新调试输出标签
  char msg_buf[64];
  snprintf(msg_buf, sizeof(msg_buf), "%s %s %02d:%02d ← %.1f",
           name, date_str, hour, minute, v1);
  lv_label_set_text(ui_DebugMsgLabel, msg_buf);
  if (font) lv_obj_set_style_text_font(ui_DebugMsgLabel, font, 0);
  // 3 秒后自动清除
  if (g_debug_msg_timer) lv_timer_del(g_debug_msg_timer);
  g_debug_msg_timer = lv_timer_create(clear_debug_msg_cb, 3000, NULL);
  lv_timer_set_repeat_count(g_debug_msg_timer, 1);

  // 刷新日期下拉框（新日期会出现在选项中），然后刷新图表
  update_date_dropdowns();
  update_all_charts();
}

// ─── 抓取历史数据后台线程 ───
typedef struct {
  sensor_type_t sensor_type;
  char date_str[11];
} fetch_hist_task_t;

static void fetch_hist_result_cb(lv_timer_t *timer)
{
  const char *msg = (const char *)timer->user_data;
  lv_label_set_text(ui_DebugMsgLabel, msg);
  if (font) lv_obj_set_style_text_font(ui_DebugMsgLabel, font, 0);
  // 3 秒后清除
  if (g_debug_msg_timer) lv_timer_del(g_debug_msg_timer);
  g_debug_msg_timer = lv_timer_create(clear_debug_msg_cb, 3000, NULL);
  lv_timer_set_repeat_count(g_debug_msg_timer, 1);
  free((void *)msg);
  lv_timer_del(timer);
}

static void *fetch_hist_thread(void *arg)
{
  fetch_hist_task_t *task = (fetch_hist_task_t *)arg;
  bool ok = tb_rest_fetch_historical_data(task->sensor_type, task->date_str);

  // 通过 UI 队列通知主线程刷新面板和图表
  safe_refresh_panels();
  safe_update_charts();

  // 更新 debug 标签
  lv_timer_create(fetch_hist_result_cb, 0,
                  (void *)(ok ? strdup("抓取完成") : strdup("抓取失败")));

  if (ok) {
    char buf[128];
    static const char *names[] = {"", "温度", "湿度", "光照", "溶解氧", "PH", "浊度"};
    const char *name = (task->sensor_type >= 1 && task->sensor_type <= 6)
                       ? names[task->sensor_type] : "未知";
    snprintf(buf, sizeof(buf), "已抓取 %s %s 的数据\n", name, task->date_str);
    safe_add_log(buf);
  } else {
    safe_add_log("抓取失败，检查 REST API 连接\n");
  }

  free(task);
  return NULL;
}

void OnFetchSensorDataBtnClick(lv_event_t *e) {
  (void)e;

  sensor_type_t deviceType = lv_dropdown_get_selected(ui_DebugDeviceDropdown) + 1;

  // 获取日期
  time_t now = time(NULL);
  struct tm *tm_info = localtime(&now);
  int year = tm_info->tm_year + 1900;
  int month = lv_dropdown_get_selected(ui_DebugMonthDropdown) + 1;
  int day = lv_dropdown_get_selected(ui_DebugDayDropdown1) + 1;

  char date_str[11];
  snprintf(date_str, sizeof(date_str), "%04d-%02d-%02d", year, month, day);

  // 显示抓取中
  lv_label_set_text(ui_DebugMsgLabel, "正在从 TB 抓取...");
  if (font) lv_obj_set_style_text_font(ui_DebugMsgLabel, font, 0);

  static const char *sensor_names[] = {"", "温度", "湿度", "光照", "溶解氧", "PH", "浊度"};
  const char *name = (deviceType >= 1 && deviceType <= 6) ? sensor_names[deviceType] : "未知";
  char log_buf[128];
  snprintf(log_buf, sizeof(log_buf), "抓取: %s %s 从 ThingsBoard...\n", name, date_str);
  add_log(log_buf);

  // 后台线程执行 HTTPS 请求
  fetch_hist_task_t *task = malloc(sizeof(fetch_hist_task_t));
  if (!task) {
    lv_label_set_text(ui_DebugMsgLabel, "内存不足");
    return;
  }
  task->sensor_type = deviceType;
  strncpy(task->date_str, date_str, sizeof(task->date_str) - 1);
  task->date_str[sizeof(task->date_str) - 1] = '\0';

  pthread_t tid;
  int ret = pthread_create(&tid, NULL, fetch_hist_thread, task);
  if (ret != 0) {
    free(task);
    lv_label_set_text(ui_DebugMsgLabel, "线程创建失败");
    if (font) lv_obj_set_style_text_font(ui_DebugMsgLabel, font, 0);
    return;
  }
  pthread_detach(tid);
}

void PingTargetChange(lv_event_t *e) {}

void calendar_event_handler(lv_event_t *e) {
  lv_event_code_t code = lv_event_get_code(e);
  lv_obj_t *calendar = lv_event_get_target(e);

  if (calendar == NULL) {
    LV_LOG_ERROR("Calendar object is NULL");
    return;
  }

  if (lv_obj_get_class(calendar) != &lv_calendar_class) {
    LV_LOG_ERROR("Target is not a calendar object");
    return;
  }

  if (code == LV_EVENT_VALUE_CHANGED) {
    lv_calendar_date_t pressed;
    lv_result_t result = lv_calendar_get_pressed_date(calendar, &pressed);

    if (result != LV_RESULT_OK) {
      LV_LOG_WARN("No valid pressed date available");
      return;
    }

    if (pressed.month < 1 || pressed.month > 12 || pressed.day < 1 || pressed.day > 31) {
      LV_LOG_ERROR("Invalid date range: %d-%d-%d", pressed.year, pressed.month, pressed.day);
      return;
    }

    lv_calendar_set_today_date(calendar, pressed.year, pressed.month, pressed.day);
    lv_calendar_set_showed_date(calendar, pressed.year, pressed.month);
  }
}

void update_chart_from_selected_date() { update_all_charts(); }

// 年份下拉框值改变事件
void OnDetailYearChange(lv_event_t *e) {
  if (!data_loaded)
    return;

  char year_buf[16];
  lv_dropdown_get_selected_str(ui_DetailYearDropdown, year_buf, sizeof(year_buf));

  char **months_list = NULL;
  int month_count = get_months_for_year(year_buf, &months_list);

  // 更新月份下拉框
  lv_dropdown_set_options(ui_DetailMonthDropdown, "");
  for (int i = 0; i < month_count; i++) {
    lv_dropdown_add_option(ui_DetailMonthDropdown, months_list[i], LV_DROPDOWN_POS_LAST);
  }

  if (month_count > 0) {
    time_t now = time(NULL);
    struct tm *tm_info = localtime(&now);
    int current_month = tm_info->tm_mon + 1;
    char current_month_str[3];
    snprintf(current_month_str, sizeof(current_month_str), "%02d", current_month);

    int selected_month_idx = 0;
    for (int i = 0; i < month_count; i++) {
      if (strcmp(months_list[i], current_month_str) == 0) {
        selected_month_idx = i;
        break;
      }
    }
    lv_dropdown_set_selected(ui_DetailMonthDropdown, selected_month_idx);

    // 立即更新日期下拉框
    OnDetailMonthChange(NULL);
  } else {
    lv_dropdown_set_options(ui_DetailMonthDropdown, "");
    lv_dropdown_set_options(ui_DetailDayDropdown, "");
  }

  // 释放内存
  for (int i = 0; i < month_count; i++) {
    free(months_list[i]);
  }
  free(months_list);
}

// 月份下拉框值改变事件
void OnDetailMonthChange(lv_event_t *e) {
  if (!data_loaded)
    return;

  char year_buf[16];
  lv_dropdown_get_selected_str(ui_DetailYearDropdown, year_buf, sizeof(year_buf));

  char month_buf[16];
  lv_dropdown_get_selected_str(ui_DetailMonthDropdown, month_buf, sizeof(month_buf));

  char **days_list = NULL;
  int day_count = get_days_for_year_month(year_buf, month_buf, &days_list);

  // 更新日期下拉框
  lv_dropdown_set_options(ui_DetailDayDropdown, "");
  for (int i = 0; i < day_count; i++) {
    lv_dropdown_add_option(ui_DetailDayDropdown, days_list[i], LV_DROPDOWN_POS_LAST);
  }

  if (day_count > 0) {
    time_t now = time(NULL);
    struct tm *tm_info = localtime(&now);
    int current_day = tm_info->tm_mday;
    char current_day_str[3];
    snprintf(current_day_str, sizeof(current_day_str), "%02d", current_day);

    int selected_day_idx = 0;
    for (int i = 0; i < day_count; i++) {
      if (strcmp(days_list[i], current_day_str) == 0) {
        selected_day_idx = i;
        break;
      }
    }
    lv_dropdown_set_selected(ui_DetailDayDropdown, selected_day_idx);

    // 更新图表
    update_all_charts();
  } else {
    lv_dropdown_set_options(ui_DetailDayDropdown, "");
    clear_all_charts();
  }

  // 释放内存
  for (int i = 0; i < day_count; i++) {
    free(days_list[i]);
  }
  free(days_list);
}

// 日期下拉框值改变事件
void OnDetailDayChange(lv_event_t *e) {
  if (!data_loaded)
    return;
  update_all_charts();
}

void update_all_charts() {
  if (!data_loaded)
    return;

  // 获取选中的日期
  char year_buf[16];
  lv_dropdown_get_selected_str(ui_DetailYearDropdown, year_buf, sizeof(year_buf));

  char month_buf[16];
  lv_dropdown_get_selected_str(ui_DetailMonthDropdown, month_buf, sizeof(month_buf));

  char day_buf[16];
  lv_dropdown_get_selected_str(ui_DetailDayDropdown, day_buf, sizeof(day_buf));

  // 组合成日期字符串
  char date_str[11];
  snprintf(date_str, sizeof(date_str), "%s-%s-%s", year_buf, month_buf, day_buf);

  // 更新 MainPage Tab2 的 6 个 TodayChart
  update_chart_data(ui_TempTodayChart,            SENSOR_TEMPERATURE,      date_str);
  update_chart_data(ui_HumiTodayChart,            SENSOR_HUMIDITY,         date_str);
  update_chart_data(ui_LightTodayChart,           SENSOR_LIGHT,            date_str);
  update_chart_data(ui_DissolvedOxygenTodayChart, SENSOR_DISSOLVED_OXYGEN, date_str);
  update_chart_data(ui_PHTodayChart,              SENSOR_PH,               date_str);
  update_chart_data(ui_TurbidityTodayChart,       SENSOR_TURBIDITY,        date_str);

  // 同时更新 DetailPage 的 6 个 DetailChart
  update_chart_data(ui_TempDetailChart,            SENSOR_TEMPERATURE,      date_str);
  update_chart_data(ui_HumiDetailChart,            SENSOR_HUMIDITY,         date_str);
  update_chart_data(ui_LightDetailChart,           SENSOR_LIGHT,            date_str);
  update_chart_data(ui_DissolvedOxygenDetailChart, SENSOR_DISSOLVED_OXYGEN, date_str);
  update_chart_data(ui_PHDetailChart,              SENSOR_PH,               date_str);
  update_chart_data(ui_TurbidityDetailChart,       SENSOR_TURBIDITY,        date_str);
}

static void remove_all_chart_series(lv_obj_t *chart) {
  if (!chart)
    return;

  // 获取第一个系列
  lv_chart_series_t *series = lv_chart_get_series_next(chart, NULL);

  while (series) {
    lv_chart_series_t *next_series = lv_chart_get_series_next(chart, series);
    lv_chart_remove_series(chart, series);
    series = next_series;
  }
}

void update_chart_data(lv_obj_t *chart, sensor_type_t sensor_type, const char *date_str) {
  if (!chart || !data_loaded)
    return;

  float v1_data[DATA_POINTS_PER_DAY];
  float v2_data[DATA_POINTS_PER_DAY];
  float v3_data[DATA_POINTS_PER_DAY];

  // 获取数据
  get_chart_data_for_date(date_str, sensor_type, v1_data, v2_data, v3_data);

  // 填充无效值
  fill_invalid_values(v1_data, DATA_POINTS_PER_DAY);
  fill_invalid_values(v2_data, DATA_POINTS_PER_DAY);
  fill_invalid_values(v3_data, DATA_POINTS_PER_DAY);

  // 移除图表上的所有系列
  remove_all_chart_series(chart);

  // 根据传感器类型添加系列
  switch (sensor_type) {
  case SENSOR_TEMPERATURE:
    {
      lv_chart_series_t *ser = lv_chart_add_series(chart, lv_color_hex(0xFF3030), LV_CHART_AXIS_PRIMARY_Y);
      for (int i = 0; i < DATA_POINTS_PER_DAY; i++) {
        ser->y_points[i] = (v1_data[i] == INVALID_VALUE) ? LV_CHART_POINT_NONE : (lv_coord_t)v1_data[i];
      }
    }
    break;

  case SENSOR_HUMIDITY:
    {
      lv_chart_series_t *ser = lv_chart_add_series(chart, lv_color_hex(0x3080FF), LV_CHART_AXIS_PRIMARY_Y);
      for (int i = 0; i < DATA_POINTS_PER_DAY; i++) {
        ser->y_points[i] = (v1_data[i] == INVALID_VALUE) ? LV_CHART_POINT_NONE : (lv_coord_t)v1_data[i];
      }
    }
    break;

  case SENSOR_LIGHT:
    {
      lv_chart_series_t *ser = lv_chart_add_series(chart, lv_color_hex(0xFFD700), LV_CHART_AXIS_PRIMARY_Y);
      for (int i = 0; i < DATA_POINTS_PER_DAY; i++) {
        ser->y_points[i] = (v1_data[i] == INVALID_VALUE) ? LV_CHART_POINT_NONE : (lv_coord_t)v1_data[i];
      }
    }
    break;

  case SENSOR_DISSOLVED_OXYGEN:
    {
      lv_chart_series_t *ser = lv_chart_add_series(chart, lv_color_hex(0x30FF30), LV_CHART_AXIS_PRIMARY_Y);
      for (int i = 0; i < DATA_POINTS_PER_DAY; i++) {
        ser->y_points[i] = (v1_data[i] == INVALID_VALUE) ? LV_CHART_POINT_NONE : (lv_coord_t)v1_data[i];
      }
    }
    break;

  case SENSOR_PH:
    {
      lv_chart_series_t *ser = lv_chart_add_series(chart, lv_color_hex(0xFFA030), LV_CHART_AXIS_PRIMARY_Y);
      for (int i = 0; i < DATA_POINTS_PER_DAY; i++) {
        ser->y_points[i] = (v1_data[i] == INVALID_VALUE) ? LV_CHART_POINT_NONE : (lv_coord_t)v1_data[i];
      }
    }
    break;

  case SENSOR_TURBIDITY:
    {
      lv_chart_series_t *ser = lv_chart_add_series(chart, lv_color_hex(0xA9A9A9), LV_CHART_AXIS_PRIMARY_Y);
      for (int i = 0; i < DATA_POINTS_PER_DAY; i++) {
        ser->y_points[i] = (v1_data[i] == INVALID_VALUE) ? LV_CHART_POINT_NONE : (lv_coord_t)v1_data[i];
      }
    }
    break;

  default:
    break;
  }

  lv_chart_refresh(chart);
}

void clear_all_charts() {
  // MainPage Tab2 TodayCharts
  lv_obj_t *charts[] = {
      ui_TempTodayChart, ui_HumiTodayChart, ui_LightTodayChart,
      ui_DissolvedOxygenTodayChart, ui_PHTodayChart, ui_TurbidityTodayChart, NULL
  };
  for (int i = 0; charts[i] != NULL; i++) {
    remove_all_chart_series(charts[i]);
    lv_chart_refresh(charts[i]);
  }

  // DetailPage 的图表（如果存在）
  lv_obj_t *detail_charts[] = {
      ui_TempDetailChart, ui_HumiDetailChart, ui_LightDetailChart,
      ui_DissolvedOxygenDetailChart, ui_PHDetailChart, ui_TurbidityDetailChart, NULL
  };
  for (int i = 0; detail_charts[i] != NULL; i++) {
    if (detail_charts[i]) {
      remove_all_chart_series(detail_charts[i]);
      lv_chart_refresh(detail_charts[i]);
    }
  }
}

/*********************************** AI 分析标签页 (Tab3) 回调 ***********************************/

// 后台线程包装 — ai_agent_process_message 需要 const char* 参数
static void *ai_thread_wrapper(void *arg) {
    const char *msg = (const char *)arg;
    ai_agent_process_message(msg);
    free(arg);
    return NULL;
}

void OnAgentCtrlOptBtnClick(lv_event_t *e) {
  lv_obj_t *btn = lv_event_get_target(e);
  if (!btn) return;

  // 获取被点击按钮上的标签文本
  lv_obj_t *label = lv_obj_get_child(btn, 0);
  if (!label) return;

  const char *selected_text = lv_label_get_text(label);
  if (!selected_text || strlen(selected_text) == 0) return;

  // 在聊天容器中新建用户消息气泡（和 AI 回复一样累积）
  if (ui_AgentChatContainer) {
    // 隐藏初始提示
    if (ui_ChatBubble && !lv_obj_has_flag(ui_ChatBubble, LV_OBJ_FLAG_HIDDEN)) {
      lv_obj_add_flag(ui_ChatBubble, LV_OBJ_FLAG_HIDDEN);
    }

    lv_obj_t *user_label = lv_label_create(ui_AgentChatContainer);
    lv_label_set_text(user_label, selected_text);
    lv_obj_set_style_bg_color(user_label, lv_color_hex(0x3256DC), 0);
    lv_obj_set_style_text_color(user_label, lv_color_hex(0xFFFFFF), 0);
    if (font) lv_obj_set_style_text_font(user_label, font, 0);
    lv_obj_set_style_bg_opa(user_label, LV_OPA_COVER, 0);
    lv_obj_set_style_pad_all(user_label, 10, 0);
    lv_obj_set_style_radius(user_label, 8, 0);
    lv_obj_scroll_to_view(user_label, LV_ANIM_ON);
  }

  // 如果 AI 繁忙则提示等待
  if (ai_agent_is_busy()) {
    safe_add_log("AI: 请等待当前请求完成\n");
    return;
  }

  // 创建后台线程发送 AI 请求
  char *msg_copy = strdup(selected_text);
  if (!msg_copy) return;

  pthread_t ai_thread;
  int ret = pthread_create(&ai_thread, NULL, ai_thread_wrapper, msg_copy);
  if (ret != 0) {
    free(msg_copy);
    safe_add_log("AI: 无法创建请求线程\n");
    return;
  }
  pthread_detach(ai_thread);

  safe_add_log("用户: %s\n", selected_text);
}

/*********************************** 摄像头控制标签页 (Tab4) 回调 ***********************************/

/*********************************** 折叠按钮 ***********************************/
static bool g_folded = false;

// 动画回调：动态调整对象宽度（百分比）
static void anim_width_pct_cb(void *var, int32_t v)
{
    lv_obj_set_width((lv_obj_t *)var, lv_pct(v));
}

// 动画回调：动态调整对象透明度
static void anim_opa_cb(void *var, int32_t v)
{
    lv_obj_set_style_opa((lv_obj_t *)var, (lv_opa_t)v, LV_PART_MAIN);
}

// 淡出完成后隐藏 LeftArea
static void on_fade_out_completed(lv_anim_t *a)
{
    (void)a;
    lv_obj_add_flag(ui_LeftContainer, LV_OBJ_FLAG_HIDDEN);
}

void OnFoldBtnClick(lv_event_t *e)
{
    lv_event_code_t code = lv_event_get_code(e);
    if (code != LV_EVENT_CLICKED) return;

    g_folded = !g_folded;

    lv_anim_t a;

    if (g_folded) {
        // === 折叠：隐藏左侧面板，加宽右侧面板 ===

        // 淡出 LeftArea
        lv_anim_init(&a);
        lv_anim_set_var(&a, ui_LeftContainer);
        lv_anim_set_exec_cb(&a, anim_opa_cb);
        lv_anim_set_values(&a, LV_OPA_COVER, LV_OPA_TRANSP);
        lv_anim_set_duration(&a, 250);
        lv_anim_set_completed_cb(&a, on_fade_out_completed);
        lv_anim_start(&a);

        // RightArea 宽度：63% → 83%
        lv_anim_init(&a);
        lv_anim_set_var(&a, ui_RightContainer);
        lv_anim_set_exec_cb(&a, anim_width_pct_cb);
        lv_anim_set_values(&a, 63, 83);
        lv_anim_set_duration(&a, 250);
        lv_anim_start(&a);

        // 旋转按钮标签
        lv_label_set_text(ui_FoldBtnLabel, ">");
    } else {
        // === 展开：显示左侧面板，恢复右侧面板 ===

        // 先显示 LeftArea（opacity 设 0）
        lv_obj_remove_flag(ui_LeftContainer, LV_OBJ_FLAG_HIDDEN);
        lv_obj_set_style_opa(ui_LeftContainer, LV_OPA_TRANSP, LV_PART_MAIN);

        // 淡入 LeftArea
        lv_anim_init(&a);
        lv_anim_set_var(&a, ui_LeftContainer);
        lv_anim_set_exec_cb(&a, anim_opa_cb);
        lv_anim_set_values(&a, LV_OPA_TRANSP, LV_OPA_COVER);
        lv_anim_set_duration(&a, 250);
        lv_anim_start(&a);

        // RightArea 宽度：83% → 63%
        lv_anim_init(&a);
        lv_anim_set_var(&a, ui_RightContainer);
        lv_anim_set_exec_cb(&a, anim_width_pct_cb);
        lv_anim_set_values(&a, 83, 63);
        lv_anim_set_duration(&a, 250);
        lv_anim_start(&a);

        // 恢复按钮标签
        lv_label_set_text(ui_FoldBtnLabel, "<");
    }
}

void OnCameraHistoryBtnClick(lv_event_t *e) {
  (void)e;
  safe_add_log("摄像头历史: 功能尚未实现\n");
}

void OnCameraPowerBtnClick(lv_event_t *e) {
  (void)e;
  static bool camera_on = true;
  camera_on = !camera_on;
  lv_label_set_text(ui_CamPowerBtnLabel, camera_on ? "On" : "Off");
  lv_obj_set_style_bg_color(ui_CamPowerBtn,
      camera_on ? lv_color_hex(0x00AA00) : lv_color_hex(0xAA0000),
      LV_PART_MAIN | LV_STATE_DEFAULT);
  safe_add_log("摄像头电源: %s\n", camera_on ? "打开" : "关闭");
}

void OnCameraCaptureBtnClick(lv_event_t *e) {
  (void)e;
  time_t now = time(NULL);
  struct tm *tm_info = localtime(&now);
  char time_str[32];
  strftime(time_str, sizeof(time_str), "%m-%d %H:%M", tm_info);
  lv_label_set_text(ui_CaptureTimeLabel, time_str);
  lv_image_set_src(ui_CamVideoSourceImg, &ui_img_place_holder_png);
  safe_add_log("摄像头捕获: %s\n", time_str);
}

/*********************************** 视频播放事件 ***********************************/
#include "../video_player.h"

// 最大视频文件数
#define MAX_VIDEO_FILES 100

// 视频显示缓冲
static uint8_t *g_video_disp_buf = NULL;
static int      g_video_disp_buf_size = 0;
static lv_image_dsc_t g_video_img_dsc;

// 视频更新定时器
static lv_timer_t *g_video_update_timer = NULL;
static lv_timer_t *g_video_progress_timer = NULL;

// 是否正在拖动进度条（拖动中不更新进度条位置）
static bool g_video_slider_dragging = false;

// 播放按钮状态：true=播放中, false=暂停/停止
static bool g_video_is_playing = false;

// 上一次选择的文件路径
static char g_video_current_file[512] = "";

// 速度档位（仅 -1x 倒放）
static const float SPEED_STEPS[] = { -1.0f, 0.5f, 1.0f, 2.0f, 4.0f };
static const int   SPEED_STEP_COUNT = sizeof(SPEED_STEPS) / sizeof(SPEED_STEPS[0]);

// 根据当前速度找到步进索引
static int speed_to_index(float speed) {
  int best = 2;  // 默认 1x
  float best_diff = 999;
  for (int i = 0; i < SPEED_STEP_COUNT; i++) {
    float diff = speed - SPEED_STEPS[i];
    if (diff < 0) diff = -diff;
    if (diff < best_diff) { best_diff = diff; best = i; }
  }
  return best;
}

// 更新速度标签到 AlbumPlaybackRateLabel
static void video_update_speed_label(void) {
  float speed = video_get_speed();
  char buf[16];
  if (speed < 0)
    snprintf(buf, sizeof(buf), "%.0fx", speed);
  else if (speed == 1.0f)
    strcpy(buf, "1x");
  else if (speed < 1.0f)
    snprintf(buf, sizeof(buf), "%.1fx", speed);
  else
    snprintf(buf, sizeof(buf), "%.0fx", speed);
  lv_label_set_text(ui_AlbumPlaybackRateLabel, buf);
}

// 视频帧刷新定时器回调 (~30fps)
static void video_frame_update_cb(lv_timer_t *timer) {
  (void)timer;
  if (lv_disp_get_scr_act(NULL) != ui_AlbumPage) return;
  if (!g_video_is_playing) return;

  video_frame_t *frame = video_get_current_frame();
  if (!frame || !frame->data) return;

  // 如果需要，重新分配显示缓冲区（RGB24，stride 对齐 4 字节）
  int stride = ((frame->width * 3) + 3) & ~3;
  int needed = stride * frame->height;
  if (needed > g_video_disp_buf_size) {
    free(g_video_disp_buf);
    g_video_disp_buf = (uint8_t *)malloc(needed + 64);
    if (!g_video_disp_buf) {
      g_video_disp_buf_size = 0;
      return;
    }
    g_video_disp_buf_size = needed;
  }

  // 拷贝帧数据（避免解码线程覆盖）
  memcpy(g_video_disp_buf, frame->data, frame->data_size);

  // 构造 LVGL 图像描述符
  g_video_img_dsc.header.magic = LV_IMAGE_HEADER_MAGIC;
  g_video_img_dsc.header.cf    = LV_COLOR_FORMAT_RGB888;
  g_video_img_dsc.header.w     = (uint16_t)frame->width;
  g_video_img_dsc.header.h     = (uint16_t)frame->height;
  g_video_img_dsc.header.stride = stride;
  g_video_img_dsc.data_size    = frame->data_size;
  g_video_img_dsc.data         = g_video_disp_buf;

  lv_image_set_src(ui_AlbumVideoSourceImg, &g_video_img_dsc);

  video_release_frame();
}

// 进度条更新定时器 (~200ms)
static void video_progress_update_cb(lv_timer_t *timer) {
  (void)timer;
  if (lv_disp_get_scr_act(NULL) != ui_AlbumPage) return;
  if (g_video_slider_dragging) return;  // 拖动中，跳过更新

  float dur = video_get_duration();
  if (dur <= 0) {
    lv_slider_set_value(ui_AlbumProgressSlider, 0, LV_ANIM_OFF);
    return;
  }

  float pos = video_get_position();
  int percent = (int)(pos / dur * 100.0f);
  if (percent < 0) percent = 0;
  if (percent > 100) percent = 100;

  lv_slider_set_value(ui_AlbumProgressSlider, percent, LV_ANIM_OFF);

  // 播放完毕时重置按钮
  video_playback_state_t state = video_get_state();
  if (state == VIDEO_STATE_STOPPED && g_video_is_playing) {
    g_video_is_playing = false;
    lv_label_set_text(ui_PlayBtnLabel, "▶");
  }
}

// 启动视频定时器
static void video_timers_start(void) {
  if (!g_video_update_timer) {
    g_video_update_timer = lv_timer_create(video_frame_update_cb, 30, NULL);
  }
  if (!g_video_progress_timer) {
    g_video_progress_timer = lv_timer_create(video_progress_update_cb, 200, NULL);
  }
}

// 停止视频定时器
static void video_timers_stop(void) {
  if (g_video_update_timer) {
    lv_timer_del(g_video_update_timer);
    g_video_update_timer = NULL;
  }
  if (g_video_progress_timer) {
    lv_timer_del(g_video_progress_timer);
    g_video_progress_timer = NULL;
  }
}

// 设置播放按钮图标（▶️ 或 ||）
static void video_update_play_btn_label(void) {
  lv_label_set_text(ui_PlayBtnLabel, g_video_is_playing ? "||" : "▶");
}

// 浏览视频文件并填充下拉框
static void video_populate_file_list(void) {
  video_file_entry_t files[100];
  int count = video_list_files("./video", files, 100);

  if (count <= 0) {
    lv_dropdown_clear_options(ui_AlbumVideoFilesDropdown);
    lv_dropdown_set_options(ui_AlbumVideoFilesDropdown, "无视频文件");
    return;
  }

  // 构建下拉框选项字符串（LVGL 用 \n 分隔）
  char options[4096] = "";
  for (int i = 0; i < count; i++) {
    if (i > 0) strcat(options, "\n");
    strcat(options, files[i].filename);
  }
  lv_dropdown_set_options(ui_AlbumVideoFilesDropdown, options);

  // 存储文件路径（用于打开文件）
  // 保存文件名到路径的映射 — 简化处理：在选中时拼接路径
}

// 进度条被用户拖动时触发
static void video_slider_pressing_cb(lv_event_t *e) {
  (void)e;
  g_video_slider_dragging = true;
}

void OnVideoProgressChange(lv_event_t *e) {
  (void)e;
  g_video_slider_dragging = false;

  float dur = video_get_duration();
  if (dur <= 0) return;

  int percent = (int)lv_slider_get_value(ui_AlbumProgressSlider);
  float target = dur * percent / 100.0f;

  video_seek(target);
  safe_add_log("视频跳转: %.1fs\n", target);
}

void OnVideoFileChange(lv_event_t *e) {
  (void)e;

  // 获取选中的文件名
  char buf[256];
  lv_dropdown_get_selected_str(ui_AlbumVideoFilesDropdown, buf, sizeof(buf));
  if (strlen(buf) == 0 || strcmp(buf, "无视频文件") == 0) return;

  // 拼接完整路径
  char filepath[512];
  snprintf(filepath, sizeof(filepath), "./video/%s", buf);

  // 如果相同文件重新选择，不做任何事
  if (strcmp(filepath, g_video_current_file) == 0) return;
  strncpy(g_video_current_file, filepath, sizeof(g_video_current_file) - 1);

  // 关闭之前的视频
  if (g_video_is_playing) {
    video_stop();
    g_video_is_playing = false;
    video_update_play_btn_label();
  }

  // 打开新视频并直接播放
  if (video_open(filepath)) {
    video_info_t info;
    if (video_get_info(&info)) {
      safe_add_log("加载: %s (%.1fs, %dx%d)\n",
                   buf, info.duration_sec, info.video_width, info.video_height);
    }
    // 更新进度条范围
    lv_slider_set_range(ui_AlbumProgressSlider, 0, 100);
    lv_slider_set_value(ui_AlbumProgressSlider, 0, LV_ANIM_OFF);

    video_timers_start();
    video_play();
    g_video_is_playing = true;
    video_update_play_btn_label();
  } else {
    safe_add_log("无法打开: %s\n", buf);
    g_video_current_file[0] = '\0';
  }
}

void OnAlbumPlayBtnClick(lv_event_t *e) {
  (void)e;

  if (!g_video_is_playing) {
    // 当前暂停/停止 → 播放
    if (video_get_state() == VIDEO_STATE_STOPPED) {
      if (g_video_current_file[0] != '\0') {
        video_open(g_video_current_file);
      } else {
        safe_add_log("请先选择视频文件\n");
        return;
      }
    }
    // 恢复播放时重置为正常速度
    video_set_speed(1.0f);
    video_update_speed_label();

    if (video_play()) {
      g_video_is_playing = true;
      video_update_play_btn_label();
      video_timers_start();
      safe_add_log("视频播放\n");
    }
  } else {
    // 当前播放中 → 暂停
    if (video_pause()) {
      g_video_is_playing = false;
      video_update_play_btn_label();
      safe_add_log("视频暂停\n");
    }
  }
}

void OnAlbumBackwardBtnClick(lv_event_t *e) {
  (void)e;

  // 降低播放速度一档
  float cur = video_get_speed();
  int idx = speed_to_index(cur);

  // 降速：移到更慢的档位（数组索引减小）
  int new_idx = idx - 1;
  if (new_idx < 0) new_idx = 0;  // 最慢 -4x

  float new_speed = SPEED_STEPS[new_idx];
  video_set_speed(new_speed);
  video_update_speed_label();

  // 如果暂停中且选了非零速度，自动开始播放
  if (!g_video_is_playing && new_speed != 0) {
    if (video_get_state() == VIDEO_STATE_STOPPED && g_video_current_file[0] != '\0') {
      video_open(g_video_current_file);
    }
    video_play();
    g_video_is_playing = true;
    video_update_play_btn_label();
    video_timers_start();
  }

  safe_add_log("速度: %.1fx\n", new_speed);
}

void OnAlbumForwardBtnClick(lv_event_t *e) {
  (void)e;

  // 提高播放速度一档
  float cur = video_get_speed();
  int idx = speed_to_index(cur);

  // 加速：移到更快的档位（数组索引增大）
  int new_idx = idx + 1;
  if (new_idx >= SPEED_STEP_COUNT) new_idx = SPEED_STEP_COUNT - 1;  // 最快 4x

  float new_speed = SPEED_STEPS[new_idx];
  video_set_speed(new_speed);
  video_update_speed_label();

  // 如果暂停中且选了非零速度，自动开始播放
  if (!g_video_is_playing && new_speed != 0) {
    if (video_get_state() == VIDEO_STATE_STOPPED && g_video_current_file[0] != '\0') {
      video_open(g_video_current_file);
    }
    video_play();
    g_video_is_playing = true;
    video_update_play_btn_label();
    video_timers_start();
  }

  safe_add_log("速度: %.1fx\n", new_speed);
}

void OnVideoVolumnChange(lv_event_t *e) {
  (void)e;
  int vol = (int)lv_slider_get_value(ui_AlbumVolumnSlider);
  video_set_volume(vol);
  safe_add_log("音量: %d\n", vol);
}

/*********************************** 视频 UI 状态访问（供 ble_controller 调用） ***********************************/

// 获取当前是否正在播放
bool ui_video_is_playing(void) {
  return g_video_is_playing;
}

// 设置当前视频文件路径
void ui_video_set_current_file(const char *path) {
  if (path) {
    strncpy(g_video_current_file, path, sizeof(g_video_current_file) - 1);
    g_video_current_file[sizeof(g_video_current_file) - 1] = '\0';
  } else {
    g_video_current_file[0] = '\0';
  }
}

// 设置播放状态并更新按钮标签
void ui_video_set_playing(bool playing) {
  g_video_is_playing = playing;
  video_update_play_btn_label();
}

// 更新速度标签 UI
void ui_video_update_speed_label_ui(void) {
  video_update_speed_label();
}

// 启动视频帧刷新和进度条定时器
void ui_video_timers_start(void) {
  video_timers_start();
}

// 切换到下一个(1)或上一个(-1)视频文件
// 返回 true 表示成功
bool ui_video_navigate(int direction) {
  video_file_entry_t files[MAX_VIDEO_FILES];
  int count = video_list_files("./video", files, MAX_VIDEO_FILES);
  if (count <= 0) {
    safe_add_log("BLE: 无可用视频文件\n");
    return false;
  }

  // 找到当前文件在列表中的索引
  int current_idx = -1;
  for (int i = 0; i < count; i++) {
    if (strcmp(files[i].filepath, g_video_current_file) == 0) {
      current_idx = i;
      break;
    }
  }

  // 计算新索引（循环切换）
  int new_idx;
  if (current_idx < 0) {
    // 当前没有选中文件，选第一个
    new_idx = (direction > 0) ? 0 : count - 1;
  } else {
    new_idx = current_idx + direction;
    if (new_idx < 0) new_idx = count - 1;
    if (new_idx >= count) new_idx = 0;
  }

  // 停止当前播放
  if (g_video_is_playing) {
    video_stop();
    g_video_is_playing = false;
    video_update_play_btn_label();
  }

  // 打开新文件并自动播放
  if (video_open(files[new_idx].filepath)) {
    strncpy(g_video_current_file, files[new_idx].filepath,
            sizeof(g_video_current_file) - 1);

    // 同步更新下拉框选中项
    lv_dropdown_set_selected(ui_AlbumVideoFilesDropdown, new_idx);

    // 重置进度条
    lv_slider_set_value(ui_AlbumProgressSlider, 0, LV_ANIM_OFF);

    // 自动开始播放
    video_set_speed(1.0f);
    video_update_speed_label();
    if (video_play()) {
      g_video_is_playing = true;
      video_update_play_btn_label();
      video_timers_start();
    }

    video_info_t info;
    if (video_get_info(&info)) {
      safe_add_log("BLE: 切换至 %s (%.1fs)\n", files[new_idx].filename,
                   info.duration_sec);
    }
    return true;
  }

  safe_add_log("BLE: 无法打开 %s\n", files[new_idx].filename);
  return false;
}
