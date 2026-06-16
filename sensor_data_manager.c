// sensor_data_manager.c
#include "sensor_data_manager.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <math.h>
#include "./ui/ui.h"

sensor_history_t sensors[MAX_SENSORS];
static char data_filename[256] = "./data.json";

// 初始化传感器数据结构
int sensor_data_init(const char *filename) {
    if (filename) {
        strncpy(data_filename, filename, sizeof(data_filename) - 1);
    }
    
    for (int i = 0; i < MAX_SENSORS; i++) {
        sensors[i].days = NULL;
        sensors[i].day_count = 0;
        sensors[i].max_days = 0;
    }
    
    return load_sensor_data(data_filename);
}

// 清理资源
void sensor_data_cleanup() {
    for (int i = 0; i < MAX_SENSORS; i++) {
        if (sensors[i].days) {
            free(sensors[i].days);
            sensors[i].days = NULL;
        }
        sensors[i].day_count = 0;
        sensors[i].max_days = 0;
    }
}

// 从文件加载数据
int load_sensor_data(const char *filename) {
    FILE *file = fopen(filename, "r");
    if (!file) {
        printf("数据文件不存在，创建新文件\n");
        return 0;
    }
    
    fseek(file, 0, SEEK_END);
    long file_size = ftell(file);
    fseek(file, 0, SEEK_SET);
    
    char *json_buffer = (char *)malloc(file_size + 1);
    if (!json_buffer) {
        fclose(file);
        return -1;
    }
    
    fread(json_buffer, 1, file_size, file);
    json_buffer[file_size] = '\0';
    fclose(file);
    
    cJSON *root = cJSON_Parse(json_buffer);
    free(json_buffer);
    
    if (!root) {
        printf("解析JSON失败\n");
        return -1;
    }
    
    // 清空现有数据
    sensor_data_cleanup();
    
    // 遍历所有日期
    cJSON *date_item = root->child;
    while (date_item) {
        char *date_str = date_item->string;
        
        // 遍历该日期下的所有传感器
        cJSON *sensor_item = date_item->child;
        while (sensor_item) {
            char *sensor_name = sensor_item->string;
            int sensor_index = -1;
            
            // 根据传感器名称确定索引
            if (strcmp(sensor_name, "Sensor1") == 0) sensor_index = SENSOR_TEMPERATURE - 1;
            else if (strcmp(sensor_name, "Sensor2") == 0) sensor_index = SENSOR_HUMIDITY - 1;
            else if (strcmp(sensor_name, "Sensor3") == 0) sensor_index = SENSOR_LIGHT - 1;
            else if (strcmp(sensor_name, "Sensor4") == 0) sensor_index = SENSOR_DISSOLVED_OXYGEN - 1;
            else if (strcmp(sensor_name, "Sensor5") == 0) sensor_index = SENSOR_PH - 1;
            else if (strcmp(sensor_name, "Sensor6") == 0) sensor_index = SENSOR_TURBIDITY - 1;
            
            if (sensor_index >= 0 && sensor_index < MAX_SENSORS) {
                // 扩展天数数组
                if (sensors[sensor_index].day_count >= sensors[sensor_index].max_days) {
                    int new_max = sensors[sensor_index].max_days + 10;
                    sensor_day_data_t *new_days = realloc(sensors[sensor_index].days, 
                                                         new_max * sizeof(sensor_day_data_t));
                    if (new_days) {
                        sensors[sensor_index].days = new_days;
                        sensors[sensor_index].max_days = new_max;
                    }
                }
                
                int day_idx = sensors[sensor_index].day_count;
                strncpy(sensors[sensor_index].days[day_idx].date, date_str, 10);
                sensors[sensor_index].days[day_idx].date[10] = '\0';
                
                // 初始化所有值为无效值
                for (int i = 0; i < DATA_POINTS_PER_DAY; i++) {
                    sensors[sensor_index].days[day_idx].v1[i] = INVALID_VALUE;
                    sensors[sensor_index].days[day_idx].v2[i] = INVALID_VALUE;
                    sensors[sensor_index].days[day_idx].v3[i] = INVALID_VALUE;
                }
                
                // 解析v1数组
                cJSON *v1_array = cJSON_GetObjectItem(sensor_item, "v1");
                if (v1_array && cJSON_IsArray(v1_array)) {
                    int count = cJSON_GetArraySize(v1_array);
                    count = count > DATA_POINTS_PER_DAY ? DATA_POINTS_PER_DAY : count;
                    for (int i = 0; i < count; i++) {
                        cJSON *item = cJSON_GetArrayItem(v1_array, i);
                        if (cJSON_IsNumber(item)) {
                            sensors[sensor_index].days[day_idx].v1[i] = (float)item->valuedouble;
                        }
                    }
                }
                
                // 解析v2数组
                cJSON *v2_array = cJSON_GetObjectItem(sensor_item, "v2");
                if (v2_array && cJSON_IsArray(v2_array)) {
                    int count = cJSON_GetArraySize(v2_array);
                    count = count > DATA_POINTS_PER_DAY ? DATA_POINTS_PER_DAY : count;
                    for (int i = 0; i < count; i++) {
                        cJSON *item = cJSON_GetArrayItem(v2_array, i);
                        if (cJSON_IsNumber(item)) {
                            sensors[sensor_index].days[day_idx].v2[i] = (float)item->valuedouble;
                        }
                    }
                }
                
                // 解析v3数组
                cJSON *v3_array = cJSON_GetObjectItem(sensor_item, "v3");
                if (v3_array && cJSON_IsArray(v3_array)) {
                    int count = cJSON_GetArraySize(v3_array);
                    count = count > DATA_POINTS_PER_DAY ? DATA_POINTS_PER_DAY : count;
                    for (int i = 0; i < count; i++) {
                        cJSON *item = cJSON_GetArrayItem(v3_array, i);
                        if (cJSON_IsNumber(item)) {
                            sensors[sensor_index].days[day_idx].v3[i] = (float)item->valuedouble;
                        }
                    }
                }
                
                sensors[sensor_index].day_count++;
            }
            
            sensor_item = sensor_item->next;
        }
        
        date_item = date_item->next;
    }
    
    cJSON_Delete(root);
    return 0;
}

