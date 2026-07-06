// main.c - 主程序入口（更新版）- 移除重复的RPC变量定义
#include "lv_conf.h"
#include "lvgl/lvgl.h"
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <time.h>
#include <unistd.h>

#include "./ui/ui.h"
#include "ai_agent.h"
#include "config_manager.h"
#include "device_manager.h"
#include "device_registry.h"
#include "http_client.h"
#include "mqtt_manager.h"
#include "rpc_queue_manager.h"
#include "sensor_data_manager.h"
#include "sync_time.h"
#include "task_scheduler.h"
#include "tb_rest_api.h"
#include "video_player.h"
#include "ble_controller.h"
#include "uart_controller.h"

/*********************************** 宏定义 ***********************************/
#define RPC_QUEUE_SIZE 10
// #define LOG_BUFFER_SIZE 256
#define BACKTRACE_SIZE 16

/*********************************** 全局变量 ***********************************/
device_status_t devices[MAX_DEVICES];
int device_count = 0;

config_manager_t *config = NULL;

lv_font_t *font;
lv_timer_t *time_timer = NULL;
lv_timer_t *sync_status_timer = NULL;

bool data_loaded = false;

/*********************************** 函数声明 ***********************************/
void add_log(const char *format, ...);
extern void ui_video_set_current_file(const char *path);  // 来自 ui_events.c
extern void ui_video_set_playing(bool playing);           // 来自 ui_events.c
extern void ui_video_timers_start(void);                  // 来自 ui_events.c
// static void update_mqtt_status_display(void);
static void update_sync_status_display(void);
static void update_time_display(void);
static void lv_io_init(void);
static void ex_custom_style(void);

static void on_mqtt_connected(bool connected);
static void delayed_send_initial_states(lv_timer_t *timer);
static void mqtt_heartbeat_callback(lv_timer_t *timer);
static void monitor_mqtt_connection(lv_timer_t *timer);
static const char *mqtt_state_to_string(mqtt_state_t state);

// REST API相关
static void fetch_sensor_data_timer_cb(lv_timer_t *timer);
static bool init_rest_api(void);

/*********************************** 日志显示相关 ***********************************/
void add_log(const char *format, ...) {
  char buffer[LOG_BUFFER_SIZE];
  va_list args;
  va_start(args, format);
  vsnprintf(buffer, LOG_BUFFER_SIZE, format, args);
  va_end(args);
  safe_add_log("%s", buffer);
}

static void update_mqtt_status_display(void) {
  static mqtt_state_t last_state = MQTT_STATE_DISCONNECTED;
  mqtt_state_t current_state = mqtt_get_connection_state();

  if (current_state != last_state) {
    const char *state_str = mqtt_get_state_string();
    if (current_state == MQTT_STATE_CONNECTED)
      add_log("MQTT: %s\n", state_str);
    else if (current_state == MQTT_STATE_ERROR)
      add_log("MQTT连接错误\n");
    else
      add_log("MQTT: %s\n", state_str);

    last_state = current_state;
  }
}

static void update_sync_status_display(void) {
  static sync_status_t last_status = SYNC_NOT_STARTED;
  static int retry_count = 0;
  sync_status_t current_status = get_sync_status_enum();
  const char *status_msg = get_sync_status();

  if (current_status != last_status) {
    if (current_status == SYNC_SUCCESS) {
      time_t synced_time = get_last_synced_time();
      struct tm *tm_info = localtime(&synced_time);
      char time_str[20];
      strftime(time_str, sizeof(time_str), "%Y-%m-%d %H:%M:%S", tm_info);
      add_log("%s (%s)\n", status_msg, time_str);

      if (sync_status_timer) {
        lv_timer_del(sync_status_timer);
        sync_status_timer = NULL;
      }
    } else if (current_status == SYNC_IN_PROGRESS) {
      if (retry_count < 3) {
        add_log("%s\n", status_msg);
        retry_count++;
      }
    } else if (current_status == SYNC_FAILED) {
      add_log("%s\n", status_msg);
    }
    last_status = current_status;
  }
}

