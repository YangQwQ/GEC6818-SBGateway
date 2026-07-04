// sensor_data_manager.c - 传感器数据管理器 (SQLite 版)
#include "sensor_data_manager.h"
#include "config_manager.h"
#include "mqtt_manager.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <math.h>
#include "./ui/ui.h"

static sqlite3 *g_db = NULL;
static config_manager_t *g_config = NULL;
static char g_db_path[256] = "./sensor_data.db";

sensor_history_t sensors[MAX_SENSORS];

// ===================================== SQLite 辅助函数 =====================================
static int db_open(const char *path)
{
    int rc = sqlite3_open(path, &g_db);
    if (rc != SQLITE_OK) {
        printf("SQLite 打开失败: %s\n", sqlite3_errmsg(g_db));
        sqlite3_close(g_db);
        g_db = NULL;
        return -1;
    }
    return 0;
}

static int db_init_schema(void)
{
    const char *sql =
        "CREATE TABLE IF NOT EXISTS sensor_data ("
        "  sensor_type INTEGER NOT NULL,"
        "  date TEXT NOT NULL,"
        "  hour_slot INTEGER NOT NULL,"
        "  v1 REAL DEFAULT -1,"
        "  v2 REAL DEFAULT -1,"
        "  v3 REAL DEFAULT -1,"
        "  PRIMARY KEY (sensor_type, date, hour_slot)"
        ");"
        "CREATE INDEX IF NOT EXISTS idx_sensor_date ON sensor_data(sensor_type, date);";

    char *err = NULL;
    int rc = sqlite3_exec(g_db, sql, NULL, NULL, &err);
    if (rc != SQLITE_OK) {
        printf("SQLite 建表失败: %s\n", err);
        sqlite3_free(err);
        return -1;
    }
    return 0;
}

// 将数据库数据加载到内存缓存
static int db_load_to_memory(void)
{
    const char *sql =
        "SELECT sensor_type, date, hour_slot, v1, v2, v3 "
        "FROM sensor_data ORDER BY sensor_type, date, hour_slot";

    sqlite3_stmt *stmt = NULL;
    int rc = sqlite3_prepare_v2(g_db, sql, -1, &stmt, NULL);
    if (rc != SQLITE_OK) {
        printf("SQLite 查询失败: %s\n", sqlite3_errmsg(g_db));
        return -1;
    }

    while (sqlite3_step(stmt) == SQLITE_ROW) {
        int sensor_type = sqlite3_column_int(stmt, 0);
        const char *date = (const char *)sqlite3_column_text(stmt, 1);
        int hour_slot = sqlite3_column_int(stmt, 2);
        float v1 = (float)sqlite3_column_double(stmt, 3);
        float v2 = (float)sqlite3_column_double(stmt, 4);
        float v3 = (float)sqlite3_column_double(stmt, 5);

        int sensor_index = sensor_type - 1;
        if (sensor_index < 0 || sensor_index >= MAX_SENSORS) continue;
        if (hour_slot < 0 || hour_slot >= DATA_POINTS_PER_DAY) continue;

        // 查找或创建对应日期的数据
        int day_idx = -1;
        for (int i = 0; i < sensors[sensor_index].day_count; i++) {
            if (strcmp(sensors[sensor_index].days[i].date, date) == 0) {
                day_idx = i;
                break;
            }
        }

        if (day_idx == -1) {
            // 扩展天数
            if (sensors[sensor_index].day_count >= sensors[sensor_index].max_days) {
                int new_max = sensors[sensor_index].max_days + 10;
                sensor_day_data_t *new_days = realloc(sensors[sensor_index].days,
                                                       new_max * sizeof(sensor_day_data_t));
                if (!new_days) continue;
                sensors[sensor_index].days = new_days;
                sensors[sensor_index].max_days = new_max;
            }

            day_idx = sensors[sensor_index].day_count;
            memset(&sensors[sensor_index].days[day_idx], 0, sizeof(sensor_day_data_t));
            strncpy(sensors[sensor_index].days[day_idx].date, date, 10);
            sensors[sensor_index].days[day_idx].date[10] = '\0';

            for (int i = 0; i < DATA_POINTS_PER_DAY; i++) {
                sensors[sensor_index].days[day_idx].v1[i] = INVALID_VALUE;
                sensors[sensor_index].days[day_idx].v2[i] = INVALID_VALUE;
                sensors[sensor_index].days[day_idx].v3[i] = INVALID_VALUE;
            }
            sensors[sensor_index].day_count++;
        }

        sensors[sensor_index].days[day_idx].v1[hour_slot] = v1;
        sensors[sensor_index].days[day_idx].v2[hour_slot] = v2;
        sensors[sensor_index].days[day_idx].v3[hour_slot] = v3;
    }

    sqlite3_finalize(stmt);
    return 0;
}

