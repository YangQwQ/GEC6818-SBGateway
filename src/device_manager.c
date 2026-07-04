// device_manager.c - 设备管理模块
#include "device_manager.h"
#include "mqtt_manager.h"
#include "sensor_data_manager.h"
#include "ui_global.h"
#include "../ui/components/ui_comp_sensorkv.h"
#include "../ui/components/ui_comp_devicepanelitem.h"
#include <stdio.h>
#include <stdlib.h>

/*********************************** 传感器面板可见性管理 ***********************************/
// 跟踪每个传感器是否收到过数据
static bool sensor_has_data[7] = {false}; // 索引 = sensor_type_t

/*********************************** 传感器类型 → UI 对象映射 ***********************************/
static lv_obj_t *get_sensor_kv(sensor_type_t type)
{
    switch (type) {
    case SENSOR_TEMPERATURE:      return ui_Temp;
    case SENSOR_HUMIDITY:         return ui_Humi;
    case SENSOR_LIGHT:            return ui_Light;
    case SENSOR_DISSOLVED_OXYGEN: return ui_DissolvedOxygen;
    case SENSOR_PH:               return ui_PHSensor;
    case SENSOR_TURBIDITY:        return ui_Turbidity;
    default: return NULL;
    }
}

static const char *get_sensor_name(sensor_type_t type)
{
    switch (type) {
    case SENSOR_TEMPERATURE:      return "温度";
    case SENSOR_HUMIDITY:         return "湿度";
    case SENSOR_LIGHT:            return "光照";
    case SENSOR_DISSOLVED_OXYGEN: return "溶解氧";
    case SENSOR_PH:               return "PH";
    case SENSOR_TURBIDITY:        return "浊度";
    default: return "未知";
    }
}

static const char *get_sensor_unit(sensor_type_t type)
{
    switch (type) {
    case SENSOR_TEMPERATURE:      return "°C";
    case SENSOR_HUMIDITY:         return "%";
    case SENSOR_LIGHT:            return "Lux";
    case SENSOR_DISSOLVED_OXYGEN: return "mg/L";
    case SENSOR_PH:               return "";
    case SENSOR_TURBIDITY:        return "NTU";
    default: return "";
    }
}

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

  // 创建设备面板（使用新版 DevicePanelItem 组件）
  lv_obj_t *device_panel = ui_DevicePanelItem_create(ui_DeviceList);
  devices[index].name = ui_comp_get_child(device_panel, UI_COMP_DEVICEPANELITEM_DEVICENAMELABEL);
  devices[index].status = ui_comp_get_child(device_panel, UI_COMP_DEVICEPANELITEM_DEVICESTATLABEL);
  devices[index].goBtn = ui_comp_get_child(device_panel, UI_COMP_DEVICEPANELITEM_DEVICEGOBTN);

  devices[index].type = deviceType;
  devices[index].last_update_time = 0;

  lv_subject_init_int(&devices[index].value[0], 0);
  lv_subject_init_int(&devices[index].value[1], 0);
  lv_subject_init_int(&devices[index].value[2], 0);

  const char *short_name = get_sensor_name(deviceType);
  lv_label_set_text(devices[index].name, short_name);
  device_count++;
}