/*********************************** 时间管理 ***********************************/
static void update_time_display(void) {
  time_t now = time(NULL);
  struct tm *tm_info = localtime(&now);
  char time_str[20];
  strftime(time_str, sizeof(time_str), "%Y-%m-%d %H:%M:%S", tm_info);
  lv_label_set_text(ui_Time, time_str);
  device_time_update();
}

/*********************************** UI初始化 ***********************************/
static void lv_io_init(void) {
  const char *device = getenv("LV_LINUX_FBDEV_DEVICE");
  if (!device)
    device = "/dev/fb0";

  lv_display_t *disp = lv_linux_fbdev_create();
  if (!disp) {
    printf("Failed to create display\n");
    return;
  }

  lv_linux_fbdev_set_file(disp, device);

  lv_indev_t *touch = lv_evdev_create(LV_INDEV_TYPE_POINTER, "/dev/input/event0");
  if (touch) {
    lv_evdev_set_calibration(touch, 0, 0, 1024, 600);
  }
}

// 长按顶栏进入调试页面
static void on_topbar_long_press(lv_event_t *e) {
  lv_event_code_t code = lv_event_get_code(e);
  if (code == LV_EVENT_LONG_PRESSED) {
    _ui_screen_change(&ui_DebugPage, LV_SCR_LOAD_ANIM_MOVE_BOTTOM, 512, 0, &ui_DebugPage_screen_init);
  }
}

// ImageSource 宽度变化时保持 16:9 高度，并触发 LVGL 内部 STRETCH 重新计算
static void image_source_resize_cb(lv_event_t *e)
{
    lv_obj_t *img = lv_event_get_target(e);
    lv_coord_t w = lv_obj_get_width(img);
    if (w <= 0) return;
    lv_coord_t h = w * 9 / 16;
    if (lv_obj_get_height(img) != h) {
        lv_obj_set_height(img, h);
    }
    // 切换 align 绕过 early-return，让 LVGL 内部 STRETCH 重新计算 scale
    lv_image_set_inner_align(img, LV_IMAGE_ALIGN_DEFAULT);
    lv_image_set_inner_align(img, LV_IMAGE_ALIGN_STRETCH);
}

// AlbumPage 加载时填充视频文件列表并自动选中第一个
static void on_album_page_load(lv_event_t *e) {
  (void)e;
  video_file_entry_t files[100];
  int count = video_list_files("./video", files, 100);

  if (count <= 0) {
    lv_dropdown_clear_options(ui_AlbumVideoFilesDropdown);
    lv_dropdown_set_options(ui_AlbumVideoFilesDropdown, "无视频文件");
    return;
  }

  // 构建选项字符串（LVGL 用 \n 分隔）
  char options[4096] = "";
  for (int i = 0; i < count; i++) {
    if (i > 0) strcat(options, "\n");
    strcat(options, files[i].filename);
  }
  lv_dropdown_set_options(ui_AlbumVideoFilesDropdown, options);
  lv_dropdown_set_selected(ui_AlbumVideoFilesDropdown, 0);

  // 打开第一个文件并直接播放
  char filepath[512];
  snprintf(filepath, sizeof(filepath), "./video/%s", files[0].filename);
  if (video_open(filepath)) {
    ui_video_set_current_file(filepath);
    ui_video_timers_start();
    video_play();
    ui_video_set_playing(true);
    printf("[VideoPlayer] Auto-play: %s\n", filepath);
  }
}

// AlbumPage 离开时暂停视频
static void on_album_page_unload(lv_event_t *e) {
  (void)e;
  video_pause();
  ui_video_set_playing(false);
  printf("[VideoPlayer] AlbumPage left, paused\n");
}

