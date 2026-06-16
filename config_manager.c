// config_manager.c - 基于 SQLite 的配置管理器
#include "config_manager.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

struct config_manager_t {
    char     db_path[256];
    sqlite3 *db;
};

// ===================================== 内部辅助 =====================================
static int db_init_schema(sqlite3 *db)
{
    const char *sql =
        "CREATE TABLE IF NOT EXISTS config ("
        "  key   TEXT PRIMARY KEY,"
        "  value TEXT NOT NULL"
        ");";
    char *err = NULL;
    int rc = sqlite3_exec(db, sql, NULL, NULL, &err);
    if (rc != SQLITE_OK) {
        printf("config: 建表失败: %s\n", err);
        sqlite3_free(err);
        return -1;
    }
    return 0;
}

static void insert_defaults(sqlite3 *db)
{
    const char *sql =
        "INSERT OR IGNORE INTO config (key, value) VALUES "
        "('version',             '1.0'),"
        "('mqtt_server',         '47.121.196.193'),"
        "('mqtt_port',           '1883'),"
        "('mqtt_gateway_id',     ''),"
        "('mqtt_gateway_token',  ''),"
        "('mqtt_topic',          'v1/gateway/telemetry'),"
        "('rest_server_url',     'http://localhost:8080'),"
        "('rest_username',       'tenant@thingsboard.org'),"
        "('rest_password',       'tenant'),"
        "('data_fetch_interval', '300');";

    char *err = NULL;
    sqlite3_exec(db, sql, NULL, NULL, &err);
    if (err) {
        printf("config: 默认值写入失败: %s\n", err);
        sqlite3_free(err);
    }

    // 用户槽位
    for (int i = 0; i < 10; i++) {
        char k1[32], k2[32];
        snprintf(k1, sizeof(k1), "username_%d", i);
        snprintf(k2, sizeof(k2), "password_%d", i);
        char *e = NULL;
        sqlite3_exec(db,
            "INSERT OR IGNORE INTO config (key, value) VALUES "
            "('username_' || CAST(? AS TEXT), ''),"
            "('password_' || CAST(? AS TEXT), '');",
            NULL, NULL, &e);
        // 上面用变量方式在两个 DB 里不太方便，改用简单方式
        if (e) { sqlite3_free(e); e = NULL; }

        // 直接用 key+value 插入
        sqlite3_stmt *stmt = NULL;
        sqlite3_prepare_v2(db,
            "INSERT OR IGNORE INTO config (key, value) VALUES (?, '')",
            -1, &stmt, NULL);
        sqlite3_bind_text(stmt, 1, k1, -1, SQLITE_STATIC);
        sqlite3_step(stmt); sqlite3_finalize(stmt);

        sqlite3_prepare_v2(db,
            "INSERT OR IGNORE INTO config (key, value) VALUES (?, '')",
            -1, &stmt, NULL);
        sqlite3_bind_text(stmt, 1, k2, -1, SQLITE_STATIC);
        sqlite3_step(stmt); sqlite3_finalize(stmt);
    }
}

// 通用值读取
static char *db_get_value(sqlite3 *db, const char *key)
{
    static char buf[512];
    sqlite3_stmt *stmt = NULL;
    sqlite3_prepare_v2(db,
        "SELECT value FROM config WHERE key=?", -1, &stmt, NULL);
    sqlite3_bind_text(stmt, 1, key, -1, SQLITE_STATIC);
    int rc = sqlite3_step(stmt);
    if (rc == SQLITE_ROW) {
        const char *v = (const char *)sqlite3_column_text(stmt, 0);
        if (v) { strncpy(buf, v, sizeof(buf) - 1); buf[sizeof(buf) - 1] = '\0'; }
        else buf[0] = '\0';
        sqlite3_finalize(stmt);
        return buf;
    }
    sqlite3_finalize(stmt);
    return NULL;
}

// 通用值写入
static bool db_set_value(sqlite3 *db, const char *key, const char *value)
{
    sqlite3_stmt *stmt = NULL;
    sqlite3_prepare_v2(db,
        "INSERT OR REPLACE INTO config (key, value) VALUES (?, ?)",
        -1, &stmt, NULL);
    sqlite3_bind_text(stmt, 1, key,  -1, SQLITE_STATIC);
    sqlite3_bind_text(stmt, 2, value, -1, SQLITE_STATIC);
    int rc = sqlite3_step(stmt);
    sqlite3_finalize(stmt);
    return rc == SQLITE_DONE;
}