// 将一条数据写入数据库（使用 INSERT OR REPLACE 实现 upsert）
static int db_upsert_sensor_data(sensor_type_t sensor_type, const char *date,
                                  int hour_slot, float v1, float v2, float v3)
{
    if (!g_db) return -1;

    const char *sql =
        "INSERT OR REPLACE INTO sensor_data (sensor_type, date, hour_slot, v1, v2, v3) "
        "VALUES (?, ?, ?, ?, ?, ?)";

    sqlite3_stmt *stmt = NULL;
    int rc = sqlite3_prepare_v2(g_db, sql, -1, &stmt, NULL);
    if (rc != SQLITE_OK) return -1;

    sqlite3_bind_int(stmt, 1, sensor_type);
    sqlite3_bind_text(stmt, 2, date, -1, SQLITE_STATIC);
    sqlite3_bind_int(stmt, 3, hour_slot);
    sqlite3_bind_double(stmt, 4, v1);
    sqlite3_bind_double(stmt, 5, v2);
    sqlite3_bind_double(stmt, 6, v3);

    rc = sqlite3_step(stmt);
    sqlite3_finalize(stmt);
    return (rc == SQLITE_DONE) ? 0 : -1;
}

// ===================================== 公共 API =====================================
int sensor_data_init(const char *filename, config_manager_t *cfg)
{
    g_config = cfg;

    if (filename && filename[0] != '\0') {
        strncpy(g_db_path, filename, sizeof(g_db_path) - 1);
        g_db_path[sizeof(g_db_path) - 1] = '\0';
    }

    // 初始化内存缓存
    for (int i = 0; i < MAX_SENSORS; i++) {
        sensors[i].days = NULL;
        sensors[i].day_count = 0;
        sensors[i].max_days = 0;
    }

    // 打开数据库
    if (db_open(g_db_path) != 0) return -1;
    if (db_init_schema() != 0) return -1;

    // 加载到内存
    return db_load_to_memory();
}

void sensor_data_cleanup()
{
    for (int i = 0; i < MAX_SENSORS; i++) {
        if (sensors[i].days) {
            free(sensors[i].days);
            sensors[i].days = NULL;
        }
        sensors[i].day_count = 0;
        sensors[i].max_days = 0;
    }

    if (g_db) {
        sqlite3_close(g_db);
        g_db = NULL;
    }
}


