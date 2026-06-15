#ifndef CONFIG_MANAGER_H
#define CONFIG_MANAGER_H

#include <stdbool.h>

// 配置管理器句柄
typedef struct config_manager_t config_manager_t;

// 创建配置管理器
config_manager_t* config_manager_create(const char* filepath);

// 销毁配置管理器
void config_manager_destroy(config_manager_t* manager);

// 检查配置文件是否存在
bool config_file_exists(config_manager_t* manager);

// 读取配置值函数
bool config_read_int(config_manager_t* manager, const char* key, int* value);
bool config_read_double(config_manager_t* manager, const char* key, double* value);
bool config_read_bool(config_manager_t* manager, const char* key, bool* value);
bool config_read_string(config_manager_t* manager, const char* key, char* buffer, int buffer_size);

// 写入配置值函数
bool config_write_int(config_manager_t* manager, const char* key, int value);
bool config_write_double(config_manager_t* manager, const char* key, double value);
bool config_write_bool(config_manager_t* manager, const char* key, bool value);
bool config_write_string(config_manager_t* manager, const char* key, const char* value);

// 保存配置到文件
bool config_save(config_manager_t* manager);

// 创建默认配置文件
bool create_default_config(config_manager_t* manager);

// 打印当前所有配置（调试用）
void config_print_all(config_manager_t* manager);

#endif // CONFIG_MANAGER_H