static void ex_custom_style() {
  if (ui_LogDisplayer) {
    lv_obj_set_style_text_font(ui_LogDisplayer, font, 0);
  }

  // 长按顶栏进入调试页
  if (ui_MainTopBar) {
    lv_obj_add_event_cb(ui_MainTopBar, on_topbar_long_press, LV_EVENT_ALL, NULL);
  }

  // 旧的 infoLabels 已在 UI 重构中移除，保留注释以便后续恢复
  // lv_obj_t *infoLabels[7] = {ui_LabelInfoPump, ui_LabelInfoFertilizer, ui_LabelInfoPesticide, ui_LabelInfoLight, ui_LabelInfoCurlDoor, ui_LabelInfoDustDown, ui_LabelInfoCO2};
  // for (int i = 0; i < 7; i++) { ... }

  // === AI 分析标签页 (Tab3) 字体修复 ===
  if (ui_ChatBubble) {
    lv_obj_set_style_text_font(ui_ChatBubble, font, 0);
  }

  if (ui_ResponseBubble) {
    lv_obj_set_style_text_font(ui_ResponseBubble, font, 0);
  }

  // 选项按钮标签 (Opt1~3)
  lv_obj_t *optLabels[3] = {ui_OptBtnLabel, ui_OptBtnLabel1, ui_OptBtnLabel2};
  for (int i = 0; i < 3; i++) {
    if (optLabels[i]) {
      lv_obj_set_style_text_font(optLabels[i], font, 0);
    }
  }

  // === 摄像控制标签页 (Tab4) 字体修复 ===
  if (ui_CaptureTimeLabel) {
    lv_obj_set_style_text_font(ui_CaptureTimeLabel, font, 0);
  }

  if (ui_DeviceNumLabel) {
    lv_obj_set_style_text_font(ui_DeviceNumLabel, font, 0);
  }

  // 摄像头按钮标签
  lv_obj_t *camLabels[3] = {ui_CamCaptureBtnLabel, ui_CamHistoryBtnLabel, ui_CamPowerBtnLabel};
  for (int i = 0; i < 3; i++) {
    if (camLabels[i]) {
      lv_obj_set_style_text_font(camLabels[i], font, 0);
    }
  }

  // 更新 AI 供应商下拉选项（6 个，覆盖 SquareLine 默认的 3 个）
  if (ui_SupplierDropdown) {
    lv_dropdown_set_options(ui_SupplierDropdown,
        "DeepSeek\nDouBao\nChatGPT\nMoonshot\nZhipu\nQwen");
  }

  // AI 分析页初始状态：显示一个"打个招呼"按钮，隐藏多余按钮
  if (ui_OptBtnLabel) {
    lv_label_set_text(ui_OptBtnLabel, "打个招呼");
  }
  if (ui_AgentCtrlOptBtn1) {
    lv_obj_add_flag(ui_AgentCtrlOptBtn1, LV_OBJ_FLAG_HIDDEN);
  }
  if (ui_AgentCtrlOptBtn2) {
    lv_obj_add_flag(ui_AgentCtrlOptBtn2, LV_OBJ_FLAG_HIDDEN);
  }

  // === Debug 页面字体修复 ===
  if (ui_ValueLabel) {
    lv_obj_set_style_text_font(ui_ValueLabel, font, 0);
  }

  // Debug 页面传感器下拉框字体
  if (ui_DebugDeviceDropdown) {
    lv_obj_set_style_text_font(ui_DebugDeviceDropdown, font, 0);
  }

  // 折叠按钮标签字体
  if (ui_FoldBtnLabel) {
    lv_obj_set_style_text_font(ui_FoldBtnLabel, font, 0);
  }

  // ImageSource 宽度变化时自动计算 16:9 高度
  if (ui_CamVideoSourceImg) {
    lv_obj_add_event_cb(ui_CamVideoSourceImg, image_source_resize_cb, LV_EVENT_SIZE_CHANGED, NULL);
    // 初始化时触发一次
    lv_obj_send_event(ui_CamVideoSourceImg, LV_EVENT_SIZE_CHANGED, NULL);
  }

  // 视频播放器 AlbumPage 初始化
  if (ui_AlbumVolumnSlider) {
    lv_slider_set_range(ui_AlbumVolumnSlider, 0, 100);
    lv_slider_set_value(ui_AlbumVolumnSlider, 80, LV_ANIM_OFF);  // 默认音量 80%
  }
  if (ui_AlbumProgressSlider) {
    lv_slider_set_range(ui_AlbumProgressSlider, 0, 100);
    lv_slider_set_value(ui_AlbumProgressSlider, 0, LV_ANIM_OFF);
  }

  // AlbumPage 加载时自动填充视频文件列表，离开时暂停
  if (ui_AlbumPage) {
    lv_obj_add_event_cb(ui_AlbumPage, on_album_page_load, LV_EVENT_SCREEN_LOADED, NULL);
    lv_obj_add_event_cb(ui_AlbumPage, on_album_page_unload, LV_EVENT_SCREEN_UNLOADED, NULL);
  }

  // === 设置页面 CfgMsgTextArea 日志区域字体 ===
  if (ui_CfgMsgTextArea) {
    lv_obj_set_style_text_font(ui_CfgMsgTextArea, font, 0);
  }
}

