// config_manager.c - 更新版，添加REST API配置
#include "config_manager.h"
#include "cjson/cJSON.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

struct config_manager_t {
    char filepath[256];
    cJSON* config_root;
    bool modified;
};

static void create_default_config_internal(cJSON* root);

config_manager_t* config_manager_create(const char* filepath) {
    if (!filepath) return NULL;
    
    config_manager_t* manager = (config_manager_t*)malloc(sizeof(config_manager_t));
    if (!manager) return NULL;
    
    strncpy(manager->filepath, filepath, sizeof(manager->filepath) - 1);
    manager->modified = false;
    
    if (access(filepath, F_OK) == 0) {
        FILE* file = fopen(filepath, "r");
        if (file) {
            fseek(file, 0, SEEK_END);
            long file_size = ftell(file);
            fseek(file, 0, SEEK_SET);
            
            char* json_data = (char*)malloc(file_size + 1);
            if (json_data) {
                fread(json_data, 1, file_size, file);
                json_data[file_size] = '\0';
                
                manager->config_root = cJSON_Parse(json_data);
                free(json_data);
            }
            fclose(file);
        }
        
        if (!manager->config_root) {
            manager->config_root = cJSON_CreateObject();
            create_default_config_internal(manager->config_root);
            manager->modified = true;
        }
    } else {
        manager->config_root = cJSON_CreateObject();
        create_default_config_internal(manager->config_root);
        manager->modified = true;
        config_save(manager);
    }
    
    return manager;
}

static void create_default_config_internal(cJSON* root) {
    if (!root) return;
    
    cJSON_AddNumberToObject(root, "version", 1.0);
    
    // 用户数据
    for (int i = 0; i < 10; i++) {
        char username_key[32] = {0};
        char password_key[32] = {0};
        
        sprintf(username_key, "username_%d", i);
        sprintf(password_key, "password_%d", i);
        
        cJSON_AddStringToObject(root, username_key, "");
        cJSON_AddStringToObject(root, password_key, "");
    }

    // MQTT配置
    cJSON_AddStringToObject(root, "mqtt_server", "47.121.196.193");
    cJSON_AddNumberToObject(root, "mqtt_port", 1883);
    cJSON_AddStringToObject(root, "mqtt_gateway_id", "");
    cJSON_AddStringToObject(root, "mqtt_gateway_token", "");
    cJSON_AddStringToObject(root, "mqtt_gateway_pwd", "");
    cJSON_AddStringToObject(root, "mqtt_topic", "v1/gateway/telemetry");
    cJSON_AddStringToObject(root, "mqtt_client_id", "GateWay1");
    cJSON_AddStringToObject(root, "mqtt_username", "Yang");
    cJSON_AddStringToObject(root, "mqtt_password", "125890abc");
    cJSON_AddStringToObject(root, "mqtt_telemetry_topic", "v1/gateway/telemetry");
    
    // REST API配置
    cJSON_AddStringToObject(root, "rest_server_url", "http://localhost:8080");
    cJSON_AddStringToObject(root, "rest_username", "tenant@thingsboard.org");
    cJSON_AddStringToObject(root, "rest_password", "tenant");
    
    // 数据获取间隔（秒）
    cJSON_AddNumberToObject(root, "data_fetch_interval", 300);  // 默认5分钟

    cJSON* settings = cJSON_CreateObject();
    if (settings) {
        cJSON_AddItemToObject(root, "settings", settings);
    }
}

bool config_file_exists(config_manager_t* manager) {
    if (!manager) return false;
    return (access(manager->filepath, F_OK) == 0);
}

bool config_read_int(config_manager_t* manager, const char* key, int* value) {
    if (!manager || !key || !value) return false;
    
    cJSON* item = cJSON_GetObjectItem(manager->config_root, key);
    if (item && cJSON_IsNumber(item)) {
        *value = item->valueint;
        return true;
    }
    return false;
}

bool config_read_double(config_manager_t* manager, const char* key, double* value) {
    if (!manager || !key || !value) return false;
    
    cJSON* item = cJSON_GetObjectItem(manager->config_root, key);
    if (item && cJSON_IsNumber(item)) {
        *value = item->valuedouble;
        return true;
    }
    return false;
}