// 保存数据到文件
int save_sensor_data(const char *filename) {
    cJSON *root = cJSON_CreateObject();
    
    // 收集所有日期
    char dates[365][11]; // 假设最多365天
    int date_count = 0;
    
    for (int s = 0; s < MAX_SENSORS; s++) {
        for (int d = 0; d < sensors[s].day_count; d++) {
            char *date_str = sensors[s].days[d].date;
            int found = 0;
            for (int i = 0; i < date_count; i++) {
                if (strcmp(dates[i], date_str) == 0) {
                    found = 1;
                    break;
                }
            }
            if (!found) {
                strncpy(dates[date_count], date_str, 10);
                dates[date_count][10] = '\0';
                date_count++;
            }
        }
    }
    
    // 为每个日期创建数据
    for (int i = 0; i < date_count; i++) {
        cJSON *date_obj = cJSON_CreateObject();
        
        // 为每个传感器创建数据
        for (int s = 0; s < MAX_SENSORS; s++) {
            // 查找该日期下的传感器数据
            for (int d = 0; d < sensors[s].day_count; d++) {
                if (strcmp(sensors[s].days[d].date, dates[i]) == 0) {
                    cJSON *sensor_obj = cJSON_CreateObject();
                    
                    // 创建v1数组
                    cJSON *v1_array = cJSON_CreateArray();
                    for (int p = 0; p < DATA_POINTS_PER_DAY; p++) {
                        cJSON_AddItemToArray(v1_array, cJSON_CreateNumber(sensors[s].days[d].v1[p]));
                    }
                    cJSON_AddItemToObject(sensor_obj, "v1", v1_array);
                    
                    // 创建v2数组
                    cJSON *v2_array = cJSON_CreateArray();
                    for (int p = 0; p < DATA_POINTS_PER_DAY; p++) {
                        cJSON_AddItemToArray(v2_array, cJSON_CreateNumber(sensors[s].days[d].v2[p]));
                    }
                    cJSON_AddItemToObject(sensor_obj, "v2", v2_array);
                    
                    // 创建v3数组
                    cJSON *v3_array = cJSON_CreateArray();
                    for (int p = 0; p < DATA_POINTS_PER_DAY; p++) {
                        cJSON_AddItemToArray(v3_array, cJSON_CreateNumber(sensors[s].days[d].v3[p]));
                    }
                    cJSON_AddItemToObject(sensor_obj, "v3", v3_array);
                    
                    // 根据传感器索引确定名称
                    char sensor_name[20];
                    switch (s + 1) {
                        case SENSOR_TEMPERATURE:      strcpy(sensor_name, "Sensor1"); break;
                        case SENSOR_HUMIDITY:         strcpy(sensor_name, "Sensor2"); break;
                        case SENSOR_LIGHT:            strcpy(sensor_name, "Sensor3"); break;
                        case SENSOR_DISSOLVED_OXYGEN: strcpy(sensor_name, "Sensor4"); break;
                        case SENSOR_PH:               strcpy(sensor_name, "Sensor5"); break;
                        case SENSOR_TURBIDITY:        strcpy(sensor_name, "Sensor6"); break;
                        default: strcpy(sensor_name, "Unknown");
                    }
                    
                    cJSON_AddItemToObject(date_obj, sensor_name, sensor_obj);
                    break;
                }
            }
        }
        
        cJSON_AddItemToObject(root, dates[i], date_obj);
    }
    
    // 写入文件
    char *json_str = cJSON_Print(root);
    FILE *file = fopen(filename, "w");
    if (file) {
        fwrite(json_str, 1, strlen(json_str), file);
        fclose(file);
    }
    
    free(json_str);
    cJSON_Delete(root);
    return 0;
}

