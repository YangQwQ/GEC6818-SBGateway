// device_manager.c - 设备管理模块
#include "device_manager.h"
#include "mqtt_manager.h"
#include "ui_global.h"
#include <stdio.h>
#include <stdlib.h>

/*********************************** 设备管理 ***********************************/
void add_device(sensor_type_t deviceType) {
  int index = device_count;
  if (device_count >= MAX_DEVICES) {
    add_log("设备数达上限\n");
    return;
  } else {
    for (int i = 0; i < device_count; i++) {
      if (devices[i].type == None) {
        index = i;
        break;
      }
    }
  }

  char message[32] = {0};
  sprintf(message, "添加设备%d\n", index + 1);
  add_log(message);

  // 创建设备
  lv_obj_t *device_panel = ui_SingleDevicePanel_create(ui_DeviceList);
  char name[24] = {0};
  devices[index].name = ui_comp_get_child(device_panel, 1);
  devices[index].status = ui_comp_get_child(device_panel, 2);
  devices[index].goBtn = ui_comp_get_child(device_panel, 3);

  devices[index].type = deviceType;
  devices[index].last_update_time = 0;

  lv_subject_init_int(&devices[index].value[0], 0);
  lv_subject_init_int(&devices[index].value[1], 0);
  lv_subject_init_int(&devices[index].value[2], 0);

  switch (deviceType) {
  case SENSOR_TEMP_HUMI:
    sprintf(name, "温湿");
    lv_label_bind_text(ui_LabelTempture, &devices[index].value[0], "%d°C");
    lv_bar_bind_value(ui_BarTempture, &devices[index].value[0]);
    lv_label_bind_text(ui_LabelHumidity, &devices[index].value[1], "%d\%");
    lv_bar_bind_value(ui_BarHumidity, &devices[index].value[1]);
    lv_obj_add_event_cb(devices[index].goBtn, btn_change_tab_cb, LV_EVENT_CLICKED, (void *)0);
    break;
  case SENSOR_PH:
    sprintf(name, "酸碱");
    lv_label_bind_text(ui_LabelPH1, &devices[index].value[0], "%d");
    lv_bar_bind_value(ui_BarPH1, &devices[index].value[0]);
    lv_obj_add_event_cb(devices[index].goBtn, btn_change_tab_cb, LV_EVENT_CLICKED, (void *)0);
    break;
  case SENSOR_ELEMENTS:
    sprintf(name, "元素");
    lv_label_bind_text(ui_LabelTempture1, &devices[index].value[0], "%d");
    lv_bar_bind_value(ui_BarTempture1, &devices[index].value[0]);
    lv_label_bind_text(ui_LabelHumidity1, &devices[index].value[1], "%d");
    lv_bar_bind_value(ui_BarHumidity1, &devices[index].value[1]);
    lv_label_bind_text(ui_LabelPH1, &devices[index].value[2], "%d");
    lv_bar_bind_value(ui_BarPH1, &devices[index].value[2]);
    lv_obj_add_event_cb(devices[index].goBtn, btn_change_tab_cb, LV_EVENT_CLICKED, (void *)0);
    break;
  case SENSOR_LIGHT:
    sprintf(name, "光照");
    lv_label_bind_text(ui_LabelLight, &devices[index].value[0], "%d");
    lv_bar_bind_value(ui_BarLight, &devices[index].value[0]);
    lv_obj_add_event_cb(devices[index].goBtn, btn_change_tab_cb, LV_EVENT_CLICKED, (void *)1);
    break;
  case SENSOR_PM25:
    sprintf(name, "尘埃");
    lv_label_bind_text(ui_LabelPM25, &devices[index].value[0], "%d");
    lv_bar_bind_value(ui_BarPM25, &devices[index].value[0]);
    lv_obj_add_event_cb(devices[index].goBtn, btn_change_tab_cb, LV_EVENT_CLICKED, (void *)2);
    break;
  case SENSOR_CO2:
    sprintf(name, "气压");
    lv_label_bind_text(ui_LabelCO2, &devices[index].value[0], "%d");
    lv_bar_bind_value(ui_BarCO2, &devices[index].value[0]);
    lv_obj_add_event_cb(devices[index].goBtn, btn_change_tab_cb, LV_EVENT_CLICKED, (void *)2);
    break;
  }

  lv_label_set_text(devices[index].name, name);
  device_count++;
}

void device_set_value(sensor_type_t deviceType, int32_t value1, int32_t value2, int32_t value3) {
  for (int i = 0; i < MAX_DEVICES; i++) {
    if (devices[i].type == deviceType) {
      if (lv_subject_get_int(&devices[i].value[0]) == value1 && lv_subject_get_int(&devices[i].value[1]) == value2 && lv_subject_get_int(&devices[i].value[2]) == value3)
        return;

      devices[i].last_update_time = 0;
      lv_subject_set_int(&devices[i].value[0], value1);
      lv_subject_set_int(&devices[i].value[1], value2);
      lv_subject_set_int(&devices[i].value[2], value3);
      add_log("数据更新: ");
      switch (deviceType) {
      case SENSOR_TEMP_HUMI:
        add_log("温度湿度: %d°C, %d%%\n", value1, value2);
        break;
      case SENSOR_PH:
        add_log("PH: %d\n", value1);
        break;
      case SENSOR_ELEMENTS:
        add_log("氮磷钾: %d, %d, %d\n", value1, value2, value3);
        break;
      case SENSOR_LIGHT:
        add_log("光照强度: %d\n", value1);
        break;
      case SENSOR_PM25:
        add_log("PM2.5: %d\n", value1);
        break;
      case SENSOR_CO2:
        add_log("气压: %d\n", value1);
        break;
      default:
        add_log("未知设备\n");
        break;
      }
      return;
    } else if (devices[i].type == None) {
      add_device(deviceType);
      device_set_value(deviceType, value1, value2, value3);
      return;
    }
  }
}

