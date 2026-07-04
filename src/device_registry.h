// device_registry.h — 统一设备注册表
#ifndef DEVICE_REGISTRY_H
#define DEVICE_REGISTRY_H

#include <stdbool.h>
#include <stddef.h>

#define DEV_REG_MAX_DEVICES 16
#define DEV_REG_NAME_LEN    32
#define DEV_REG_VALUE_LEN   128

typedef enum {
    DEV_TYPE_SENSOR = 0,
    DEV_TYPE_SWITCH,
    DEV_TYPE_CAMERA,
    DEV_TYPE_COUNT
} dev_type_t;

typedef struct {
    int         id;
    dev_type_t  type;
    char        name[DEV_REG_NAME_LEN];
    char        description[64];
    bool        is_online;
    char        current_value[DEV_REG_VALUE_LEN];
    bool        can_query;
    bool        can_control;
    int         sensor_type_id;  // sensor_type_t 枚举值，-1 表示不适用
    int         switch_id;       // 开关索引（0..SWITCH_COUNT-1），-1 表示不适用
} device_entry_t;

void          dev_reg_init(void);
int           dev_reg_get_count(void);
device_entry_t* dev_reg_get_by_index(int index);
device_entry_t* dev_reg_get_by_id(int id);

bool dev_reg_query_value(int dev_id, char *out, size_t out_size);
bool dev_reg_list_all_json(char *out, size_t out_size);
bool dev_reg_query_sensors_json(char *out, size_t out_size);
bool dev_reg_query_switches_json(char *out, size_t out_size);

bool dev_reg_set_switch_by_key(const char *key, bool state);
bool dev_reg_get_switch_by_key(const char *key, bool *state);
bool dev_reg_set_switch_by_index(int index, bool state);
bool dev_reg_get_switch_by_index(int index, bool *state);
bool dev_reg_set_camera_power(bool on);
bool dev_reg_get_camera_power(void);

void dev_reg_refresh(void);

#endif