// 根据小时获取数据索引（0-12）
int get_data_index_by_hour(int hour) {
    // 0-1点: 0, 2-3点: 1, 4-5点: 2, ..., 22-23点: 11, 24点: 12
    if (hour == 0 || hour == 1) return 0;
    else if (hour == 23) return 11;  // 23点属于22-23时间段
    else return hour / 2;
}

// 更新传感器数据
void update_sensor_data(sensor_type_t sensor_type, float v1, float v2, float v3) {
    if (sensor_type < SENSOR_TEMPERATURE || sensor_type > SENSOR_TURBIDITY) return;
    
    int sensor_index = sensor_type - 1;
    
    // 获取当前日期
    time_t now = time(NULL);
    struct tm *tm_info = localtime(&now);
    char date_str[11];
    strftime(date_str, sizeof(date_str), "%Y-%m-%d", tm_info);
    
    // 获取数据索引
    int data_index = get_data_index_by_hour(tm_info->tm_hour);
    
    // 查找或创建当天的数据
    int day_idx = -1;
    for (int i = 0; i < sensors[sensor_index].day_count; i++) {
        if (strcmp(sensors[sensor_index].days[i].date, date_str) == 0) {
            day_idx = i;
            break;
        }
    }
    
    if (day_idx == -1) {
        // 创建新的一天数据
        if (sensors[sensor_index].day_count >= sensors[sensor_index].max_days) {
            int new_max = sensors[sensor_index].max_days + 10;
            sensor_day_data_t *new_days = realloc(sensors[sensor_index].days, 
                                                 new_max * sizeof(sensor_day_data_t));
            if (new_days) {
                sensors[sensor_index].days = new_days;
                sensors[sensor_index].max_days = new_max;
            }
        }
        
        day_idx = sensors[sensor_index].day_count;
        strncpy(sensors[sensor_index].days[day_idx].date, date_str, 10);
        sensors[sensor_index].days[day_idx].date[10] = '\0';
        
        // 初始化所有值为无效值
        for (int i = 0; i < DATA_POINTS_PER_DAY; i++) {
            sensors[sensor_index].days[day_idx].v1[i] = INVALID_VALUE;
            sensors[sensor_index].days[day_idx].v2[i] = INVALID_VALUE;
            sensors[sensor_index].days[day_idx].v3[i] = INVALID_VALUE;
        }
        
        sensors[sensor_index].day_count++;
    }
    
    // 更新数据（总是保存最新的值）
    if (v1 >= 0) sensors[sensor_index].days[day_idx].v1[data_index] = v1;
    if (v2 >= 0) sensors[sensor_index].days[day_idx].v2[data_index] = v2;
    if (v3 >= 0) sensors[sensor_index].days[day_idx].v3[data_index] = v3;
    
    // 保存到文件
    save_sensor_data(data_filename);
}