/*********************************** MQTT连接管理 ***********************************/
static void on_mqtt_connected(bool connected) {
  static lv_timer_t *init_timer = NULL;

  if (connected) {
    add_log("MQTT连接成功\n");

    // 如果已有定时器，先删除
    if (init_timer) {
      lv_timer_del(init_timer);
      init_timer = NULL;
    }

    // 延迟3秒再发送初始状态，确保连接稳定
    init_timer = lv_timer_create(delayed_send_initial_states, 3000, NULL);
  } else {
    add_log("MQTT连接断开\n");

    // 连接断开时重置标志，以便重连后重新发送
    static bool already_sent = false;
    already_sent = false;
  }
}

static void delayed_send_initial_states(lv_timer_t *timer) {
  if (!mqtt_is_connected()) {
    printf("MQTT未连接，延迟发送初始状态\n");

    static int retry_count = 0;
    if (retry_count < 3) {
      retry_count++;
      lv_timer_set_repeat_count(timer, 1);
      return;
    } else {
      printf("重试3次后仍无法发送初始状态\n");
      retry_count = 0;
    }
    return;
  }

  static bool already_sent = false;
  if (already_sent)
    return;

  already_sent = true;

  // 一次性发布所有开关状态为网关自身属性
  if (mqtt_publish_all_switches()) {
    add_log("已发送开关初始状态\n");
  } else {
    add_log("发送开关初始状态失败\n");
  }

  lv_timer_del(timer);
}

static void mqtt_heartbeat_callback(lv_timer_t *timer) {
  static int counter = 0;
  counter++;

  if (!mqtt_is_connected())
    return;

  // 每60秒上报一次所有开关状态（一次性发布为网关自身属性）
  if (counter % 60 == 0) {
    printf("心跳: 上报所有开关状态\n");
    mqtt_publish_all_switches();
  }
}

static void monitor_mqtt_connection(lv_timer_t *timer) {
  static mqtt_state_t last_state = MQTT_STATE_DISCONNECTED;
  mqtt_state_t current_state = mqtt_get_connection_state();

  if (current_state != last_state) {
    add_log("MQTT状态变化: %s\n", mqtt_get_state_string());

    // 在主线程中安全地回调连接状态变化
    if (current_state == MQTT_STATE_CONNECTED) {
      on_mqtt_connected(true);
    } else if (last_state == MQTT_STATE_CONNECTED) {
      // 从已连接变为断开/错误状态
      on_mqtt_connected(false);
    }

    last_state = current_state;
  }
}