// 更新传感器数据（同时更新内存和数据库）
// from_rest: true 表示来自 REST API 拉取，不触发 MQTT 上传
void update_sensor_data(sensor_type_t sensor_type, float v1, float v2, float v3, bool from_rest)
{
    if (sensor_type < SENSOR_TEMPERATURE || sensor_type > SENSOR_TURBIDITY) return;

    int sensor_index = sensor_type - 1;

    // 获取当前日期
    time_t now = time(NULL);
    struct tm *tm_info = localtime(&now);
    char date_str[11];
    strftime(date_str, sizeof(date_str), "%Y-%m-%d", tm_info);

    int hour_slot = get_data_index_by_hour(tm_info->tm_hour);

    // 查找或创建当天数据
    int day_idx = -1;
    for (int i = 0; i < sensors[sensor_index].day_count; i++) {
        if (strcmp(sensors[sensor_index].days[i].date, date_str) == 0) {
            day_idx = i;
            break;
        }
    }

    if (day_idx == -1) {
        if (sensors[sensor_index].day_count >= sensors[sensor_index].max_days) {
            int new_max = sensors[sensor_index].max_days + 10;
            sensor_day_data_t *new_days = realloc(sensors[sensor_index].days,
                                                   new_max * sizeof(sensor_day_data_t));
            if (!new_days) return;
            sensors[sensor_index].days = new_days;
            sensors[sensor_index].max_days = new_max;
        }

        day_idx = sensors[sensor_index].day_count;
        memset(&sensors[sensor_index].days[day_idx], 0, sizeof(sensor_day_data_t));
        strncpy(sensors[sensor_index].days[day_idx].date, date_str, 10);
        sensors[sensor_index].days[day_idx].date[10] = '\0';

        for (int i = 0; i < DATA_POINTS_PER_DAY; i++) {
            sensors[sensor_index].days[day_idx].v1[i] = INVALID_VALUE;
            sensors[sensor_index].days[day_idx].v2[i] = INVALID_VALUE;
            sensors[sensor_index].days[day_idx].v3[i] = INVALID_VALUE;
        }
        sensors[sensor_index].day_count++;
    }

    // 更新内存
    if (v1 >= 0) sensors[sensor_index].days[day_idx].v1[hour_slot] = v1;
    if (v2 >= 0) sensors[sensor_index].days[day_idx].v2[hour_slot] = v2;
    if (v3 >= 0) sensors[sensor_index].days[day_idx].v3[hour_slot] = v3;

    // 写入 SQLite
    db_upsert_sensor_data(sensor_type, date_str, hour_slot,
                          sensors[sensor_index].days[day_idx].v1[hour_slot],
                          sensors[sensor_index].days[day_idx].v2[hour_slot],
                          sensors[sensor_index].days[day_idx].v3[hour_slot]);

    // 非 REST 来源的数据更新，若开启上传开关则通过 MQTT 上传
    if (!from_rest && g_config) {
        bool upload_enabled = false;
        if (config_read_bool(g_config, "feat_upload", &upload_enabled) && upload_enabled) {
            if (sensor_value_is_valid(v1)) {
                mqtt_publish_sensor_telemetry(sensor_type, v1);
            }
        }
    }
}

