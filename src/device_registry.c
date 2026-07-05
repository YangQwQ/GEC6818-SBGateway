// device_registry.c — 统一设备注册表实现
#include "device_registry.h"
#include "device_manager.h"
#include "rpc_queue_manager.h"
#include "mqtt_manager.h"
#include "sensor_data_manager.h"
#include "ui_global.h"
#include <stdio.h>
#include <string.h>

static device_entry_t g_devices[DEV_REG_MAX_DEVICES];
static int g_dev_count = 0;
static bool g_camera_powered = true;

// 传感器名称映射
static const char *sensor_names[] = {
    NULL, "温度", "湿度", "光照", "溶解氧", "PH", "浊度"
};
static const char *sensor_units[] = {
    NULL, "°C", "%", "Lux", "mg/L", "", "NTU"
};

void dev_reg_init(void) {
    g_dev_count = 0;

    // 注册 6 个传感器
    for (int i = 1; i <= 6; i++) {
        device_entry_t *d = &g_devices[g_dev_count];
        d->id = g_dev_count;
        d->type = DEV_TYPE_SENSOR;
        snprintf(d->name, DEV_REG_NAME_LEN, "%s", sensor_names[i]);
        snprintf(d->description, sizeof(d->description), "%s传感器", sensor_names[i]);
        d->is_online = false;
        snprintf(d->current_value, DEV_REG_VALUE_LEN, "--");
        d->can_query = true;
        d->can_control = false;
        d->sensor_type_id = i;
        d->switch_id = 0;
        g_dev_count++;
    }

    // 注册 8 个虚拟开关（电机电源、摄像头电源、6 个传感器电源）
    for (int i = 0; i < SWITCH_COUNT; i++) {
        device_entry_t *d = &g_devices[g_dev_count];
        d->id = g_dev_count;
        d->type = DEV_TYPE_SWITCH;
        snprintf(d->name, DEV_REG_NAME_LEN, "%s", g_switch_defs[i].name);
        snprintf(d->description, sizeof(d->description), "%s控制", g_switch_defs[i].name);
        d->is_online = true;
        snprintf(d->current_value, DEV_REG_VALUE_LEN, "OFF");
        d->can_query = true;
        d->can_control = true;
        d->sensor_type_id = -1;
        d->switch_id = i;
        g_dev_count++;
    }

    // 注册摄像头
    device_entry_t *d = &g_devices[g_dev_count];
    d->id = g_dev_count;
    d->type = DEV_TYPE_CAMERA;
    snprintf(d->name, DEV_REG_NAME_LEN, "Camera-01");
    snprintf(d->description, sizeof(d->description), "摄像头设备");
    d->is_online = true;
    snprintf(d->current_value, DEV_REG_VALUE_LEN, "ON");
    d->can_query = true;
    d->can_control = true;
    d->sensor_type_id = -1;
    d->switch_id = 0;
    g_dev_count++;

    printf("设备注册表: 已注册 %d 个设备\n", g_dev_count);
}

int dev_reg_get_count(void) { return g_dev_count; }

device_entry_t* dev_reg_get_by_index(int index) {
    if (index < 0 || index >= g_dev_count) return NULL;
    return &g_devices[index];
}

device_entry_t* dev_reg_get_by_id(int id) {
    for (int i = 0; i < g_dev_count; i++) {
        if (g_devices[i].id == id) return &g_devices[i];
    }
    return NULL;
}

void dev_reg_refresh(void) {
    // 刷新传感器值
    for (int i = 0; i < g_dev_count; i++) {
        device_entry_t *d = &g_devices[i];
        switch (d->type) {
        case DEV_TYPE_SENSOR: {
            // 从 device_manager 获取设备状态
            for (int j = 0; j < MAX_DEVICES; j++) {
                if (devices[j].type == d->sensor_type_id) {
                    int32_t v = lv_subject_get_int(&devices[j].value[0]);
                    d->is_online = (devices[j].last_update_time < 120);
                    snprintf(d->current_value, DEV_REG_VALUE_LEN, "%d%s",
                             v, sensor_units[d->sensor_type_id] ? sensor_units[d->sensor_type_id] : "");
                    break;
                }
            }
            break;
        }
        case DEV_TYPE_SWITCH: {
            bool st = rpc_get_switch_state_by_index(d->switch_id);
            snprintf(d->current_value, DEV_REG_VALUE_LEN, st ? "ON" : "OFF");
            d->is_online = true;
            break;
        }
        case DEV_TYPE_CAMERA:
            snprintf(d->current_value, DEV_REG_VALUE_LEN, g_camera_powered ? "ON" : "OFF");
            d->is_online = g_camera_powered;
            break;
        default:
            break;
        }
    }
}