/*********************************** REST API相关 ***********************************/
// static void update_rest_api_status_display(void);
// static const char *rest_api_state_to_string(rest_api_state_t state);

// 更新REST API状态显示
// static void update_rest_api_status_display(void) {
//   static rest_api_state_t last_state = REST_API_DISCONNECTED;
//   rest_api_state_t current_state = tb_rest_get_state();

//   if (current_state != last_state) {
//     const char *state_str = tb_rest_get_state_string();
//     add_log("REST API: %s\n", state_str);
//     last_state = current_state;
//   }
// }

// static const char *rest_api_state_to_string(rest_api_state_t state) {
//   switch (state) {
//   case REST_API_IDLE:
//     return "IDLE";
//   case REST_API_CONNECTING:
//     return "CONNECTING";
//   case REST_API_FETCHING:
//     return "FETCHING";
//   case REST_API_ERROR:
//     return "ERROR";
//   case REST_API_DISCONNECTED:
//     return "DISCONNECTED";
//   default:
//     return "UNKNOWN";
//   }
// }

/*********************************** 工具函数 ***********************************/
static const char *mqtt_state_to_string(mqtt_state_t state) {
  switch (state) {
  case MQTT_STATE_DISCONNECTED:
    return "DISCONNECTED";
  case MQTT_STATE_CONNECTING:
    return "CONNECTING";
  case MQTT_STATE_CONNECTED:
    return "CONNECTED";
  case MQTT_STATE_ERROR:
    return "ERROR";
  default:
    return "UNKNOWN";
  }
}

// static void check_system_resources(void) {
//   static int check_counter = 0;
//   check_counter++;

//   // 每60秒检查一次
//   if (check_counter % 12000 == 0) { // 12000 * 5ms = 60s
//     printf("系统资源检查...\n");

//     // 检查MQTT连接状态
//     mqtt_state_t mqtt_state = mqtt_get_connection_state();
//     printf("MQTT状态: %s\n", mqtt_get_state_string());

//     // 检查RPC队列状态
//     pthread_mutex_lock(&queue_mutex);
//     int queue_size = (queue_tail >= queue_head) ? (queue_tail - queue_head) : (RPC_QUEUE_SIZE - queue_head + queue_tail);
//     pthread_mutex_unlock(&queue_mutex);
//     printf("RPC队列大小: %d\n", queue_size);

//     // 检查RPC更新标志
//     printf("RPC更新中: %s\n", is_rpc_updating ? "是" : "否");
//   }
// }