// ===================================== 公共 API =====================================
config_manager_t *config_manager_create(const char *db_path)
{
    if (!db_path) return NULL;

    config_manager_t *m = calloc(1, sizeof(config_manager_t));
    if (!m) return NULL;

    strncpy(m->db_path, db_path, sizeof(m->db_path) - 1);

    int rc = sqlite3_open(db_path, &m->db);
    if (rc != SQLITE_OK) {
        printf("config: 打开数据库失败: %s\n", sqlite3_errmsg(m->db));
        sqlite3_close(m->db);
        free(m);
        return NULL;
    }

    if (db_init_schema(m->db) != 0) {
        sqlite3_close(m->db);
        free(m);
        return NULL;
    }

    insert_defaults(m->db);
    return m;
}

void config_manager_destroy(config_manager_t *m)
{
    if (!m) return;
    if (m->db) sqlite3_close(m->db);
    free(m);
}

bool config_file_exists(config_manager_t *m)
{
    if (!m) return false;
    return access(m->db_path, F_OK) == 0;
}

// ---- 读取 ----
bool config_read_int(config_manager_t *m, const char *key, int *value)
{
    if (!m || !key || !value) return false;
    char *v = db_get_value(m->db, key);
    if (!v) return false;
    *value = atoi(v);
    return true;
}

bool config_read_double(config_manager_t *m, const char *key, double *value)
{
    if (!m || !key || !value) return false;
    char *v = db_get_value(m->db, key);
    if (!v) return false;
    *value = atof(v);
    return true;
}

bool config_read_bool(config_manager_t *m, const char *key, bool *value)
{
    if (!m || !key || !value) return false;
    char *v = db_get_value(m->db, key);
    if (!v) return false;
    *value = (strcmp(v, "true") == 0 || strcmp(v, "1") == 0);
    return true;
}

bool config_read_string(config_manager_t *m, const char *key, char *buf, int buf_size)
{
    if (!m || !key || !buf || buf_size <= 0) return false;
    char *v = db_get_value(m->db, key);
    if (!v) return false;
    strncpy(buf, v, buf_size - 1);
    buf[buf_size - 1] = '\0';
    return true;
}

// ---- 写入（即时持久化） ----
static char g_write_buf[64]; // 线程不安全，但本项目单线程够用

bool config_write_int(config_manager_t *m, const char *key, int value)
{
    snprintf(g_write_buf, sizeof(g_write_buf), "%d", value);
    return db_set_value(m->db, key, g_write_buf);
}

bool config_write_double(config_manager_t *m, const char *key, double value)
{
    snprintf(g_write_buf, sizeof(g_write_buf), "%g", value);
    return db_set_value(m->db, key, g_write_buf);
}

bool config_write_bool(config_manager_t *m, const char *key, bool value)
{
    return db_set_value(m->db, key, value ? "true" : "false");
}

bool config_write_string(config_manager_t *m, const char *key, const char *value)
{
    return db_set_value(m->db, key, value);
}

// ---- 兼容旧 API ----
bool config_save(config_manager_t *m)
{
    (void)m;
    return true; // SQLite 即时写入，无需显式保存
}

bool create_default_config(config_manager_t *m)
{
    if (!m || !m->db) return false;
    // 清空所有配置
    sqlite3_exec(m->db, "DELETE FROM config", NULL, NULL, NULL);
    insert_defaults(m->db);
    return true;
}

void config_print_all(config_manager_t *m)
{
    if (!m || !m->db) return;
    printf("当前配置:\n");
    sqlite3_stmt *stmt = NULL;
    sqlite3_prepare_v2(m->db, "SELECT key, value FROM config ORDER BY key", -1, &stmt, NULL);
    while (sqlite3_step(stmt) == SQLITE_ROW) {
        printf("  %s = %s\n",
               sqlite3_column_text(stmt, 0),
               sqlite3_column_text(stmt, 1));
    }
    sqlite3_finalize(stmt);
}
