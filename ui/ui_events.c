// ui_events.c - UI事件处理模块
#include "ai_agent.h"
#include "ble_controller.h"
#include "uart_controller.h"
#include "chat_table_parser.h"
#include "config_manager.h"
#include "device_manager.h"
#include "mqtt_manager.h"
#include "rpc_queue_manager.h"
#include "sensor_data_manager.h"
#include "task_scheduler.h"
#include "tb_rest_api.h"
#include "ui_global.h"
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

// 配置变更检测标记
#define CFG_CHANGED_MQTT    (1 << 0)
#define CFG_CHANGED_REST    (1 << 1)
#define CFG_CHANGED_AGENT   (1 << 2)
#define CFG_CHANGED_FEAT    (1 << 3)

/*********************************** 静态变量 ***********************************/
static bool Login = true; // true时表示在登录，否则在注册
extern config_manager_t *config;

// 调试消息自动清除定时器
static lv_timer_t *g_debug_msg_timer = NULL;

static void clear_debug_msg_cb(lv_timer_t *timer) {
  lv_label_set_text(ui_DebugMsgLabel, "");
  g_debug_msg_timer = NULL;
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

// AI配置
static void load_agent_config_to_ui(void);
static void save_agent_config(void);

// REST配置
static void load_rest_config_to_ui(void);
static void save_rest_config(void);

// 功能开关配置
static void load_feature_toggles(void);
static void save_feature_toggles(void);
static void apply_feature_toggles(void);

// 配置日志输出
static void cfg_msg_clear(void);
static void cfg_msg_append(const char *format, ...) __attribute__((format(printf, 1, 2)));

// 配置变更检测
static uint32_t detect_config_changes(void);

// 连接测试（后台线程）
static void test_mqtt_connection_async(void);
static void test_rest_connection_async(void);
static void test_agent_connection_async(void);

// 动画处理
static void fade_out_complete_cb(lv_timer_t *timer);
static void fade_in_start_cb(lv_timer_t *timer);
static void fade_in_switch_cb(lv_timer_t *timer);
static void fade_out_switch_cb(lv_timer_t *timer);

/*********************************** 动画处理函数 ***********************************/
static void fade_out_complete_cb(lv_timer_t *timer) {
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

/*********************************** CfgMsgTextArea 日志辅助 ***********************************/
static void cfg_msg_clear(void) {
  // no-op: 消息由 task_scheduler 统一管理，5s 后自动清除
}

static void cfg_msg_append(const char *format, ...) {
  char buffer[512];
  va_list args;
  va_start(args, format);
  vsnprintf(buffer, sizeof(buffer), format, args);
  va_end(args);
  // 去掉末尾换行，走消息队列（5s 后自动消失）
  int len = (int)strlen(buffer);
  while (len > 0 && (buffer[len-1] == '\n' || buffer[len-1] == '\r'))
    buffer[--len] = '\0';
  if (len > 0) cs_show_save_msg(buffer);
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
      load_feature_toggles();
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

  // 清除日志显示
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

  if (config_read_string(config, "mqtt_gateway_token", buffer, sizeof(buffer))) {
    LINEEDIT_SET_TEXT(ui_MqttGatewayToken, buffer);
  } else {
    LINEEDIT_SET_TEXT(ui_MqttGatewayToken, "");
  }

  if (config_read_string(config, "mqtt_client_id", buffer, sizeof(buffer)) && buffer[0] != '\0') {
    LINEEDIT_SET_TEXT(ui_MqttClientID, buffer);
  } else {
    LINEEDIT_SET_TEXT(ui_MqttClientID, "GateWay1");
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
    cfg_msg_append("配置管理器未初始化\n");
    return;
  }

  char old_buf[256];
  int  old_int;

  const char *server     = LINEEDIT_TEXT(ui_MqttServer);
  const char *port       = LINEEDIT_TEXT(ui_MqttPort);
  const char *token      = LINEEDIT_TEXT(ui_MqttGatewayToken);
  const char *client_id  = LINEEDIT_TEXT(ui_MqttClientID);

  // 逐字段对比并报告
  if (config_read_string(config, "mqtt_server", old_buf, sizeof(old_buf))) {
    if (strcmp(old_buf, server) != 0)
      cfg_msg_append("  服务器: %s → %s\n", old_buf, server);
  } else if (strlen(server) > 0) {
    cfg_msg_append("  服务器: (空) → %s\n", server);
  }

  if (config_read_int(config, "mqtt_port", &old_int)) {
    if (old_int != atoi(port))
      cfg_msg_append("  端口: %d → %s\n", old_int, port);
  }

  if (config_read_string(config, "mqtt_gateway_token", old_buf, sizeof(old_buf))) {
    if (strcmp(old_buf, token) != 0)
      cfg_msg_append("  Token: 已更新\n");
  } else if (strlen(token) > 0) {
    cfg_msg_append("  Token: (空) → 已设置\n");
  }

  if (config_read_string(config, "mqtt_client_id", old_buf, sizeof(old_buf))) {
    if (strcmp(old_buf, client_id) != 0)
      cfg_msg_append("  客户端ID: %s → %s\n", old_buf, client_id);
  } else if (strlen(client_id) > 0) {
    cfg_msg_append("  客户端ID: (空) → %s\n", client_id);
  }

  config_write_string(config, "mqtt_server", server);
  config_write_int(config, "mqtt_port", atoi(port));
  config_write_string(config, "mqtt_gateway_token", token);
  config_write_string(config, "mqtt_client_id", client_id);

  if (config_save(config)) {
    safe_add_log("MQTT配置保存成功\n");
  } else {
    cfg_msg_append("  MQTT配置保存失败\n");
  }
}

static void save_rest_config(void) {
  if (!config) {
    cfg_msg_append("配置管理器未初始化\n");
    return;
  }

  char old_buf[256];
  int  old_int;

  const char *url      = LINEEDIT_TEXT(ui_RestServer);
  const char *username = LINEEDIT_TEXT(ui_RestUsername);
  const char *password = LINEEDIT_TEXT(ui_RestPassword);
  int interval = atoi(LINEEDIT_TEXT(ui_RestFetchInterval));
  if (interval < 10) interval = 10;

  if (config_read_string(config, "rest_server_url", old_buf, sizeof(old_buf))) {
    if (strcmp(old_buf, url) != 0)
      cfg_msg_append("  服务器: %s → %s\n", old_buf, url);
  } else if (strlen(url) > 0) {
    cfg_msg_append("  服务器: (空) → %s\n", url);
  }

  if (config_read_string(config, "rest_username", old_buf, sizeof(old_buf))) {
    if (strcmp(old_buf, username) != 0)
      cfg_msg_append("  用户名: %s → %s\n", old_buf, username);
  } else if (strlen(username) > 0) {
    cfg_msg_append("  用户名: (空) → %s\n", username);
  }

  if (config_read_string(config, "rest_password", old_buf, sizeof(old_buf))) {
    if (strcmp(old_buf, password) != 0)
      cfg_msg_append("  密码: 已更新\n");
  } else if (strlen(password) > 0) {
    cfg_msg_append("  密码: (空) → 已设置\n");
  }

  if (config_read_int(config, "data_fetch_interval", &old_int)) {
    if (old_int != interval)
      cfg_msg_append("  获取间隔: %ds → %ds\n", old_int, interval);
  }

  config_write_string(config, "rest_server_url", url);
  config_write_string(config, "rest_username", username);
  config_write_string(config, "rest_password", password);
  config_write_int(config, "data_fetch_interval", interval);

  if (config_save(config)) {
    safe_add_log("REST API 配置保存成功\n");
  } else {
    cfg_msg_append("  REST API 配置保存失败\n");
  }
}

static void save_agent_config(void) {
  if (!config) {
    cfg_msg_append("配置管理器未初始化\n");
    return;
  }

  char old_buf[256];

  const char *api_key = LINEEDIT_TEXT(ui_ApiKey);
  char supplier_buf[32] = {0};
  lv_dropdown_get_selected_str(ui_SupplierDropdown, supplier_buf, sizeof(supplier_buf));
  const char *model = ai_agent_get_model_for_supplier(supplier_buf);

  if (config_read_string(config, "agent_supplier", old_buf, sizeof(old_buf))) {
    if (strcmp(old_buf, supplier_buf) != 0)
      cfg_msg_append("  供应商: %s → %s\n", old_buf, supplier_buf);
  } else if (strlen(supplier_buf) > 0) {
    cfg_msg_append("  供应商: (空) → %s\n", supplier_buf);
  }

  if (config_read_string(config, "agent_api_key", old_buf, sizeof(old_buf))) {
    if (strcmp(old_buf, api_key) != 0)
      cfg_msg_append("  API Key: 已更新\n");
  } else if (strlen(api_key) > 0) {
    cfg_msg_append("  API Key: (空) → 已设置\n");
  }

  cfg_msg_append("  模型: %s\n", model);

  config_write_string(config, "agent_api_key", api_key);
  config_write_string(config, "agent_supplier", supplier_buf);
  config_write_string(config, "agent_model", model);

  if (config_save(config)) {
    safe_add_log("AI配置已保存: %s / %s\n", supplier_buf, model);
    ai_agent_load_config(config);
    load_agent_config_to_ui();
  } else {
    cfg_msg_append("  AI配置保存失败\n");
  }
}

/*********************************** 功能开关配置 ***********************************/

// 功能开关 config 键名
#define FEAT_KEY_UART    "feat_uart"
#define FEAT_KEY_BT      "feat_bt"
#define FEAT_KEY_REST    "feat_rest"
#define FEAT_KEY_RPC     "feat_rpc"
#define FEAT_KEY_UPLOAD  "feat_upload"
#define FEAT_KEY_AGENT   "feat_agent"

static void load_feature_toggles(void) {
  if (!config) return;

  // SettingPage 可能尚未加载，switch 对象为 NULL 时跳过 UI 更新
  if (!ui_FetchUartSwitch) return;

  bool val;

  if (config_read_bool(config, FEAT_KEY_UART, &val)) {
    if (val) lv_obj_add_state(ui_FetchUartSwitch, LV_STATE_CHECKED);
    else     lv_obj_remove_state(ui_FetchUartSwitch, LV_STATE_CHECKED);
  } else {
    lv_obj_add_state(ui_FetchUartSwitch, LV_STATE_CHECKED);
  }

  if (config_read_bool(config, FEAT_KEY_BT, &val)) {
    if (val) lv_obj_add_state(ui_FetchBTSwitch, LV_STATE_CHECKED);
    else     lv_obj_remove_state(ui_FetchBTSwitch, LV_STATE_CHECKED);
  } else {
    lv_obj_add_state(ui_FetchBTSwitch, LV_STATE_CHECKED);
  }

  if (config_read_bool(config, FEAT_KEY_REST, &val)) {
    if (val) lv_obj_add_state(ui_FetchRestSwitch, LV_STATE_CHECKED);
    else     lv_obj_remove_state(ui_FetchRestSwitch, LV_STATE_CHECKED);
  } else {
    lv_obj_add_state(ui_FetchRestSwitch, LV_STATE_CHECKED);
  }

  if (config_read_bool(config, FEAT_KEY_RPC, &val)) {
    if (val) lv_obj_add_state(ui_FetchRPCSwitch, LV_STATE_CHECKED);
    else     lv_obj_remove_state(ui_FetchRPCSwitch, LV_STATE_CHECKED);
  } else {
    lv_obj_add_state(ui_FetchRPCSwitch, LV_STATE_CHECKED);
  }

  if (config_read_bool(config, FEAT_KEY_UPLOAD, &val)) {
    if (val) lv_obj_add_state(ui_FetchUploadSwitch, LV_STATE_CHECKED);
    else     lv_obj_remove_state(ui_FetchUploadSwitch, LV_STATE_CHECKED);
  } else {
    lv_obj_add_state(ui_FetchUploadSwitch, LV_STATE_CHECKED);
  }

  if (config_read_bool(config, FEAT_KEY_AGENT, &val)) {
    if (val) lv_obj_add_state(ui_FetchAgentSwitch, LV_STATE_CHECKED);
    else     lv_obj_remove_state(ui_FetchAgentSwitch, LV_STATE_CHECKED);
  } else {
    lv_obj_add_state(ui_FetchAgentSwitch, LV_STATE_CHECKED);
  }

  apply_feature_toggles();
}

static const char *feat_on_off(bool v) { return v ? "开" : "关"; }

static void save_feature_toggles(void) {
  if (!config) return;

  // 读取旧值（写入前），用于比较变化和判断 REST 是否需启停
  // 若配置中尚无这些键（首次存储），默认全部为 true
  bool old_u = true, old_bt = true, old_rest = true;
  bool old_rpc = true, old_upload = true, old_agent = true;
  config_read_bool(config, FEAT_KEY_UART,   &old_u);
  config_read_bool(config, FEAT_KEY_BT,     &old_bt);
  config_read_bool(config, FEAT_KEY_REST,   &old_rest);
  config_read_bool(config, FEAT_KEY_RPC,    &old_rpc);
  config_read_bool(config, FEAT_KEY_UPLOAD, &old_upload);
  config_read_bool(config, FEAT_KEY_AGENT,  &old_agent);

  // 读取新值
  bool new_u = lv_obj_has_state(ui_FetchUartSwitch, LV_STATE_CHECKED);
  bool new_bt = lv_obj_has_state(ui_FetchBTSwitch, LV_STATE_CHECKED);
  bool new_rest = lv_obj_has_state(ui_FetchRestSwitch, LV_STATE_CHECKED);
  bool new_rpc = lv_obj_has_state(ui_FetchRPCSwitch, LV_STATE_CHECKED);
  bool new_upload = lv_obj_has_state(ui_FetchUploadSwitch, LV_STATE_CHECKED);
  bool new_agent = lv_obj_has_state(ui_FetchAgentSwitch, LV_STATE_CHECKED);

  // 保存
  config_write_bool(config, FEAT_KEY_UART,   new_u);
  config_write_bool(config, FEAT_KEY_BT,     new_bt);
  config_write_bool(config, FEAT_KEY_REST,   new_rest);
  config_write_bool(config, FEAT_KEY_RPC,    new_rpc);
  config_write_bool(config, FEAT_KEY_UPLOAD, new_upload);
  config_write_bool(config, FEAT_KEY_AGENT,  new_agent);
  config_save(config);

  // 逐项列出变更
  const struct { const char *name; bool old_v; bool new_v; } feats[] = {
    {"串口",      old_u,    new_u},
    {"蓝牙",      old_bt,   new_bt},
    {"REST API",  old_rest, new_rest},
    {"远程控制",  old_rpc,  new_rpc},
    {"数据上传",  old_upload, new_upload},
    {"AI功能",    old_agent, new_agent},
  };
  bool has_change = false;
  for (int i = 0; i < 6; i++) {
    if (feats[i].old_v != feats[i].new_v) {
      cfg_msg_append("  %s: %s → %s\n",
                     feats[i].name,
                     feat_on_off(feats[i].old_v),
                     feat_on_off(feats[i].new_v));
      has_change = true;
    }
  }
  if (!has_change) {
    cfg_msg_append("  (无变化)\n");
  }

  apply_feature_toggles();

  // REST API 启停（仅在开关真正变化时操作）
  if (new_rest && !old_rest) {
    const char *url = LINEEDIT_TEXT(ui_RestServer);
    const char *user = LINEEDIT_TEXT(ui_RestUsername);
    const char *pass = LINEEDIT_TEXT(ui_RestPassword);
    if (url && user && pass && strlen(url) > 0 && strlen(user) > 0 && strlen(pass) > 0) {
      tb_rest_init(url, user, pass);
      int interval = atoi(LINEEDIT_TEXT(ui_RestFetchInterval));
      if (interval < 10) interval = 10;
      tb_rest_start_thread(interval);
      cfg_msg_append("  → REST API 数据获取已启动\n");
    }
  } else if (!new_rest && old_rest) {
    tb_rest_stop_thread();
    cfg_msg_append("  → REST API 数据获取已停止\n");
  }

  // 蓝牙启停（仅在开关真正变化时操作）
  if (new_bt && !old_bt) {
    if (ble_controller_init()) {
      cfg_msg_append("  → 蓝牙遥控器已启动\n");
    } else {
      cfg_msg_append("  → 蓝牙遥控器启动失败（模块可能未连接）\n");
    }
  } else if (!new_bt && old_bt) {
    ble_controller_deinit();
    cfg_msg_append("  → 蓝牙遥控器已停止\n");
  }

  // UART串口启停（仅在开关真正变化时操作）
  if (new_u && !old_u) {
    if (uart_controller_init()) {
      cfg_msg_append("  → UART串口已启动\n");
    } else {
      cfg_msg_append("  → UART串口启动失败（USB串口设备可能未连接）\n");
    }
  } else if (!new_u && old_u) {
    uart_controller_deinit();
    cfg_msg_append("  → UART串口已停止\n");
  }

  // MQTT 相关功能开关（RPC/上传）变更且新状态为开 → 立即触发重连
  if (((new_rpc && !old_rpc) || (new_upload && !old_upload))
      && !mqtt_is_connected()) {
    cfg_msg_append("  → MQTT 功能已开启，触发重连...\n");
    scheduler_trigger_mqtt_reconnect();
  }
}

// 根据功能开关控制页面标签可见性
// 如果当前激活的标签页被隐藏，自动切回 Tab0（监测）
static void apply_feature_toggles(void) {
  if (!ui_MainTabView) return;

  lv_obj_t *tab_bar = lv_tabview_get_tab_bar(ui_MainTabView);
  if (!tab_bar) return;

  uint32_t tab_count = lv_obj_get_child_cnt(tab_bar);

  // Tab 索引: 0=监测, 1=数据, 2=分析(AI), 3=控制(RPC)
  bool agent_on = lv_obj_has_state(ui_FetchAgentSwitch, LV_STATE_CHECKED);
  bool rpc_on   = lv_obj_has_state(ui_FetchRPCSwitch, LV_STATE_CHECKED);

  bool need_switch_back = false;

  // 隐藏/显示 Tab2 (分析/AI) 按钮
  if (tab_count > 2) {
    lv_obj_t *tab2_btn = lv_obj_get_child(tab_bar, 2);
    if (tab2_btn) {
      if (agent_on) {
        lv_obj_remove_flag(tab2_btn, LV_OBJ_FLAG_HIDDEN);
      } else {
        lv_obj_add_flag(tab2_btn, LV_OBJ_FLAG_HIDDEN);
        if (lv_tabview_get_tab_active(ui_MainTabView) == 2)
          need_switch_back = true;
      }
    }
  }

  // 隐藏/显示 Tab3 (控制/RPC) 按钮
  if (tab_count > 3) {
    lv_obj_t *tab3_btn = lv_obj_get_child(tab_bar, 3);
    if (tab3_btn) {
      if (rpc_on) {
        lv_obj_remove_flag(tab3_btn, LV_OBJ_FLAG_HIDDEN);
      } else {
        lv_obj_add_flag(tab3_btn, LV_OBJ_FLAG_HIDDEN);
        if (lv_tabview_get_tab_active(ui_MainTabView) == 3)
          need_switch_back = true;
      }
    }
  }

  // 如果当前标签页被隐藏了，切回第一页（监测）
  if (need_switch_back) {
    lv_tabview_set_active(ui_MainTabView, 0, LV_ANIM_OFF);
  }
}

/*********************************** 配置变更检测 ***********************************/

// 比较 UI 输入值与 config 存储值，返回变更标记位掩码
static uint32_t detect_config_changes(void) {
  if (!config) return 0;

  uint32_t changes = 0;
  char old_buf[256];
  int old_int;

  // --- MQTT 配置检测 ---
  const char *ui_server     = LINEEDIT_TEXT(ui_MqttServer);
  const char *ui_port       = LINEEDIT_TEXT(ui_MqttPort);
  const char *ui_gw_token   = LINEEDIT_TEXT(ui_MqttGatewayToken);
  const char *ui_client_id  = LINEEDIT_TEXT(ui_MqttClientID);

  if (config_read_string(config, "mqtt_server", old_buf, sizeof(old_buf))) {
    if (strcmp(old_buf, ui_server) != 0) changes |= CFG_CHANGED_MQTT;
  } else if (strlen(ui_server) > 0) {
    changes |= CFG_CHANGED_MQTT;
  }

  if (!(changes & CFG_CHANGED_MQTT)) {
    if (config_read_int(config, "mqtt_port", &old_int)) {
      if (old_int != atoi(ui_port)) changes |= CFG_CHANGED_MQTT;
    } else if (strlen(ui_port) > 0) {
      changes |= CFG_CHANGED_MQTT;
    }
  }

  if (!(changes & CFG_CHANGED_MQTT)) {
    if (config_read_string(config, "mqtt_gateway_token", old_buf, sizeof(old_buf))) {
      if (strcmp(old_buf, ui_gw_token) != 0) changes |= CFG_CHANGED_MQTT;
    } else if (strlen(ui_gw_token) > 0) {
      changes |= CFG_CHANGED_MQTT;
    }
  }

  if (!(changes & CFG_CHANGED_MQTT)) {
    if (config_read_string(config, "mqtt_client_id", old_buf, sizeof(old_buf))) {
      if (strcmp(old_buf, ui_client_id) != 0) changes |= CFG_CHANGED_MQTT;
    } else if (strlen(ui_client_id) > 0) {
      changes |= CFG_CHANGED_MQTT;
    }
  }

  // --- REST API 配置检测 ---
  const char *ui_rest_url  = LINEEDIT_TEXT(ui_RestServer);
  const char *ui_rest_user = LINEEDIT_TEXT(ui_RestUsername);
  const char *ui_rest_pass = LINEEDIT_TEXT(ui_RestPassword);
  const char *ui_interval  = LINEEDIT_TEXT(ui_RestFetchInterval);

  if (config_read_string(config, "rest_server_url", old_buf, sizeof(old_buf))) {
    if (strcmp(old_buf, ui_rest_url) != 0) changes |= CFG_CHANGED_REST;
  } else if (strlen(ui_rest_url) > 0) {
    changes |= CFG_CHANGED_REST;
  }

  if (!(changes & CFG_CHANGED_REST)) {
    if (config_read_string(config, "rest_username", old_buf, sizeof(old_buf))) {
      if (strcmp(old_buf, ui_rest_user) != 0) changes |= CFG_CHANGED_REST;
    } else if (strlen(ui_rest_user) > 0) {
      changes |= CFG_CHANGED_REST;
    }
  }

  if (!(changes & CFG_CHANGED_REST)) {
    if (config_read_string(config, "rest_password", old_buf, sizeof(old_buf))) {
      if (strcmp(old_buf, ui_rest_pass) != 0) changes |= CFG_CHANGED_REST;
    } else if (strlen(ui_rest_pass) > 0) {
      changes |= CFG_CHANGED_REST;
    }
  }

  if (!(changes & CFG_CHANGED_REST)) {
    if (config_read_int(config, "data_fetch_interval", &old_int)) {
      if (old_int != atoi(ui_interval)) changes |= CFG_CHANGED_REST;
    }
  }

  // --- Agent 配置检测 ---
  const char *ui_api_key = LINEEDIT_TEXT(ui_ApiKey);
  char ui_supplier[32] = {0};
  lv_dropdown_get_selected_str(ui_SupplierDropdown, ui_supplier, sizeof(ui_supplier));

  if (config_read_string(config, "agent_api_key", old_buf, sizeof(old_buf))) {
    if (strcmp(old_buf, ui_api_key) != 0) changes |= CFG_CHANGED_AGENT;
  } else if (strlen(ui_api_key) > 0) {
    changes |= CFG_CHANGED_AGENT;
  }

  if (!(changes & CFG_CHANGED_AGENT)) {
    if (config_read_string(config, "agent_supplier", old_buf, sizeof(old_buf))) {
      if (strcmp(old_buf, ui_supplier) != 0) changes |= CFG_CHANGED_AGENT;
    } else if (strlen(ui_supplier) > 0) {
      changes |= CFG_CHANGED_AGENT;
    }
  }

  // --- 功能开关检测 ---
  bool old_feat;
  bool ui_feat;

  ui_feat = lv_obj_has_state(ui_FetchUartSwitch, LV_STATE_CHECKED);
  if (config_read_bool(config, FEAT_KEY_UART, &old_feat)) {
    if (old_feat != ui_feat) changes |= CFG_CHANGED_FEAT;
  } else if (!ui_feat) {
    changes |= CFG_CHANGED_FEAT; // 默认是开，用户关了
  }

  if (!(changes & CFG_CHANGED_FEAT)) {
    ui_feat = lv_obj_has_state(ui_FetchBTSwitch, LV_STATE_CHECKED);
    if (config_read_bool(config, FEAT_KEY_BT, &old_feat)) {
      if (old_feat != ui_feat) changes |= CFG_CHANGED_FEAT;
    } else if (!ui_feat) {
      changes |= CFG_CHANGED_FEAT;
    }
  }

  if (!(changes & CFG_CHANGED_FEAT)) {
    ui_feat = lv_obj_has_state(ui_FetchRestSwitch, LV_STATE_CHECKED);
    if (config_read_bool(config, FEAT_KEY_REST, &old_feat)) {
      if (old_feat != ui_feat) changes |= CFG_CHANGED_FEAT;
    } else if (!ui_feat) {
      changes |= CFG_CHANGED_FEAT;
    }
  }

  if (!(changes & CFG_CHANGED_FEAT)) {
    ui_feat = lv_obj_has_state(ui_FetchRPCSwitch, LV_STATE_CHECKED);
    if (config_read_bool(config, FEAT_KEY_RPC, &old_feat)) {
      if (old_feat != ui_feat) changes |= CFG_CHANGED_FEAT;
    } else if (!ui_feat) {
      changes |= CFG_CHANGED_FEAT;
    }
  }

  if (!(changes & CFG_CHANGED_FEAT)) {
    ui_feat = lv_obj_has_state(ui_FetchUploadSwitch, LV_STATE_CHECKED);
    if (config_read_bool(config, FEAT_KEY_UPLOAD, &old_feat)) {
      if (old_feat != ui_feat) changes |= CFG_CHANGED_FEAT;
    } else if (!ui_feat) {
      changes |= CFG_CHANGED_FEAT;
    }
  }

  if (!(changes & CFG_CHANGED_FEAT)) {
    ui_feat = lv_obj_has_state(ui_FetchAgentSwitch, LV_STATE_CHECKED);
    if (config_read_bool(config, FEAT_KEY_AGENT, &old_feat)) {
      if (old_feat != ui_feat) changes |= CFG_CHANGED_FEAT;
    } else if (!ui_feat) {
      changes |= CFG_CHANGED_FEAT;
    }
  }

  return changes;
}

/*********************************** 连接测试（后台线程） ***********************************/

// MQTT 连接测试结果
typedef struct {
  bool success;
  char message[128];
} conn_test_result_t;

static void mqtt_test_update_ui(lv_timer_t *timer) {
  conn_test_result_t *r = (conn_test_result_t *)timer->user_data;
  if (r) {
    cfg_msg_append("  MQTT: %s\n", r->message);
    free(r);
  }
  lv_timer_del(timer);
}

static void *mqtt_test_thread_func(void *arg) {
  (void)arg;
  conn_test_result_t *result = (conn_test_result_t *)malloc(sizeof(conn_test_result_t));
  if (!result) return NULL;

  // 重新加载MQTT配置并尝试连接
  mqtt_state_t state = mqtt_get_connection_state();

  if (state == MQTT_STATE_CONNECTED) {
    snprintf(result->message, sizeof(result->message), "已连接 (无需重连)");
    result->success = true;
  } else if (state == MQTT_STATE_CONNECTING) {
    snprintf(result->message, sizeof(result->message), "正在连接中...");
    result->success = false;
  } else {
    // 尝试启动连接
    if (mqtt_start_connection()) {
      snprintf(result->message, sizeof(result->message), "连接请求已发送，等待连接...");
      result->success = true;
    } else {
      snprintf(result->message, sizeof(result->message), "连接启动失败");
      result->success = false;
    }
  }

  lv_timer_create(mqtt_test_update_ui, 0, result);
  return NULL;
}

static void test_mqtt_connection_async(void) {
  cfg_msg_append("  正在测试MQTT连接...\n");
  pthread_t tid;
  if (pthread_create(&tid, NULL, mqtt_test_thread_func, NULL) == 0) {
    pthread_detach(tid);
  } else {
    cfg_msg_append("  MQTT: 无法创建测试线程\n");
  }
}

static void rest_test_update_ui(lv_timer_t *timer) {
  conn_test_result_t *r = (conn_test_result_t *)timer->user_data;
  if (r) {
    cfg_msg_append("  REST API: %s\n", r->message);
    free(r);
  }
  lv_timer_del(timer);
}

static void *rest_test_thread_func(void *arg) {
  (void)arg;
  conn_test_result_t *result = (conn_test_result_t *)malloc(sizeof(conn_test_result_t));
  if (!result) return NULL;

  // 使用当前 UI 中的配置进行登录测试
  const char *url = LINEEDIT_TEXT(ui_RestServer);
  const char *user = LINEEDIT_TEXT(ui_RestUsername);
  const char *pass = LINEEDIT_TEXT(ui_RestPassword);

  if (strlen(url) == 0 || strlen(user) == 0 || strlen(pass) == 0) {
    snprintf(result->message, sizeof(result->message), "配置不完整，跳过测试");
    result->success = false;
  } else if (tb_rest_init(url, user, pass)) {
    if (tb_rest_login()) {
      snprintf(result->message, sizeof(result->message), "登录成功");

      // 启动数据获取
      int interval = atoi(LINEEDIT_TEXT(ui_RestFetchInterval));
      if (interval < 10) interval = 10;
      if (tb_rest_start_thread(interval)) {
        safe_add_log("REST API 数据获取已启动\n");
      }
      result->success = true;
    } else {
      snprintf(result->message, sizeof(result->message), "登录失败，请检查地址和凭据");
      result->success = false;
    }
  } else {
    snprintf(result->message, sizeof(result->message), "初始化失败");
    result->success = false;
  }

  lv_timer_create(rest_test_update_ui, 0, result);
  return NULL;
}

static void test_rest_connection_async(void) {
  cfg_msg_append("  正在测试REST API连接...\n");
  pthread_t tid;
  if (pthread_create(&tid, NULL, rest_test_thread_func, NULL) == 0) {
    pthread_detach(tid);
  } else {
    cfg_msg_append("  REST API: 无法创建测试线程\n");
  }
}

static void agent_test_update_ui(lv_timer_t *timer) {
  conn_test_result_t *r = (conn_test_result_t *)timer->user_data;
  if (r) {
    cfg_msg_append("  Agent: %s\n", r->message);
    free(r);
  }
  lv_timer_del(timer);
}

static void *agent_test_thread_func(void *arg) {
  (void)arg;
  conn_test_result_t *result = (conn_test_result_t *)malloc(sizeof(conn_test_result_t));
  if (!result) return NULL;

  // 获取当前供应商的 API 主机名进行 ping 测试
  char supplier_buf[32] = {0};
  lv_dropdown_get_selected_str(ui_SupplierDropdown, supplier_buf, sizeof(supplier_buf));

  const ai_supplier_mapping_t *sup = ai_agent_find_supplier(supplier_buf);
  if (!sup || !sup->base_url) {
    snprintf(result->message, sizeof(result->message), "未知供应商，跳过测试");
    result->success = false;
  } else {
    // 从 URL 中提取主机名
    const char *start = strstr(sup->base_url, "://");
    start = start ? start + 3 : sup->base_url;
    char host[128] = {0};
    int i = 0;
    while (start[i] && start[i] != '/' && start[i] != ':' && i < 127) {
      host[i] = start[i];
      i++;
    }
    host[i] = '\0';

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
      snprintf(result->message, sizeof(result->message), "连接 %s 成功", host);
    else
      snprintf(result->message, sizeof(result->message), "连接 %s 失败", host);
  }

  lv_timer_create(agent_test_update_ui, 0, result);
  return NULL;
}

static void test_agent_connection_async(void) {
  cfg_msg_append("  正在测试Agent连接...\n");
  pthread_t tid;
  if (pthread_create(&tid, NULL, agent_test_thread_func, NULL) == 0) {
    pthread_detach(tid);
  } else {
    cfg_msg_append("  Agent: 无法创建测试线程\n");
  }
}

/*********************************** 统一保存配置按钮 ***********************************/

void OnSaveCfgBtnClick(lv_event_t *e) {
  (void)e;
  if (!config) return;

  uint32_t changes = detect_config_changes();
  if (changes == 0) {
    cs_show_save_msg("无配置变更");
    return;
  }

  // 保存各模块配置（内部仍用 cfg_msg_append 写详细日志）
  if (changes & CFG_CHANGED_MQTT) {
    save_mqtt_config();
    test_mqtt_connection_async();
  }
  if (changes & CFG_CHANGED_REST) {
    save_rest_config();
    test_rest_connection_async();
  }
  if (changes & CFG_CHANGED_AGENT) {
    save_agent_config();
    test_agent_connection_async();
    ai_agent_start_initial();
  }
  if (changes & CFG_CHANGED_FEAT) {
    save_feature_toggles();
  }

  // 推送摘要消息（5s 后自动消失）
  cs_show_save_msg("配置已保存，正在重连...");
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
  update_sensor_data_at_time(deviceType, v1, 0, 0, date_str, hour_slot, false);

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
  lv_dropdown_clear_options(ui_DetailMonthDropdown);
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
    lv_dropdown_clear_options(ui_DetailMonthDropdown);
    lv_dropdown_clear_options(ui_DetailDayDropdown);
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
  lv_dropdown_clear_options(ui_DetailDayDropdown);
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
    lv_dropdown_clear_options(ui_DetailDayDropdown);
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

// ─── 传感器/电机电源开关回调（所有开关共用，user_data = switch_defs 索引）───
void OnSensorPowerSwitch(lv_event_t *e) {
  lv_obj_t *sw = lv_event_get_target(e);
  int sw_idx = (int)(intptr_t)lv_event_get_user_data(e);

  // RPC 远程更新也会触发 LV_EVENT_VALUE_CHANGED，跳过以避免重复发布
  if (is_rpc_updating) return;

  bool state = lv_obj_has_state(sw, LV_STATE_CHECKED);

  // 更新内部开关状态
  rpc_set_switch_state(sw_idx, state);

  // 发布到 MQTT（异步，不阻塞 UI）
  if (mqtt_is_connected()) {
    mqtt_publish_all_switches();
  }
}

// SquareLine 为电机开关生成的事件分发器调用此函数（LV_EVENT_CLICKED）
// 实际逻辑已由 OnSensorPowerSwitch 处理（LV_EVENT_VALUE_CHANGED），此处保留空实现
void OnMotorPowerSwitch(lv_event_t *e) {
  (void)e;
}

void update_all_charts() {
  if (!data_loaded)
    return;

  // 主页 TodayChart 始终使用当前日期
  time_t now = time(NULL);
  struct tm *tm_info = localtime(&now);
  char today_str[11];
  snprintf(today_str, sizeof(today_str), "%04d-%02d-%02d",
           tm_info->tm_year + 1900, tm_info->tm_mon + 1, tm_info->tm_mday);

  // DetailPage DetailChart 使用下拉框选中的日期
  char year_buf[16];
  lv_dropdown_get_selected_str(ui_DetailYearDropdown, year_buf, sizeof(year_buf));

  char month_buf[16];
  lv_dropdown_get_selected_str(ui_DetailMonthDropdown, month_buf, sizeof(month_buf));

  char day_buf[16];
  lv_dropdown_get_selected_str(ui_DetailDayDropdown, day_buf, sizeof(day_buf));

  char selected_str[11];
  snprintf(selected_str, sizeof(selected_str), "%s-%s-%s", year_buf, month_buf, day_buf);

  // 更新 MainPage Tab2 的 6 个 TodayChart（当前日期）
  update_chart_data(ui_TempTodayChart,            SENSOR_TEMPERATURE,      today_str);
  update_chart_data(ui_HumiTodayChart,            SENSOR_HUMIDITY,         today_str);
  update_chart_data(ui_LightTodayChart,           SENSOR_LIGHT,            today_str);
  update_chart_data(ui_DissolvedOxygenTodayChart, SENSOR_DISSOLVED_OXYGEN, today_str);
  update_chart_data(ui_PHTodayChart,              SENSOR_PH,               today_str);
  update_chart_data(ui_TurbidityTodayChart,       SENSOR_TURBIDITY,        today_str);

  // 更新 DetailPage 的 6 个 DetailChart（选中日期）
  update_chart_data(ui_TempDetailChart,            SENSOR_TEMPERATURE,      selected_str);
  update_chart_data(ui_HumiDetailChart,            SENSOR_HUMIDITY,         selected_str);
  update_chart_data(ui_LightDetailChart,           SENSOR_LIGHT,            selected_str);
  update_chart_data(ui_DissolvedOxygenDetailChart, SENSOR_DISSOLVED_OXYGEN, selected_str);
  update_chart_data(ui_PHDetailChart,              SENSOR_PH,               selected_str);
  update_chart_data(ui_TurbidityDetailChart,       SENSOR_TURBIDITY,        selected_str);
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

    lv_obj_t *user_bubble = create_formatted_bubble(
        ui_AgentChatContainer,
        selected_text,
        lv_color_hex(0x3256DC),
        lv_color_hex(0xFFFFFF),
        font,
        false);  // fill_width: 用户消息自适应宽度
    if (user_bubble) {
        lv_obj_scroll_to_view(user_bubble, LV_ANIM_ON);
    }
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

        // RightArea 宽度：63% → 97%
        lv_anim_init(&a);
        lv_anim_set_var(&a, ui_RightContainer);
        lv_anim_set_exec_cb(&a, anim_width_pct_cb);
        lv_anim_set_values(&a, 63, 97);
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
#include "video_player.h"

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