// 在指定时间更新传感器数据（用于调试页面手动设置历史/未来数据）
// from_rest: true 表示来自 REST API 拉取，不触发 MQTT 上传
void update_sensor_data_at_time(sensor_type_t sensor_type, float v1, float v2, float v3,
                                 const char *date_str, int hour, bool from_rest)
{
    if (sensor_type < SENSOR_TEMPERATURE || sensor_type > SENSOR_TURBIDITY) return;
    if (!date_str || date_str[0] == '\0') return;
    if (hour < 0 || hour >= DATA_POINTS_PER_DAY) return;

    int sensor_index = sensor_type - 1;

    // 查找或创建对应日期的数据
    int day_idx = -1;
    for (int i = 0; i < sensors[sensor_index].day_count; i++) {
        if (strcmp(sensors[sensor_index].days[i].date, date_str) == 0) {
            day_idx = i;
            break;
        }
    }

    if (day_idx == -1) {
        if (sensors[sensor_index].day_count >= sensors[sensor_index].max_days) {
            int new_max = sensors[sensor_index].max_days + 10;
            sensor_day_data_t *new_days = realloc(sensors[sensor_index].days,
                                                   new_max * sizeof(sensor_day_data_t));
            if (!new_days) return;
            sensors[sensor_index].days = new_days;
            sensors[sensor_index].max_days = new_max;
        }

        day_idx = sensors[sensor_index].day_count;
        memset(&sensors[sensor_index].days[day_idx], 0, sizeof(sensor_day_data_t));
        strncpy(sensors[sensor_index].days[day_idx].date, date_str, 10);
        sensors[sensor_index].days[day_idx].date[10] = '\0';

        for (int i = 0; i < DATA_POINTS_PER_DAY; i++) {
            sensors[sensor_index].days[day_idx].v1[i] = INVALID_VALUE;
            sensors[sensor_index].days[day_idx].v2[i] = INVALID_VALUE;
            sensors[sensor_index].days[day_idx].v3[i] = INVALID_VALUE;
        }
        sensors[sensor_index].day_count++;
    }

    // 更新内存
    if (v1 >= 0) sensors[sensor_index].days[day_idx].v1[hour] = v1;
    if (v2 >= 0) sensors[sensor_index].days[day_idx].v2[hour] = v2;
    if (v3 >= 0) sensors[sensor_index].days[day_idx].v3[hour] = v3;

    // 写入 SQLite
    db_upsert_sensor_data(sensor_type, date_str, hour,
                          sensors[sensor_index].days[day_idx].v1[hour],
                          sensors[sensor_index].days[day_idx].v2[hour],
                          sensors[sensor_index].days[day_idx].v3[hour]);

    // 非 REST 来源的数据更新，若开启上传开关则通过 MQTT 上传
    if (!from_rest && g_config) {
        bool upload_enabled = false;
        if (config_read_bool(g_config, "feat_upload", &upload_enabled) && upload_enabled) {
            if (sensor_value_is_valid(v1)) {
                mqtt_publish_sensor_telemetry(sensor_type, v1);
            }
        }
    }
}

// ===================================== 图表数据查询 =====================================
int get_data_index_by_hour(int hour)
{
    // 每小时一个槽位：0→00:00, 1→01:00, ..., 23→23:00
    // 点 24 留给次日 00:00，不由当日直接填充
    if (hour >= 0 && hour <= 23) return hour;
    return 0;
}

void get_chart_data_for_date(const char *date, sensor_type_t sensor_type,
                              float *v1_data, float *v2_data, float *v3_data)
{
    int sensor_index = sensor_type - 1;

    for (int i = 0; i < DATA_POINTS_PER_DAY; i++) {
        v1_data[i] = INVALID_VALUE;
        v2_data[i] = INVALID_VALUE;
        v3_data[i] = INVALID_VALUE;
    }

    for (int i = 0; i < sensors[sensor_index].day_count; i++) {
        if (strcmp(sensors[sensor_index].days[i].date, date) == 0) {
            memcpy(v1_data, sensors[sensor_index].days[i].v1, DATA_POINTS_PER_DAY * sizeof(float));
            memcpy(v2_data, sensors[sensor_index].days[i].v2, DATA_POINTS_PER_DAY * sizeof(float));
            memcpy(v3_data, sensors[sensor_index].days[i].v3, DATA_POINTS_PER_DAY * sizeof(float));

            // 把 ≤0 的值也视为无效，防止 ThingsBoard 空数据点干扰图表
            for (int j = 0; j < DATA_POINTS_PER_DAY; j++) {
                if (!sensor_value_is_valid(v1_data[j])) v1_data[j] = INVALID_VALUE;
                if (!sensor_value_is_valid(v2_data[j])) v2_data[j] = INVALID_VALUE;
                if (!sensor_value_is_valid(v3_data[j])) v3_data[j] = INVALID_VALUE;
            }
            break;
        }
    }
}

