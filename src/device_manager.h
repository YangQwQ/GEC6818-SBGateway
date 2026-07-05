#ifndef DEVICE_MANAGER_H
#define DEVICE_MANAGER_H

#include "lvgl/lvgl.h"
#include "ui_global.h"
#include "./ui/ui.h"
#include "mqtt_manager.h"

// 设备管理函数
void device_init(void);
void add_device(sensor_type_t deviceType);
void device_set_value(sensor_type_t deviceType, int32_t value1, int32_t value2, int32_t value3);
int get_device_index(sensor_type_t deviceType);
void device_time_update(void);
void update_sensor_visibility(void);
void device_refresh_panels_from_db(void);
const char *get_sensor_name(sensor_type_t type);
const char *get_sensor_unit(sensor_type_t type);

// 设备值绑定函数
lv_observer_t *lv_bar_bind_value(lv_obj_t *bar, lv_subject_t *subject);
static void bar_value_observer_cb(lv_observer_t *observer, lv_subject_t *subject);
static void btn_change_tab_cb(lv_event_t *e);

// 发送传感器数据到MQTT
void send_sensor_data_to_mqtt(sensor_type_t sensor_type, const char* value1, 
                             const char* value2, const char* value3);
// 统一发送函数
void upload_sensor_data(sensor_type_t sensor_type, int32_t value1, 
                       int32_t value2, int32_t value3);

#endif // DEVICE_MANAGER_H