/*********************************** 主函数 ***********************************/
int main(void) {
  printf("系统启动...\n");

  // 初始化LVGL
  lv_init();
  lv_io_init();

  // 创建字体
  font = lv_freetype_font_create("/root/zhunyuan.ttf", LV_FREETYPE_FONT_RENDER_MODE_BITMAP, 18, LV_FREETYPE_FONT_STYLE_NORMAL);
  if (!font) {
    printf("字体创建失败，使用默认字体\n");
  }

  // 初始化UI
  ui_init();
  lv_timer_handler();
  usleep(100000);

  ex_custom_style();

  add_log("系统初始化完成\n");

  // 初始化配置
  printf("初始化配置管理器...\n");
  config = config_manager_create("./config.db");
  if (!config) {
    printf("创建配置管理器失败！\n");
    add_log("警告：配置管理器创建失败，使用默认配置\n");
  } else {
    printf("配置管理器初始化成功\n");
  }

  // 初始化时间同步
  printf("初始化时间同步...\n");
  init_time_sync();

  // 初始化传感器数据管理器
  printf("初始化传感器数据管理器...\n");
  if (sensor_data_init("./sensor_data.db", config) == 0) {
    data_loaded = true;
    add_log("传感器数据加载成功\n");
    clear_all_charts();
    update_date_dropdowns();
  } else {
    add_log("警告：传感器数据加载失败\n");
    clear_all_charts();
  }

  // 初始化 HTTPS 支持 (mbedTLS) — 必须在 REST API 之前
  http_client_global_init();

  // 初始化REST API（检查功能开关）
  printf("初始化REST API...\n");
  bool feat_rest_enabled = true;
  config_read_bool(config, "feat_rest", &feat_rest_enabled);

  if (feat_rest_enabled) {
    char server_url[256];
    char username[128];
    char password[128];

    // 从配置读取REST API参数（默认指向 ThingsBoard Cloud）
    if (!config_read_string(config, "rest_server_url", server_url, sizeof(server_url)))
      strcpy(server_url, "https://thingsboard.cloud");
    if (!config_read_string(config, "rest_username", username, sizeof(username)))
      strcpy(username, "");
    if (!config_read_string(config, "rest_password", password, sizeof(password)))
      strcpy(password, "");
    printf("REST: %s %s\n", server_url, username);
    if (tb_rest_init(server_url, username, password)) {
      add_log("REST API初始化成功\n");

      // 从配置读取获取间隔
      int fetch_interval = 300; // 默认 300 秒
      config_read_int(config, "data_fetch_interval", &fetch_interval);

      // 启动REST API线程（在后台获取数据）
      if (tb_rest_start_thread(fetch_interval)) {
        add_log("REST API线程启动，数据获取间隔: %d秒\n", fetch_interval);
      } else {
        add_log("REST API线程启动失败\n");
      }
    } else {
      add_log("REST API初始化失败\n");
    }
  } else {
    add_log("REST API: 功能开关已关闭，跳过初始化\n");
  }

  // 初始化MQTT
  printf("初始化MQTT管理器...\n");
  if (!mqtt_manager_init(config)) {
    add_log("MQTT管理器初始化失败\n");
  } else {
    add_log("MQTT管理器初始化成功\n");
  }

  // 初始化UI更新队列（MQTT 状态变化由 scheduler 统一监控）
  printf("初始化UI更新队列...\n");
  ui_update_queue_init();

  // 启动MQTT连接线程
  printf("启动MQTT连接线程...\n");
  if (mqtt_start_connection()) {
    add_log("MQTT连接线程启动成功\n");
  } else {
    add_log("MQTT连接线程启动失败\n");
  }

  // 定时器（RPC 队列需 100ms 快速响应，单独保留；其余交由 scheduler）
  lv_timer_t *rpc_queue_timer = lv_timer_create(process_rpc_queue, 100, NULL);

  // 添加测试设备
  device_init();
  device_refresh_panels_from_db(); // 从本地 DB 恢复上次数据到面板

  // 初始化设备注册表
  dev_reg_init();

  // ── 从本地加载开关状态并同步到 UI ──
  rpc_load_switch_states(config);
  if (rpc_get_switch_state_by_index(0)) lv_obj_add_state(ui_MotorPowerSwitch, LV_STATE_CHECKED);        else lv_obj_clear_state(ui_MotorPowerSwitch, LV_STATE_CHECKED);
  if (rpc_get_switch_state_by_index(2)) lv_obj_add_state(ui_TempSensorSwitch, LV_STATE_CHECKED);        else lv_obj_clear_state(ui_TempSensorSwitch, LV_STATE_CHECKED);
  if (rpc_get_switch_state_by_index(3)) lv_obj_add_state(ui_HumiSensorSwitch, LV_STATE_CHECKED);        else lv_obj_clear_state(ui_HumiSensorSwitch, LV_STATE_CHECKED);
  if (rpc_get_switch_state_by_index(4)) lv_obj_add_state(ui_LightSensorSwitch, LV_STATE_CHECKED);       else lv_obj_clear_state(ui_LightSensorSwitch, LV_STATE_CHECKED);
  if (rpc_get_switch_state_by_index(5)) lv_obj_add_state(ui_OxygenSensorSwitch, LV_STATE_CHECKED);     else lv_obj_clear_state(ui_OxygenSensorSwitch, LV_STATE_CHECKED);
  if (rpc_get_switch_state_by_index(6)) lv_obj_add_state(ui_PHSensorSwitch, LV_STATE_CHECKED);         else lv_obj_clear_state(ui_PHSensorSwitch, LV_STATE_CHECKED);
  if (rpc_get_switch_state_by_index(7)) lv_obj_add_state(ui_TurbiditySensorSwitch, LV_STATE_CHECKED);  else lv_obj_clear_state(ui_TurbiditySensorSwitch, LV_STATE_CHECKED);

  // ── 绑定传感器/电机电源开关事件（同一回调 + user_data = switch_defs 索引）──
  // 先设状态再绑事件，避免触发多余的 save + publish
  lv_obj_add_event_cb(ui_MotorPowerSwitch,     OnSensorPowerSwitch, LV_EVENT_VALUE_CHANGED, (void *)(intptr_t)0);
  lv_obj_add_event_cb(ui_TempSensorSwitch,     OnSensorPowerSwitch, LV_EVENT_VALUE_CHANGED, (void *)(intptr_t)2);
  lv_obj_add_event_cb(ui_HumiSensorSwitch,     OnSensorPowerSwitch, LV_EVENT_VALUE_CHANGED, (void *)(intptr_t)3);
  lv_obj_add_event_cb(ui_LightSensorSwitch,    OnSensorPowerSwitch, LV_EVENT_VALUE_CHANGED, (void *)(intptr_t)4);
  lv_obj_add_event_cb(ui_OxygenSensorSwitch,   OnSensorPowerSwitch, LV_EVENT_VALUE_CHANGED, (void *)(intptr_t)5);
  lv_obj_add_event_cb(ui_PHSensorSwitch,       OnSensorPowerSwitch, LV_EVENT_VALUE_CHANGED, (void *)(intptr_t)6);
  lv_obj_add_event_cb(ui_TurbiditySensorSwitch, OnSensorPowerSwitch, LV_EVENT_VALUE_CHANGED, (void *)(intptr_t)7);

  // 初始化 AI Agent
  ai_agent_init(config);

  // 初始化视频播放器
  if (video_player_init()) {
    add_log("视频播放器初始化成功\n");
  } else {
    add_log("视频播放器初始化失败\n");
  }

  // 初始化蓝牙遥控器（检查功能开关，在视频播放器之后）
  bool feat_bt_enabled = true;
  config_read_bool(config, "feat_bt", &feat_bt_enabled);
  if (feat_bt_enabled) {
    if (ble_controller_init()) {
      add_log("蓝牙遥控器初始化成功\n");
    } else {
      add_log("蓝牙遥控器初始化失败（蓝牙模块可能未连接）\n");
    }
  } else {
    add_log("蓝牙遥控器: 功能开关已关闭，跳过初始化\n");
  }

  // 初始化UART串口传感器数据接收（检查功能开关，在蓝牙之后）
  bool feat_uart_enabled = true;
  config_read_bool(config, "feat_uart", &feat_uart_enabled);
  if (feat_uart_enabled) {
    if (uart_controller_init()) {
      add_log("UART串口初始化成功\n");
    } else {
      add_log("UART串口初始化失败（USB串口设备可能未连接）\n");
    }
  } else {
    add_log("UART串口: 功能开关已关闭，跳过初始化\n");
  }

  scheduler_init();  // 全局秒级调度器

  printf("进入主循环...\n");
  add_log("系统启动完成，进入主循环\n");

  // 主循环
  while (1) {
    lv_timer_handler();
    ui_update_queue_process();
    // check_system_resources();

    usleep(5000);
  }

  // 清理
  http_client_global_cleanup();
  printf("系统退出，清理资源...\n");
  cleanup_time_sync();
  mqtt_cleanup();
  // mqtt_stop_async_connect();
  sensor_data_cleanup();
  tb_rest_cleanup();

  return 0;
}