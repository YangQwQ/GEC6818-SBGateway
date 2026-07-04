// tb_rest_api.h - 添加线程支持
#ifndef THINGSBOARD_REST_API_H
#define THINGSBOARD_REST_API_H

#include "ui_global.h"
#include <pthread.h>
#include <stdbool.h>

// REST API配置结构
typedef struct {
  char server_url[256];   // ThingsBoard服务器地址
  char username[128];     // 登录用户名
  char password[128];     // 登录密码
  char jwt_token[2048];   // JWT令牌 (HS512 签名可达 ~900 字符)
  long token_expire_time; // 令牌过期时间
} tb_rest_config_t;

// 传感器遥测数据结构
typedef struct {
  char device_name[64];
  float temperature;
  long long ts_temperature;
  float humidity;
  long long ts_humidity;
  float ph;
  long long ts_ph;
  float dissolved_oxygen;
  long long ts_dissolved_oxygen;
  float light;
  long long ts_light;
  float turbidity;
  long long ts_turbidity;
  bool has_temperature;
  bool has_humidity;
  bool has_ph;
  bool has_dissolved_oxygen;
  bool has_light;
  bool has_turbidity;
} sensor_telemetry_t;

// REST API状态
typedef enum { REST_API_IDLE = 0, REST_API_CONNECTING, REST_API_FETCHING, REST_API_ERROR, REST_API_DISCONNECTED } rest_api_state_t;

// 初始化REST API管理器
bool tb_rest_init(const char *server_url, const char *username, const char *password);

// 启动REST API线程
bool tb_rest_start_thread(int fetch_interval_sec);

// 停止REST API线程
void tb_rest_stop_thread(void);

// 登录获取JWT令牌
bool tb_rest_login(void);

// 检查令牌是否有效
bool tb_rest_is_token_valid(void);

// 获取设备最新遥测数据
bool tb_rest_get_device_telemetry(const char *device_name, sensor_telemetry_t *telemetry);

// 获取所有传感器的最新数据
bool tb_rest_fetch_all_sensors_data(void);

// 按日期拉取单个传感器的历史遥测数据（从 ThingsBoard 拉取，写入本地 DB）
bool tb_rest_fetch_historical_data(sensor_type_t sensor_type, const char *date_str);

// 设置数据获取间隔
void tb_rest_set_fetch_interval(int seconds);

// 获取当前状态
rest_api_state_t tb_rest_get_state(void);

// 获取状态字符串
const char *tb_rest_get_state_string(void);

// 获取最后成功获取数据的时间戳（0=从未获取）
time_t tb_rest_get_last_fetch_time(void);

// 清理资源
void tb_rest_cleanup(void);

// 获取当前配置
tb_rest_config_t *tb_rest_get_config(void);

#endif // THINGSBOARD_REST_API_H