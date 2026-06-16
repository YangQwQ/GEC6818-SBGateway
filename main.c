// main.c - 主程序入口（更新版）- 移除重复的RPC变量定义
#include "lv_conf.h"
#include "lvgl/lvgl.h"
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#include "./ui/ui.h"
#include "config_manager.h"
#include "device_manager.h"
#include "mqtt_manager.h"
#include "rpc_queue_manager.h" // 改为包含RPC队列头文件
#include "sync_time.h"
#include "tb_rest_api.h" // 新增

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
  int len = vsnprintf(buffer, LOG_BUFFER_SIZE, format, args);
  va_end(args);

  // if (len > 0 && buffer[len - 1] != '\n' && len < LOG_BUFFER_SIZE - 1) {
  //   buffer[len] = '\n';
  //   buffer[len + 1] = '\0';
  // }

  lv_textarea_set_cursor_pos(ui_LogDisplayer, LV_TEXTAREA_CURSOR_LAST);
  lv_textarea_add_text(ui_LogDisplayer, buffer);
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

static void ex_custom_style() {
  if (ui_LogDisplayer) {
    lv_obj_set_style_text_font(ui_LogDisplayer, font, 0);
  }

  // 长按顶栏进入调试页
  if (ui_TopBar2) {
    lv_obj_add_event_cb(ui_TopBar2, on_topbar_long_press, LV_EVENT_ALL, NULL);
  }

  lv_obj_t *infoLabels[7] = {ui_LabelInfoPump, ui_LabelInfoFertilizer, ui_LabelInfoPesticide, ui_LabelInfoLight, ui_LabelInfoCurlDoor, ui_LabelInfoDustDown, ui_LabelInfoCO2};

  lv_obj_t *quick_controls[7] = {ui_QuickControlerPump, ui_QuickControlerFertilizer, ui_QuickControlerPesticide, ui_QuickControlerLight, ui_QuickControlerCurlDoor, ui_QuickControlerDustDown, ui_QuickControlerCO2};

  lv_obj_t *tab_switches[7] = {ui_Tab4Switch1, ui_Tab4Switch2, ui_Tab4Switch3, ui_Tab4Switch4, ui_Tab4Switch5, ui_Tab4Switch6, ui_Tab4Switch7};

  for (int i = 0; i < 7; i++) {
    if (quick_controls[i] && tab_switches[i] && infoLabels[i]) {
      lv_obj_t *quick_switch = ui_comp_get_child(quick_controls[i], 2);
      if (quick_switch) {
        lv_obj_add_event_cb(quick_switch, (lv_event_cb_t)switch_sync_event_handler, LV_EVENT_VALUE_CHANGED, tab_switches[i]);
        lv_obj_add_event_cb(tab_switches[i], (lv_event_cb_t)switch_sync_event_handler, LV_EVENT_VALUE_CHANGED, quick_switch);
        lv_obj_set_style_text_font(infoLabels[i], font, 0);
        lv_label_set_text(infoLabels[i], "设备描述");
      }
    }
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

    // 如果未连接，重新安排定时器
    static int retry_count = 0;
    if (retry_count < 3) {
      retry_count++;
      lv_timer_set_repeat_count(timer, 1); // 重新启用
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

  lv_obj_t *tab_switches[7] = {ui_Tab4Switch1, ui_Tab4Switch2, ui_Tab4Switch3, ui_Tab4Switch4, ui_Tab4Switch5, ui_Tab4Switch6, ui_Tab4Switch7};

  // 添加延迟发送，避免一次性发送太多消息
  for (int i = 0; i < 7; i++) {
    bool state = lv_obj_has_state(tab_switches[i], LV_STATE_CHECKED);
    char device_name[32];
    snprintf(device_name, sizeof(device_name), "Switch_%02d", i + 1);

    if (mqtt_publish_switch_attribute(device_name, state)) {
      printf("发送开关%d状态: %s\n", i + 1, state ? "开" : "关");
    } else {
      printf("发送开关%d状态失败\n", i + 1);
    }

    // 增加间隔时间，避免服务器断开连接
    usleep(500000); // 500ms间隔
  }

  add_log("已发送开关初始状态\n");
  lv_timer_del(timer);
}

static void mqtt_heartbeat_callback(lv_timer_t *timer) {
  static int counter = 0;
  counter++;

  if (!mqtt_is_connected())
    return;

  // 改为每60秒上报一次所有开关状态，减少服务器压力
  if (counter % 60 == 0) {
    lv_obj_t *tab_switches[7] = {ui_Tab4Switch1, ui_Tab4Switch2, ui_Tab4Switch3, ui_Tab4Switch4, ui_Tab4Switch5, ui_Tab4Switch6, ui_Tab4Switch7};

    for (int i = 0; i < 7; i++) {
      bool state = lv_obj_has_state(tab_switches[i], LV_STATE_CHECKED);
      char device_name[32];
      snprintf(device_name, sizeof(device_name), "Switch_%02d", i + 1);

      mqtt_publish_switch_attribute(device_name, state);
      usleep(100000); // 100ms间隔
    }

    printf("心跳: 上报所有开关状态\n");
  }
}

static void monitor_mqtt_connection(lv_timer_t *timer) {
  static mqtt_state_t last_state = MQTT_STATE_DISCONNECTED;
  mqtt_state_t current_state = mqtt_get_connection_state();

  if (current_state != last_state) {
    add_log("MQTT状态变化: %s\n", mqtt_get_state_string());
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

static void check_system_resources(void) {
  static int check_counter = 0;
  check_counter++;

  // 每60秒检查一次
  if (check_counter % 12000 == 0) { // 12000 * 5ms = 60s
    printf("系统资源检查...\n");

    // 检查MQTT连接状态
    mqtt_state_t mqtt_state = mqtt_get_connection_state();
    printf("MQTT状态: %s\n", mqtt_get_state_string());

    // 检查RPC队列状态
    pthread_mutex_lock(&queue_mutex);
    int queue_size = (queue_tail >= queue_head) ? (queue_tail - queue_head) : (RPC_QUEUE_SIZE - queue_head + queue_tail);
    pthread_mutex_unlock(&queue_mutex);
    printf("RPC队列大小: %d\n", queue_size);

    // 检查RPC更新标志
    printf("RPC更新中: %s\n", is_rpc_updating ? "是" : "否");
  }
}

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
  config = config_manager_create("./config.json");
  if (!config) {
    printf("创建配置管理器失败！\n");
    add_log("警告：配置管理器创建失败，使用默认配置\n");
  } else {
    printf("配置管理器初始化成功\n");
  }

  // 初始化时间同步
  printf("初始化时间同步...\n");
  init_time_sync();
  time_timer = lv_timer_create((lv_timer_cb_t)update_time_display, 1000, NULL);
  sync_status_timer = lv_timer_create((lv_timer_cb_t)update_sync_status_display, 500, NULL);

  // 初始化传感器数据管理器
  printf("初始化传感器数据管理器...\n");
  if (sensor_data_init("./data.json") == 0) {
    data_loaded = true;
    add_log("传感器数据加载成功\n");
    clear_all_charts();
    update_date_dropdowns();
  } else {
    add_log("警告：传感器数据加载失败\n");
    clear_all_charts();
  }

  // 初始化REST API（不立即获取数据）
  printf("初始化REST API...\n");
  char server_url[256];
  char username[128];
  char password[128];

  // 从配置读取REST API参数
  if (!config_read_string(config, "rest_server_url", server_url, sizeof(server_url)))
    strcpy(server_url, "http://47.121.196.193:8080");
  if (!config_read_string(config, "rest_username", username, sizeof(username)))
    strcpy(username, "tenant@thingsboard.org");
  if (!config_read_string(config, "rest_password", password, sizeof(password)))
    strcpy(password, "tenant");
  printf("%s %s %s\n", server_url, username, password);
  if (tb_rest_init(server_url, username, password)) {
    add_log("REST API初始化成功\n");

    // 从配置读取获取间隔
    int fetch_interval = 10; // 默认10秒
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

  usleep(2000000);

  // 初始化MQTT
  printf("初始化MQTT管理器...\n");
  if (!mqtt_manager_init(config)) {
    add_log("MQTT管理器初始化失败\n");
  } else {
    add_log("MQTT管理器初始化成功\n");
  }

  // 设置回调
  mqtt_set_connection_callback(on_mqtt_connected);
  // 初始化UI更新队列
  printf("初始化UI更新队列...\n");
  ui_update_queue_init();

  // 启动MQTT连接线程
  printf("启动MQTT连接线程...\n");
  if (mqtt_start_connection()) {
    add_log("MQTT连接线程启动成功\n");
  } else {
    add_log("MQTT连接线程启动失败\n");
  }

  // 创建定时器
  lv_timer_t *mqtt_status_timer = lv_timer_create((lv_timer_cb_t)monitor_mqtt_connection, 1500, NULL);
  lv_timer_t *heartbeat_timer = lv_timer_create(mqtt_heartbeat_callback, 1000, NULL);
  lv_timer_t *rpc_queue_timer = lv_timer_create(process_rpc_queue, 100, NULL);
  // 定时器
  // lv_timer_t *rest_api_status_timer = lv_timer_create((lv_timer_cb_t)update_rest_api_status_display, 2000, NULL);

  // 添加测试设备
  device_init();

  printf("进入主循环...\n");
  add_log("系统启动完成，进入主循环\n");

  // 主循环
  while (1) {
    lv_timer_handler();
    ui_update_queue_process();
    check_system_resources();

    usleep(5000);
  }

  // 清理
  printf("系统退出，清理资源...\n");
  cleanup_time_sync();
  mqtt_cleanup();
  // mqtt_stop_async_connect();
  sensor_data_cleanup();
  tb_rest_cleanup();

  return 0;
}