// 获取指定日期的图表数据
void get_chart_data_for_date(const char *date, sensor_type_t sensor_type, 
                            float *v1_data, float *v2_data, float *v3_data) {
    int sensor_index = sensor_type - 1;
    
    // 初始化返回数据为无效值
    for (int i = 0; i < DATA_POINTS_PER_DAY; i++) {
        v1_data[i] = INVALID_VALUE;
        v2_data[i] = INVALID_VALUE;
        v3_data[i] = INVALID_VALUE;
    }
    
    // 查找指定日期的数据
    for (int i = 0; i < sensors[sensor_index].day_count; i++) {
        if (strcmp(sensors[sensor_index].days[i].date, date) == 0) {
            // 复制数据
            memcpy(v1_data, sensors[sensor_index].days[i].v1, 
                   DATA_POINTS_PER_DAY * sizeof(float));
            memcpy(v2_data, sensors[sensor_index].days[i].v2, 
                   DATA_POINTS_PER_DAY * sizeof(float));
            memcpy(v3_data, sensors[sensor_index].days[i].v3, 
                   DATA_POINTS_PER_DAY * sizeof(float));
            break;
        }
    }
}

// 填充无效值
void fill_invalid_values(float *data, int size) {
    // 查找第一个有效值
    int first_valid = -1;
    for (int i = 0; i < size; i++) {
        if (data[i] != INVALID_VALUE) {
            first_valid = i;
            break;
        }
    }
    
    if (first_valid == -1) return; // 没有有效值
    
    // 查找最后一个有效值
    int last_valid = -1;
    for (int i = size - 1; i >= 0; i--) {
        if (data[i] != INVALID_VALUE) {
            last_valid = i;
            break;
        }
    }
    
    // 向前填充
    float prev_valid = data[first_valid];
    for (int i = 0; i < first_valid; i++) {
        data[i] = prev_valid;
    }
    
    // 向后填充
    prev_valid = data[first_valid];
    for (int i = first_valid; i <= last_valid; i++) {
        if (data[i] != INVALID_VALUE) {
            prev_valid = data[i];
        } else {
            data[i] = prev_valid;
        }
    }
    
    // 填充最后的部分
    for (int i = last_valid + 1; i < size; i++) {
        data[i] = data[last_valid];
    }
}

// 更新日期下拉框
void update_date_dropdowns() {
    if (!data_loaded) return;
    
    // 获取当前时间
    time_t now = time(NULL);
    struct tm *tm_info = localtime(&now);
    int current_year = tm_info->tm_year + 1900;
    int current_month = tm_info->tm_mon + 1;
    int current_day = tm_info->tm_mday;
    
    // 收集所有年份
    char years[100][5]; // YYYY\0
    int year_count = 0;
    
    for (int s = 0; s < MAX_SENSORS; s++) {
        for (int d = 0; d < sensors[s].day_count; d++) {
            char year_str[5];
            strncpy(year_str, sensors[s].days[d].date, 4);
            year_str[4] = '\0';
            
            int found = 0;
            for (int i = 0; i < year_count; i++) {
                if (strcmp(years[i], year_str) == 0) {
                    found = 1;
                    break;
                }
            }
            
            if (!found) {
                strcpy(years[year_count], year_str);
                year_count++;
            }
        }
    }
    
    if (year_count == 0) {
        // 如果没有数据，使用当前年份
        char current_year_str[5];
        snprintf(current_year_str, sizeof(current_year_str), "%d", current_year);
        lv_dropdown_set_options(ui_DropdownYear, current_year_str);
        lv_dropdown_set_selected(ui_DropdownYear, 0);
        
        // 设置月份和日期
        char month_str[3];
        snprintf(month_str, sizeof(month_str), "%02d", current_month);
        lv_dropdown_set_options(ui_DropdownMonth, month_str);
        lv_dropdown_set_selected(ui_DropdownMonth, 0);
        
        char day_str[3];
        snprintf(day_str, sizeof(day_str), "%02d", current_day);
        lv_dropdown_set_options(ui_DropdownDay, day_str);
        lv_dropdown_set_selected(ui_DropdownDay, 0);
        return;
    }
    
    // 排序年份（降序，最新的在前面）
    for (int i = 0; i < year_count - 1; i++) {
        for (int j = i + 1; j < year_count; j++) {
            if (atoi(years[i]) < atoi(years[j])) {
                char temp[5];
                strcpy(temp, years[i]);
                strcpy(years[i], years[j]);
                strcpy(years[j], temp);
            }
        }
    }
    
    // 更新年份下拉框
    lv_dropdown_set_options(ui_DropdownYear, "");
    for (int i = 0; i < year_count; i++) {
        lv_dropdown_add_option(ui_DropdownYear, years[i], LV_DROPDOWN_POS_LAST);
    }
    
    // 查找当前年份或使用第一个年份
    int selected_year_idx = 0;
    for (int i = 0; i < year_count; i++) {
        if (atoi(years[i]) == current_year) {
            selected_year_idx = i;
            break;
        }
    }
    lv_dropdown_set_selected(ui_DropdownYear, selected_year_idx);
    
    // 立即更新月份下拉框
    OnDetailYearChange(NULL);
}