void fill_invalid_values(float *data, int size)
{
    // 收集所有有效点的 (index, value)
    int valid_indices[25]; // DATA_POINTS_PER_DAY
    float valid_values[25];
    int valid_count = 0;

    for (int i = 0; i < size; i++) {
        if (data[i] != INVALID_VALUE) {
            valid_indices[valid_count] = i;
            valid_values[valid_count] = data[i];
            valid_count++;
        }
    }

    // 完全无数据：全部置为 0（垂直掉到 0 点）
    if (valid_count == 0) {
        for (int i = 0; i < size; i++) data[i] = 0.0f;
        return;
    }

    // 仅一个有效点：全部设为该值（水平线）
    if (valid_count == 1) {
        for (int i = 0; i < size; i++) data[i] = valid_values[0];
        return;
    }

    // 线性插值
    int seg = 0; // 当前区段 [valid_indices[seg], valid_indices[seg+1]]
    for (int i = 0; i < size; i++) {
        if (data[i] != INVALID_VALUE) continue; // 已有数据跳过

        // 找到 i 所在的区段
        if (i < valid_indices[0]) {
            // 左端外侧 — 外推到第一个有效点
            data[i] = valid_values[0];
        } else if (i > valid_indices[valid_count - 1]) {
            // 右端外侧 — 外推到最后一个有效点
            data[i] = valid_values[valid_count - 1];
        } else {
            // 在两个有效点之间 — 线性插值
            // 推进 seg 直到 i 落在 [valid_indices[seg], valid_indices[seg+1]] 之间
            while (seg < valid_count - 1 && i > valid_indices[seg + 1]) seg++;

            int idx_left  = valid_indices[seg];
            int idx_right = valid_indices[seg + 1];
            float val_left  = valid_values[seg];
            float val_right = valid_values[seg + 1];

            float t = (float)(i - idx_left) / (float)(idx_right - idx_left);
            data[i] = val_left + (val_right - val_left) * t;
        }
    }
}

// ===================================== 日期下拉框 =====================================
void update_date_dropdowns()
{
    if (!data_loaded) return;

    time_t now = time(NULL);
    struct tm *tm_info = localtime(&now);
    int current_year = tm_info->tm_year + 1900;
    int current_month = tm_info->tm_mon + 1;
    int current_day = tm_info->tm_mday;

    char years[100][5];
    int year_count = 0;

    for (int s = 0; s < MAX_SENSORS; s++) {
        for (int d = 0; d < sensors[s].day_count; d++) {
            char year_str[5];
            strncpy(year_str, sensors[s].days[d].date, 4);
            year_str[4] = '\0';

            int found = 0;
            for (int i = 0; i < year_count; i++) {
                if (strcmp(years[i], year_str) == 0) { found = 1; break; }
            }
            if (!found) { strcpy(years[year_count], year_str); year_count++; }
        }
    }

    if (year_count == 0) {
        char buf[5]; snprintf(buf, sizeof(buf), "%d", current_year);
        lv_dropdown_set_options(ui_DetailYearDropdown, buf);
        lv_dropdown_set_selected(ui_DetailYearDropdown, 0);

        char month_str[3]; snprintf(month_str, sizeof(month_str), "%02d", current_month);
        lv_dropdown_set_options(ui_DetailMonthDropdown, month_str);
        lv_dropdown_set_selected(ui_DetailMonthDropdown, 0);

        char day_str[3]; snprintf(day_str, sizeof(day_str), "%02d", current_day);
        lv_dropdown_set_options(ui_DetailDayDropdown, day_str);
        lv_dropdown_set_selected(ui_DetailDayDropdown, 0);
        return;
    }

    // 年份降序排列
    for (int i = 0; i < year_count - 1; i++) {
        for (int j = i + 1; j < year_count; j++) {
            if (atoi(years[i]) < atoi(years[j])) {
                char temp[5]; strcpy(temp, years[i]);
                strcpy(years[i], years[j]); strcpy(years[j], temp);
            }
        }
    }

    lv_dropdown_set_options(ui_DetailYearDropdown, "");
    for (int i = 0; i < year_count; i++)
        lv_dropdown_add_option(ui_DetailYearDropdown, years[i], LV_DROPDOWN_POS_LAST);

    int sel_year = 0;
    for (int i = 0; i < year_count; i++) {
        if (atoi(years[i]) == current_year) { sel_year = i; break; }
    }
    lv_dropdown_set_selected(ui_DetailYearDropdown, sel_year);
    OnDetailYearChange(NULL);
}

