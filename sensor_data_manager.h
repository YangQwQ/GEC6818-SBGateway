// sensor_data_manager.h
#ifndef SENSOR_DATA_MANAGER_H
#define SENSOR_DATA_MANAGER_H
#include "ui_global.h"
#include "cJSON.h"

#define MAX_SENSORS 6
#define DATA_POINTS_PER_DAY 13
#define INVALID_VALUE -1.0f

typedef struct {
    char date[11]; // YYYY-MM-DD
    float v1[DATA_POINTS_PER_DAY];
    float v2[DATA_POINTS_PER_DAY];
    float v3[DATA_POINTS_PER_DAY];
    int valid_v1_count;
    int valid_v2_count;
    int valid_v3_count;
} sensor_day_data_t;

typedef struct {
    sensor_day_data_t *days;
    int day_count;
    int max_days;
} sensor_history_t;

extern sensor_history_t sensors[MAX_SENSORS];

// 传感器类型枚举（定义见 ui_global.h）
// typedef enum {
//     SENSOR_TEMPERATURE = 1,      // 温度传感器
//     SENSOR_HUMIDITY = 2,         // 湿度传感器
//     SENSOR_LIGHT = 3,            // 光照传感器
//     SENSOR_DISSOLVED_OXYGEN = 4, // 溶解氧传感器
//     SENSOR_PH = 5,               // PH传感器
//     SENSOR_TURBIDITY = 6         // 浊度传感器
// } sensor_type_t;

// 函数声明
int sensor_data_init(const char *filename);
void sensor_data_cleanup();
int load_sensor_data(const char *filename);
int save_sensor_data(const char *filename);
void update_date_dropdowns();
int get_data_index_by_hour(int hour);
void update_sensor_data(sensor_type_t sensor_type, float v1, float v2, float v3);
void get_chart_data_for_date(const char *date, sensor_type_t sensor_type, 
                            float *v1_data, float *v2_data, float *v3_data);
void fill_invalid_values(float *data, int size);
int get_years_from_data(char ***years_list);
int get_months_from_data(int year, char ***months_list);
int get_days_from_data(int year, int month, char ***days_list);
void update_chart_from_selected_date();

int get_days_for_year_month(const char *year, const char *month, char ***days_list);
int get_months_for_year(const char *year, char ***months_list);
const char* get_dropdown_option(lv_obj_t *dropdown, int index);

void update_all_charts(void);
void update_chart_data(lv_obj_t *chart, sensor_type_t sensor_type, const char *date_str);
void clear_all_charts(void);

#endif // SENSOR_DATA_MANAGER_H