// ui_global.h - 添加UI更新消息队列
#ifndef UI_GLOBAL_H
#define UI_GLOBAL_H

#include "lvgl/lvgl.h"
#include <pthread.h>

/*********************************** 宏定义 ***********************************/
#define MAX_DEVICES 10
#define LOG_BUFFER_SIZE 256
#define MAX_UI_UPDATES 32  // UI更新队列最大容量

/*********************************** 虚拟开关定义 ***********************************/
#define SWITCH_COUNT 8
#define SWITCH_KEY_LEN 32

// 开关索引枚举
typedef enum {
    SWITCH_MOTOR_POWER = 0,       // 电机电源
    SWITCH_CAMERA_POWER,           // 摄像头电源
    SWITCH_TEMP_SENSOR_POWER,      // 温度传感器
    SWITCH_HUMIDITY_SENSOR_POWER,  // 湿度传感器
    SWITCH_LIGHT_SENSOR_POWER,     // 光照传感器
    SWITCH_DO_SENSOR_POWER,        // 溶解氧传感器
    SWITCH_PH_SENSOR_POWER,        // PH传感器
    SWITCH_TURBIDITY_SENSOR_POWER  // 浊度传感器
} switch_index_t;

// 开关定义：ThingsBoard 属性 key + 中文名
typedef struct {
    const char *key;       // MQTT 属性键名，如 "motor_power"
    const char *name;      // 中文名，如 "电机电源"
} switch_def_t;

// 全局开关定义表
extern const switch_def_t g_switch_defs[SWITCH_COUNT];

/*********************************** 类型定义 ***********************************/
typedef enum {
    None,
    SENSOR_TEMPERATURE,       // 1 温度
    SENSOR_HUMIDITY,          // 2 湿度
    SENSOR_LIGHT,             // 3 光照
    SENSOR_DISSOLVED_OXYGEN,  // 4 溶解氧
    SENSOR_PH,                // 5 PH
    SENSOR_TURBIDITY          // 6 浊度
} sensor_type_t;

// UI更新消息类型
typedef enum {
    UI_UPDATE_SENSOR_DATA,
    UI_UPDATE_LOG_MESSAGE,
    UI_UPDATE_CHART_DATA,
    UI_UPDATE_AGENT_RESPONSE,
    UI_UPDATE_CAMERA_STATUS,
    UI_UPDATE_REFRESH_PANELS
} ui_update_type_t;

#define AI_MAX_OPTIONS 10
#define AI_OPTION_TEXT_LEN 16

// UI更新消息结构
typedef struct {
    ui_update_type_t type;
    sensor_type_t sensor_type;
    int32_t value1;
    int32_t value2;
    int32_t value3;
    char log_message[256];
    char date_str[11];
    // AI Agent 响应字段
    char agent_response[2048];
    char agent_options[AI_MAX_OPTIONS][AI_OPTION_TEXT_LEN];
    int  agent_option_count;
    // 摄像头状态字段
    bool camera_powered_on;
    char capture_time[32];
} ui_update_msg_t;

// UI更新队列
typedef struct {
    ui_update_msg_t messages[MAX_UI_UPDATES];
    int head;
    int tail;
    int count;
    pthread_mutex_t mutex;
} ui_update_queue_t;

typedef struct {
    sensor_type_t type;
    lv_obj_t *name;
    lv_obj_t *status;
    lv_obj_t *goBtn;
    lv_subject_t value[3];
    unsigned short last_update_time;
} device_status_t;

/*********************************** 全局变量声明 ***********************************/
extern lv_font_t *font;
extern lv_obj_t *main_screen;
extern lv_obj_t *settings_screen;
extern lv_obj_t *time_label;
extern lv_obj_t *device_status_area;
extern lv_obj_t *log_area;

// 设备管理
extern device_status_t devices[MAX_DEVICES];
extern int device_count;

// UI更新队列
extern ui_update_queue_t g_ui_update_queue;

// RPC管理
extern volatile bool is_rpc_updating;

// UI对象声明
extern lv_obj_t *ui_LogDisplayer;
extern lv_obj_t *ui_Time;
extern lv_obj_t *ui_MainTabView;
// ui_Tab4Switch1-7 已在 UI 重构中移除，开关改为网关属性方式管理
// extern lv_obj_t *ui_Tab4Switch1, *ui_Tab4Switch2, *ui_Tab4Switch3;
// extern lv_obj_t *ui_Tab4Switch4, *ui_Tab4Switch5, *ui_Tab4Switch6, *ui_Tab4Switch7;

extern bool data_loaded;

/*********************************** 函数声明 ***********************************/
// 日志函数
extern void add_log(const char *format, ...);

// 设备管理函数
extern void add_device(sensor_type_t deviceType);
extern void device_set_value(sensor_type_t deviceType, int32_t value1, int32_t value2, int32_t value3);
extern int get_device_index(sensor_type_t deviceType);

// UI更新队列函数
extern void ui_update_queue_init(void);
extern bool ui_update_queue_push(ui_update_msg_t *msg);
extern bool ui_update_queue_pop(ui_update_msg_t *msg);
extern void ui_update_queue_process(void);

// 线程安全的UI更新函数
extern void safe_device_set_value(sensor_type_t deviceType, int32_t value1, int32_t value2, int32_t value3);
extern void safe_refresh_panels(void);
extern void safe_update_charts(void);
extern void device_refresh_panels_from_db(void);
extern void safe_add_log(const char *format, ...);

void update_chart_from_selected_date();
void OnDetailYearChange(lv_event_t *e);
void OnDetailMonthChange(lv_event_t *e);
void OnDetailDayChange(lv_event_t *e);
void OnSensorPowerSwitch(lv_event_t *e);

extern void update_all_charts(void);
extern void update_chart_data(lv_obj_t *chart, sensor_type_t sensor_type, const char *date_str);
extern void clear_all_charts(void);

// 设置页连接状态摘要（由 task_scheduler 统一管理，每秒刷新）
extern void show_connection_status(void);

#endif // UI_GLOBAL_H