int get_months_for_year(const char *year, char ***months_list) {
    char temp_months[12][3];
    int month_count = 0;
    
    for (int s = 0; s < MAX_SENSORS; s++) {
        for (int d = 0; d < sensors[s].day_count; d++) {
            char date_year[5];
            strncpy(date_year, sensors[s].days[d].date, 4);
            date_year[4] = '\0';
            
            if (strcmp(date_year, year) == 0) {
                char month_str[3];
                strncpy(month_str, sensors[s].days[d].date + 5, 2);
                month_str[2] = '\0';
                
                int found = 0;
                for (int i = 0; i < month_count; i++) {
                    if (strcmp(temp_months[i], month_str) == 0) {
                        found = 1;
                        break;
                    }
                }
                
                if (!found) {
                    strcpy(temp_months[month_count], month_str);
                    month_count++;
                }
            }
        }
    }
    
    // 排序月份（升序）
    for (int i = 0; i < month_count - 1; i++) {
        for (int j = i + 1; j < month_count; j++) {
            if (atoi(temp_months[i]) > atoi(temp_months[j])) {
                char temp[3];
                strcpy(temp, temp_months[i]);
                strcpy(temp_months[i], temp_months[j]);
                strcpy(temp_months[j], temp);
            }
        }
    }
    
    *months_list = malloc(month_count * sizeof(char *));
    for (int i = 0; i < month_count; i++) {
        (*months_list)[i] = strdup(temp_months[i]);
    }
    
    return month_count;
}

// 添加辅助函数：获取特定年月的日期列表
int get_days_for_year_month(const char *year, const char *month, char ***days_list) {
    char temp_days[31][3];
    int day_count = 0;
    
    for (int s = 0; s < MAX_SENSORS; s++) {
        for (int d = 0; d < sensors[s].day_count; d++) {
            char date_year[5], date_month[3];
            strncpy(date_year, sensors[s].days[d].date, 4);
            date_year[4] = '\0';
            strncpy(date_month, sensors[s].days[d].date + 5, 2);
            date_month[2] = '\0';
            
            if (strcmp(date_year, year) == 0 && strcmp(date_month, month) == 0) {
                char day_str[3];
                strncpy(day_str, sensors[s].days[d].date + 8, 2);
                day_str[2] = '\0';
                
                int found = 0;
                for (int i = 0; i < day_count; i++) {
                    if (strcmp(temp_days[i], day_str) == 0) {
                        found = 1;
                        break;
                    }
                }
                
                if (!found) {
                    strcpy(temp_days[day_count], day_str);
                    day_count++;
                }
            }
        }
    }
    
    // 排序日期（升序）
    for (int i = 0; i < day_count - 1; i++) {
        for (int j = i + 1; j < day_count; j++) {
            if (atoi(temp_days[i]) > atoi(temp_days[j])) {
                char temp[3];
                strcpy(temp, temp_days[i]);
                strcpy(temp_days[i], temp_days[j]);
                strcpy(temp_days[j], temp);
            }
        }
    }
    
    *days_list = malloc(day_count * sizeof(char *));
    for (int i = 0; i < day_count; i++) {
        (*days_list)[i] = strdup(temp_days[i]);
    }
    
    return day_count;
}

const char* get_dropdown_option(lv_obj_t *dropdown, int index) {
    const char *options = lv_dropdown_get_options(dropdown);
    if (!options) return NULL;
    
    const char *start = options;
    int current_index = 0;
    
    while (*start && current_index < index) {
        // 查找下一个换行符
        while (*start && *start != '\n') start++;
        if (*start == '\n') {
            start++; // 跳过换行符
            current_index++;
        }
    }
    
    if (current_index == index) {
        // 找到选项的开始位置
        const char *option_start = start;
        
        // 找到选项的结束位置（换行符或字符串结束）
        const char *end = option_start;
        while (*end && *end != '\n') end++;
        
        // 创建一个临时缓冲区来存储选项
        static char buffer[32];
        int len = end - option_start;
        if (len > 0 && len < sizeof(buffer)) {
            strncpy(buffer, option_start, len);
            buffer[len] = '\0';
            return buffer;
        }
    }
    
    return NULL;
}