void device_set_value(sensor_type_t deviceType, int32_t value1, int32_t value2, int32_t value3) {
  // 更新 SensorKV 组件 — 手动设置进度条和标签
  lv_obj_t *kv = get_sensor_kv(deviceType);
  if (kv) {
    lv_obj_t *bar = ui_comp_get_child(kv, UI_COMP_SENSORKV_VALUEBAR);
    lv_obj_t *label = ui_comp_get_child(kv, UI_COMP_SENSORKV_VALUELABEL);
    if (bar) {
      lv_bar_set_value(bar, value1, LV_ANIM_ON);
      // 按比例着色（低值绿色 → 高值红色）
      int32_t min = lv_bar_get_min_value(bar);
      int32_t max = lv_bar_get_max_value(bar);
      int32_t range = max - min;
      if (range > 0) {
        int32_t percent = (value1 - min) * 100 / range;
        if (percent < 0) percent = 0;
        if (percent > 100) percent = 100;
        uint16_t h = (uint16_t)(120 - (percent * 120 / 100));
        lv_color_t color = lv_color_hsv_to_rgb(h, 100, 75);
        lv_obj_set_style_bg_color(bar, color, LV_PART_INDICATOR);
      }
    }
    if (label) {
      char buf[32];
      snprintf(buf, sizeof(buf), "%d%s", value1, get_sensor_unit(deviceType));
      lv_label_set_text(label, buf);
    }
  }

  // 标记该传感器已收到数据，并更新面板可见性
  if (deviceType > None && deviceType <= SENSOR_TURBIDITY) {
    if (!sensor_has_data[deviceType]) {
      sensor_has_data[deviceType] = true;
      update_sensor_visibility();
    }
  }

  // 查找或创建设备记录
  for (int i = 0; i < MAX_DEVICES; i++) {
    if (devices[i].type == deviceType) {
      if (lv_subject_get_int(&devices[i].value[0]) == value1
          && lv_subject_get_int(&devices[i].value[1]) == value2
          && lv_subject_get_int(&devices[i].value[2]) == value3)
        return;

      devices[i].last_update_time = 0;
      lv_subject_set_int(&devices[i].value[0], value1);
      lv_subject_set_int(&devices[i].value[1], value2);
      lv_subject_set_int(&devices[i].value[2], value3);

      add_log("数据更新: %s: %d%s\n",
              get_sensor_name(deviceType), value1, get_sensor_unit(deviceType));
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
  static int visibility_check_counter = 0;

  for (int i = 0; i < device_count; i++) {
    if (devices[i].type == None)
      continue;
    else {
      char str[20] = {0};
      devices[i].last_update_time += devices[i].last_update_time < 120 ? 1 : 0;
      devices[i].last_update_time < 120 ? sprintf(str, "在线(%03d)", devices[i].last_update_time) : sprintf(str, "离线");
      lv_label_set_text(devices[i].status, str);
    }
  }

  // 每 5 秒检查一次传感器面板可见性
  visibility_check_counter++;
  if (visibility_check_counter >= 5) {
    visibility_check_counter = 0;
    update_sensor_visibility();
  }
}

// 初始化所有传感器 — 全部显示面板，值为进度条下限（模拟无数据状态）
// TODO: 有真实设备后移除此函数中的默认值设置
void device_init(void) {
    sensor_type_t all_types[] = {
        SENSOR_TEMPERATURE, SENSOR_HUMIDITY, SENSOR_LIGHT,
        SENSOR_DISSOLVED_OXYGEN, SENSOR_PH, SENSOR_TURBIDITY
    };

    for (int i = 0; i < 6; i++) {
        sensor_type_t type = all_types[i];

        // 添加到左侧设备列表
        add_device(type);

        // 获取该传感器 KV 进度条最小值
        lv_obj_t *kv = get_sensor_kv(type);
        int32_t min_val = 0;
        if (kv) {
            lv_obj_t *bar = ui_comp_get_child(kv, UI_COMP_SENSORKV_VALUEBAR);
            if (bar) min_val = lv_bar_get_min_value(bar);
        }

        // 设最小值为初始值，触发面板显示
        device_set_value(type, min_val, 0, 0);
    }
}

// 传感器类型 → Tab1 面板 + Tab2 图表的映射
typedef struct {
    sensor_type_t type;
    lv_obj_t **panel;    // Tab1 监测面板（可为 NULL，共享面板）
    lv_obj_t **chart;    // Tab2 图表面板
    sensor_type_t *shared_with; // 与之共享面板的另一个传感器类型（可为 NULL）
} sensor_visibility_t;

// 注意: 温度和湿度共享 ui_SensorPanel，仅当两者都离线无数据时才隐藏
static sensor_visibility_t sensor_vis_map[] = {
    { SENSOR_TEMPERATURE,      &ui_SensorPanel,           &ui_TempChart,           (sensor_type_t[]){SENSOR_HUMIDITY, None} },
    { SENSOR_HUMIDITY,         &ui_SensorPanel,           &ui_HumiChart,           (sensor_type_t[]){SENSOR_TEMPERATURE, None} },
    { SENSOR_LIGHT,            &ui_SensorPanel1,          &ui_LightChart,          NULL },
    { SENSOR_DISSOLVED_OXYGEN, &ui_SensorPanel2,          &ui_DissolvedOxygenChart, NULL },
    { SENSOR_PH,               &ui_SensorPanel3,          &ui_PHChart,             NULL },
    { SENSOR_TURBIDITY,        &ui_SensorPanel4,          &ui_TurbidityChart,      NULL },
    { None, NULL, NULL, NULL }
};

// 检查设备是否离线且从未收到数据
static bool is_sensor_empty(sensor_type_t type)
{
    if (type <= None || type > SENSOR_TURBIDITY) return true;
    if (sensor_has_data[type]) return false; // 收到过数据就不隐藏

    // 查找设备记录
    for (int i = 0; i < MAX_DEVICES; i++) {
        if (devices[i].type == type) {
            // 在线（last_update_time < 120）就不隐藏
            return (devices[i].last_update_time >= 120);
        }
    }
    return true; // 设备不存在，视为空
}

// 更新传感器面板/图表的可见性
void update_sensor_visibility(void)
{
    for (int i = 0; sensor_vis_map[i].type != None; i++) {
        sensor_type_t type = sensor_vis_map[i].type;
        bool hide = is_sensor_empty(type);

        // 如果有共享面板，只有当双方都为空时才隐藏
        if (sensor_vis_map[i].shared_with) {
            sensor_type_t other = sensor_vis_map[i].shared_with[0];
            hide = is_sensor_empty(type) && is_sensor_empty(other);
        }

        // 更新 Tab1 面板
        if (sensor_vis_map[i].panel && *sensor_vis_map[i].panel) {
            if (hide) {
                lv_obj_add_flag(*sensor_vis_map[i].panel, LV_OBJ_FLAG_HIDDEN);
            } else {
                lv_obj_remove_flag(*sensor_vis_map[i].panel, LV_OBJ_FLAG_HIDDEN);
            }
        }

        // 更新 Tab2 图表
        if (sensor_vis_map[i].chart && *sensor_vis_map[i].chart) {
            if (hide) {
                lv_obj_add_flag(*sensor_vis_map[i].chart, LV_OBJ_FLAG_HIDDEN);
            } else {
                lv_obj_remove_flag(*sensor_vis_map[i].chart, LV_OBJ_FLAG_HIDDEN);
            }
        }
    }
}

/*********************************** 观察者回调 ***********************************/
static void bar_value_observer_cb(lv_observer_t *observer, lv_subject_t *subject) {
  lv_obj_t *bar = lv_observer_get_target(observer);
  int32_t new_value = lv_subject_get_int(subject);
  lv_bar_set_value(bar, new_value, LV_ANIM_ON);

  int32_t min = lv_bar_get_min_value(bar);
  int32_t max = lv_bar_get_max_value(bar);
  int32_t range = max - min;

  if (range > 0) {
    int32_t percent = (new_value - min) * 100 / range;
    if (percent < 0) percent = 0;
    if (percent > 100) percent = 100;
    // 绿色(120°) → 红色(0°)，低值绿色，高值红色
    uint16_t h = (uint16_t)(120 - (percent * 120 / 100));
    lv_color_t color = lv_color_hsv_to_rgb(h, 100, 75);
    lv_obj_set_style_bg_color(bar, color, LV_PART_INDICATOR);
  }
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
  lv_tabview_set_act(ui_MainTabView, target_tab_index, LV_ANIM_ON);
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

// 从本地 DB 读取每个传感器的最新数据，统一刷新面板
void device_refresh_panels_from_db(void) {
    for (int s = 1; s <= SENSOR_TURBIDITY; s++) {
        sensor_type_t type = (sensor_type_t)s;

        // 找最新的数据：从后往前遍历日期，从后往前遍历小时槽位
        sensor_history_t *hist = &sensors[s - 1];
        float best_v1 = INVALID_VALUE;

        for (int d = hist->day_count - 1; d >= 0; d--) {
            for (int i = DATA_POINTS_PER_DAY - 1; i >= 0; i--) {
                if (sensor_value_is_valid(hist->days[d].v1[i])) {
                    best_v1 = hist->days[d].v1[i];
                    break;
                }
            }
            if (best_v1 != INVALID_VALUE) break;
        }

        if (best_v1 != INVALID_VALUE) {
            // 更新面板为最新本地值
            int32_t val = (int32_t)best_v1;
            lv_obj_t *kv = get_sensor_kv(type);
            if (kv) {
                lv_obj_t *bar = ui_comp_get_child(kv, UI_COMP_SENSORKV_VALUEBAR);
                lv_obj_t *label = ui_comp_get_child(kv, UI_COMP_SENSORKV_VALUELABEL);
                if (bar) lv_bar_set_value(bar, val, LV_ANIM_OFF);
                if (label) {
                    char buf[32];
                    snprintf(buf, sizeof(buf), "%d%s", val, get_sensor_unit(type));
                    lv_label_set_text(label, buf);
                }
            }
            sensor_has_data[s] = true;

            // 仅在数据值变化时重置设备在线计时器（与 device_set_value 逻辑一致）
            for (int j = 0; j < device_count; j++) {
                if (devices[j].type == type) {
                    if (lv_subject_get_int(&devices[j].value[0]) != val) {
                        devices[j].last_update_time = 0;
                        lv_subject_set_int(&devices[j].value[0], val);
                    }
                    break;
                }
            }
        }
    }
    update_sensor_visibility();
}