int get_device_index(sensor_type_t deviceType) {
  for (int i = 0; i < device_count; i++) {
    if (devices[i].type == deviceType)
      return i;
    else if (devices[i].type == None)
      break;
  }
  return MAX_DEVICES + 1;
}

void device_time_update(void) {
  for (int i = 0; i < device_count; i++) {
    if (devices[i].type == None)
      return;
    else {
      char str[20] = {0};
      devices[i].last_update_time += devices[i].last_update_time < 120 ? 1 : 0;
      devices[i].last_update_time < 120 ? sprintf(str, "在线(%03d)", devices[i].last_update_time) : sprintf(str, "离线(000)");
      lv_label_set_text(devices[i].status, str);
    }
  }
}

void device_init(void) { add_device(SENSOR_TEMP_HUMI); }

/*********************************** 观察者回调 ***********************************/
static void bar_value_observer_cb(lv_observer_t *observer, lv_subject_t *subject) {
  lv_obj_t *bar = lv_observer_get_target(observer);
  int32_t new_value = lv_subject_get_int(subject);
  lv_bar_set_value(bar, new_value, LV_ANIM_ON);

  int32_t val = lv_bar_get_value(bar);
  int32_t max = lv_bar_get_max_value(bar);
  int32_t percent = (val * 100) / max;

  uint16_t h;
  uint8_t s = 100, l = 80;
  h = (uint16_t)((float)(50 - abs(percent - 50)) / 50 * 120);
  lv_color_t color = lv_color_hsv_to_rgb(h, s, l);
  lv_obj_set_style_bg_color(bar, color, LV_PART_INDICATOR);
}

lv_observer_t *lv_bar_bind_value(lv_obj_t *bar, lv_subject_t *subject) {
  if (subject->type != LV_SUBJECT_TYPE_INT) {
    LV_LOG_WARN("主题类型必须为整数 (LV_SUBJECT_TYPE_INT)");
    return NULL;
  }
  lv_observer_t *observer = lv_subject_add_observer_obj(subject, bar_value_observer_cb, bar, NULL);
  return observer;
}

/**
 * @brief 用于切换标签页的通用按钮回调函数
 * @param e 事件对象
 */
static void btn_change_tab_cb(lv_event_t *e) {
  uint32_t target_tab_index = (uint32_t)lv_event_get_user_data(e);
  lv_tabview_set_act(ui_TabView, target_tab_index, LV_ANIM_ON);
}

// /*********************************** 发送传感器数据 ***********************************/
// void send_sensor_data_to_mqtt(sensor_type_t sensor_type, const char* value1,
//                              const char* value2, const char* value3) {
//     // 检查MQTT是否已连接
//     if (!mqtt_is_connected()) {
//         add_log("MQTT未连接，无法上传数据\n");
//         return;
//     }

//     // 根据传感器类型构建设备名
//     char device_name[32];
//     snprintf(device_name, sizeof(device_name), "Sensor%d", sensor_type);

//     // 设置设备名称
//     mqtt_set_device_name(device_name);

//     // 根据传感器类型添加数据
//     switch (sensor_type) {
//         case SENSOR_TEMP_HUMI:
//             mqtt_add_double_value("temperature", atof(value1));
//             mqtt_add_double_value("humidity", atof(value2));
//             break;

//         case SENSOR_ELEMENTS:
//             mqtt_add_double_value("element1", atof(value1));
//             mqtt_add_double_value("element2", atof(value2));
//             mqtt_add_double_value("element3", atof(value3));
//             break;

//         case SENSOR_PH:
//             mqtt_add_double_value("ph", atof(value1));
//             break;

//         case SENSOR_LIGHT:
//             mqtt_add_double_value("light_intensity", atof(value1));
//             break;

//         case SENSOR_PM25:
//             mqtt_add_double_value("pm25", atof(value1));
//             break;

//         case SENSOR_CO2:
//             mqtt_add_double_value("co2", atof(value1));
//             break;

//         default:
//             add_log("未知传感器类型\n");
//             return;
//     }

//     // 发送遥测数据
//     if (mqtt_send_telemetry_async()) {
//         add_log("传感器数据上传成功\n");
//     } else {
//         add_log("传感器数据上传失败\n");
//     }

//     // 清空遥测数据
//     mqtt_clear_telemetry();
// }

// void upload_sensor_data(sensor_type_t sensor_type, int32_t value1,
//                        int32_t value2, int32_t value3) {
//     // 将数值转换为字符串
//     char str1[32], str2[32], str3[32];
//     snprintf(str1, sizeof(str1), "%d", value1);
//     snprintf(str2, sizeof(str2), "%d", value2);
//     snprintf(str3, sizeof(str3), "%d", value3);

//     // 发送数据
//     send_sensor_data_to_mqtt(sensor_type, str1, str2, str3);
// }