bool config_read_bool(config_manager_t* manager, const char* key, bool* value) {
    if (!manager || !key || !value) return false;
    
    cJSON* item = cJSON_GetObjectItem(manager->config_root, key);
    if (item && cJSON_IsBool(item)) {
        *value = cJSON_IsTrue(item);
        return true;
    }
    return false;
}

bool config_read_string(config_manager_t* manager, const char* key, char* buffer, int buffer_size) {
    if (!manager || !key || !buffer || buffer_size <= 0) return false;
    
    cJSON* item = cJSON_GetObjectItem(manager->config_root, key);
    if (item && cJSON_IsString(item) && item->valuestring) {
        strncpy(buffer, item->valuestring, buffer_size - 1);
        buffer[buffer_size - 1] = '\0';
        return true;
    }
    return false;
}

bool config_write_int(config_manager_t* manager, const char* key, int value) {
    if (!manager || !key) return false;
    
    cJSON* item = cJSON_GetObjectItem(manager->config_root, key);
    if (item) {
        if (cJSON_IsNumber(item)) {
            cJSON_SetNumberValue(item, value);
            manager->modified = true;
            return true;
        }
    } else {
        cJSON_AddNumberToObject(manager->config_root, key, value);
        manager->modified = true;
        return true;
    }
    return false;
}

bool config_write_double(config_manager_t* manager, const char* key, double value) {
    if (!manager || !key) return false;
    
    cJSON* item = cJSON_GetObjectItem(manager->config_root, key);
    if (item) {
        if (cJSON_IsNumber(item)) {
            cJSON_SetNumberValue(item, value);
            manager->modified = true;
            return true;
        }
    } else {
        cJSON_AddNumberToObject(manager->config_root, key, value);
        manager->modified = true;
        return true;
    }
    return false;
}

bool config_write_bool(config_manager_t* manager, const char* key, bool value) {
    if (!manager || !key) return false;
    
    cJSON* item = cJSON_GetObjectItem(manager->config_root, key);
    if (item) {
        if (cJSON_IsBool(item)) {
            cJSON_SetBoolValue(item, value);
            manager->modified = true;
            return true;
        }
    } else {
        cJSON_AddBoolToObject(manager->config_root, key, value);
        manager->modified = true;
        return true;
    }
    return false;
}

bool config_write_string(config_manager_t* manager, const char* key, const char* value) {
    if (!manager || !key || !value) return false;
    
    cJSON* item = cJSON_GetObjectItem(manager->config_root, key);
    if (item) {
        if (cJSON_IsString(item)) {
            cJSON_SetValuestring(item, value);
            manager->modified = true;
            return true;
        }
    } else {
        cJSON_AddStringToObject(manager->config_root, key, value);
        manager->modified = true;
        return true;
    }
    return false;
}

bool config_save(config_manager_t* manager) {
    if (!manager) return false;
    
    if (!manager->modified) {
        return true;
    }
    
    char* json_str = cJSON_Print(manager->config_root);
    if (!json_str) return false;
    
    FILE* file = fopen(manager->filepath, "w");
    if (!file) {
        free(json_str);
        return false;
    }
    
    fprintf(file, "%s", json_str);
    fclose(file);
    free(json_str);
    
    manager->modified = false;
    return true;
}

bool create_default_config(config_manager_t* manager) {
    if (!manager) return false;
    
    if (manager->config_root) {
        cJSON_Delete(manager->config_root);
    }
    
    manager->config_root = cJSON_CreateObject();
    create_default_config_internal(manager->config_root);
    manager->modified = true;
    
    return config_save(manager);
}

void config_manager_destroy(config_manager_t* manager) {
    if (!manager) return;
    
    if (manager->modified) {
        config_save(manager);
    }
    
    if (manager->config_root) {
        cJSON_Delete(manager->config_root);
    }
    
    free(manager);
}

void config_print_all(config_manager_t* manager) {
    if (!manager || !manager->config_root) return;
    
    char* json_str = cJSON_Print(manager->config_root);
    if (json_str) {
        printf("当前配置内容:\n%s\n", json_str);
        free(json_str);
    }
}