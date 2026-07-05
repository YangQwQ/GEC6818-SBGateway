// sensor_data_manager.h
#ifndef SENSOR_DATA_MANAGER_H
#define SENSOR_DATA_MANAGER_H
#include "ui_global.h"
#include "sqlite3/sqlite3.h"
#include "config_manager.h"

#define MAX_SENSORS 6
#define DATA_POINTS_PER_DAY 25
#define INVALID_VALUE -1.0f

// 统一判断传感器值是否有效（>0 才算有效，过滤 ThingsBoard 空数据返回的 0 值）
static inline bool sensor_value_is_valid(float v) {
    return v > 0.0f;
}

typedef struct {
    char date[11];
    float v1[DATA_POINTS_PER_DAY];
    float v2[DATA_POINTS_PER_DAY];
    float v3[DATA_POINTS_PER_DAY];
} sensor_day_data_t;

typedef struct {
    sensor_day_data_t *days;
    int day_count;
    int max_days;
    time_t last_data_ts;  // REST API 返回的最新数据时间戳（0=无数据）
} sensor_history_t;

extern sensor_history_t sensors[MAX_SENSORS];

// 核心 API
int  sensor_data_init(const char *db_path, config_manager_t *cfg);
void sensor_data_cleanup(void);
void update_sensor_data(sensor_type_t type, float v1, float v2, float v3, bool from_rest);
void update_sensor_data_at_time(sensor_type_t type, float v1, float v2, float v3,
                                 const char *date_str, int hour, bool from_rest);
void get_chart_data_for_date(const char *date, sensor_type_t type,
                             float *v1, float *v2, float *v3);
void fill_invalid_values(float *data, int size);
int  get_data_index_by_hour(int hour);

// 日期下拉框辅助
void update_date_dropdowns(void);
int  get_days_for_year_month(const char *year, const char *month, char ***days_list);
int  get_months_for_year(const char *year, char ***months_list);
const char *get_dropdown_option(lv_obj_t *dropdown, int index);

// 图表更新（定义在 ui_events.c）
void update_all_charts(void);
void update_chart_data(lv_obj_t *chart, sensor_type_t type, const char *date_str);
void clear_all_charts(void);

#endif // SENSOR_DATA_MANAGER_H