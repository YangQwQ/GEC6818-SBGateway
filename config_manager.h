// config_manager.h - 基于 SQLite 的配置管理器
#ifndef CONFIG_MANAGER_H
#define CONFIG_MANAGER_H

#include "../sqlite3/sqlite3.h"
#include <stdbool.h>

typedef struct config_manager_t config_manager_t;

config_manager_t *config_manager_create(const char *db_path);
void              config_manager_destroy(config_manager_t *manager);
bool              config_file_exists(config_manager_t *manager);

// 读取（键不存在时返回 false）
bool config_read_int(config_manager_t *m, const char *key, int *value);
bool config_read_double(config_manager_t *m, const char *key, double *value);
bool config_read_bool(config_manager_t *m, const char *key, bool *value);
bool config_read_string(config_manager_t *m, const char *key, char *buf, int buf_size);

// 写入（即时持久化）
bool config_write_int(config_manager_t *m, const char *key, int value);
bool config_write_double(config_manager_t *m, const char *key, double value);
bool config_write_bool(config_manager_t *m, const char *key, bool value);
bool config_write_string(config_manager_t *m, const char *key, const char *value);

// SQLite 模式下写入即时持久化，此函数为兼容空操作
bool config_save(config_manager_t *manager);

// 重置为默认配置
bool create_default_config(config_manager_t *manager);

// 调试：打印所有配置
void config_print_all(config_manager_t *manager);

#endif // CONFIG_MANAGER_H