int get_months_for_year(const char *year, char ***months_list)
{
    char temp_months[12][3];
    int month_count = 0;

    for (int s = 0; s < MAX_SENSORS; s++) {
        for (int d = 0; d < sensors[s].day_count; d++) {
            char date_year[5]; strncpy(date_year, sensors[s].days[d].date, 4); date_year[4] = '\0';
            if (strcmp(date_year, year) == 0) {
                char month_str[3]; strncpy(month_str, sensors[s].days[d].date + 5, 2); month_str[2] = '\0';
                int found = 0;
                for (int i = 0; i < month_count; i++) {
                    if (strcmp(temp_months[i], month_str) == 0) { found = 1; break; }
                }
                if (!found) { strcpy(temp_months[month_count], month_str); month_count++; }
            }
        }
    }

    for (int i = 0; i < month_count - 1; i++)
        for (int j = i + 1; j < month_count; j++)
            if (atoi(temp_months[i]) > atoi(temp_months[j])) {
                char temp[3]; strcpy(temp, temp_months[i]);
                strcpy(temp_months[i], temp_months[j]); strcpy(temp_months[j], temp);
            }

    *months_list = malloc(month_count * sizeof(char *));
    for (int i = 0; i < month_count; i++) (*months_list)[i] = strdup(temp_months[i]);
    return month_count;
}

int get_days_for_year_month(const char *year, const char *month, char ***days_list)
{
    char temp_days[31][3];
    int day_count = 0;

    for (int s = 0; s < MAX_SENSORS; s++) {
        for (int d = 0; d < sensors[s].day_count; d++) {
            char date_year[5], date_month[3];
            strncpy(date_year, sensors[s].days[d].date, 4); date_year[4] = '\0';
            strncpy(date_month, sensors[s].days[d].date + 5, 2); date_month[2] = '\0';
            if (strcmp(date_year, year) == 0 && strcmp(date_month, month) == 0) {
                char day_str[3]; strncpy(day_str, sensors[s].days[d].date + 8, 2); day_str[2] = '\0';
                int found = 0;
                for (int i = 0; i < day_count; i++) {
                    if (strcmp(temp_days[i], day_str) == 0) { found = 1; break; }
                }
                if (!found) { strcpy(temp_days[day_count], day_str); day_count++; }
            }
        }
    }

    for (int i = 0; i < day_count - 1; i++)
        for (int j = i + 1; j < day_count; j++)
            if (atoi(temp_days[i]) > atoi(temp_days[j])) {
                char temp[3]; strcpy(temp, temp_days[i]);
                strcpy(temp_days[i], temp_days[j]); strcpy(temp_days[j], temp);
            }

    *days_list = malloc(day_count * sizeof(char *));
    for (int i = 0; i < day_count; i++) (*days_list)[i] = strdup(temp_days[i]);
    return day_count;
}

const char* get_dropdown_option(lv_obj_t *dropdown, int index)
{
    const char *options = lv_dropdown_get_options(dropdown);
    if (!options) return NULL;
    const char *start = options;
    int cur = 0;
    while (*start && cur < index) {
        while (*start && *start != '\n') start++;
        if (*start == '\n') { start++; cur++; }
    }
    if (cur == index) {
        const char *end = start;
        while (*end && *end != '\n') end++;
        static char buf[32];
        int len = end - start;
        if (len > 0 && len < (int)sizeof(buf)) { strncpy(buf, start, len); buf[len] = '\0'; return buf; }
    }
    return NULL;
}