bool dev_reg_query_value(int dev_id, char *out, size_t out_size) {
    dev_reg_refresh();
    device_entry_t *d = dev_reg_get_by_id(dev_id);
    if (!d) return false;
    snprintf(out, out_size, "{\"id\":%d,\"name\":\"%s\",\"type\":%d,\"value\":\"%s\",\"online\":%s}",
             d->id, d->name, d->type, d->current_value, d->is_online ? "true" : "false");
    return true;
}

bool dev_reg_list_all_json(char *out, size_t out_size) {
    dev_reg_refresh();
    int pos = snprintf(out, out_size, "{\"devices\":[");
    for (int i = 0; i < g_dev_count; i++) {
        device_entry_t *d = &g_devices[i];
        pos += snprintf(out + pos, out_size - pos,
            "%s{\"id\":%d,\"name\":\"%s\",\"type\":%d,\"value\":\"%s\",\"online\":%s}",
            i > 0 ? "," : "", d->id, d->name, d->type, d->current_value,
            d->is_online ? "true" : "false");
    }
    pos += snprintf(out + pos, out_size - pos, "]}");
    return true;
}

bool dev_reg_query_sensors_json(char *out, size_t out_size) {
    dev_reg_refresh();
    int pos = snprintf(out, out_size, "{\"sensors\":[");
    bool first = true;
    for (int i = 0; i < g_dev_count; i++) {
        if (g_devices[i].type != DEV_TYPE_SENSOR) continue;
        device_entry_t *d = &g_devices[i];
        pos += snprintf(out + pos, out_size - pos,
            "%s{\"name\":\"%s\",\"value\":\"%s\",\"online\":%s}",
            first ? "" : ",", d->name, d->current_value,
            d->is_online ? "true" : "false");
        first = false;
    }
    pos += snprintf(out + pos, out_size - pos, "]}");
    return true;
}

bool dev_reg_query_switches_json(char *out, size_t out_size) {
    dev_reg_refresh();
    int pos = snprintf(out, out_size, "{\"switches\":[");
    bool first = true;
    for (int i = 0; i < g_dev_count; i++) {
        if (g_devices[i].type != DEV_TYPE_SWITCH) continue;
        device_entry_t *d = &g_devices[i];
        int sw_idx = d->switch_id;
        pos += snprintf(out + pos, out_size - pos,
            "%s{\"name\":\"%s\",\"key\":\"%s\",\"state\":\"%s\"}",
            first ? "" : ",",
            d->name,
            (sw_idx >= 0 && sw_idx < SWITCH_COUNT) ? g_switch_defs[sw_idx].key : "unknown",
            d->current_value);
        first = false;
    }
    pos += snprintf(out + pos, out_size - pos, "]}");
    return true;
}

bool dev_reg_set_switch_by_key(const char *key, bool state) {
    int idx = switch_key_to_index(key);
    if (idx < 0) return false;
    printf("设备注册表: 设置 %s(%s) = %s\n", g_switch_defs[idx].name, key, state ? "ON" : "OFF");
    // 直接更新内部状态（AI/本地调用立即生效，不等 RPC 队列）
    rpc_set_switch_state(idx, state);
    // 入队 RPC 处理（更新 UI 开关组件）+ 发布 MQTT 属性
    enqueue_rpc_message(key, state);
    mqtt_publish_all_switches();
    return true;
}

bool dev_reg_get_switch_by_key(const char *key, bool *state) {
    if (!state) return false;
    *state = rpc_get_switch_state_by_key(key);
    return true;
}

bool dev_reg_set_switch_by_index(int index, bool state) {
    if (index < 0 || index >= SWITCH_COUNT) return false;
    return dev_reg_set_switch_by_key(g_switch_defs[index].key, state);
}

bool dev_reg_get_switch_by_index(int index, bool *state) {
    if (!state) return false;
    *state = rpc_get_switch_state_by_index(index);
    return true;
}

bool dev_reg_set_camera_power(bool on) {
    g_camera_powered = on;
    return true;
}

bool dev_reg_get_camera_power(void) {
    return g_camera_powered;
}
