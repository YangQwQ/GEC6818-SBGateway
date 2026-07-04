#ifndef SYNC_TIME_H
#define SYNC_TIME_H

#include <time.h>
#include <stdatomic.h>
#include <pthread.h>

// 同步状态枚举
typedef enum {
    SYNC_NOT_STARTED,
    SYNC_IN_PROGRESS,
    SYNC_SUCCESS,
    SYNC_FAILED
} sync_status_t;

// 线程同步数据结构
typedef struct {
    pthread_t sync_thread;
    pthread_mutex_t mutex;
    atomic_bool should_exit;
    time_t synced_time;
    sync_status_t status;
    char status_msg[128];
    int retry_count;
} time_sync_context_t;

// 函数声明
int init_time_sync(void);
time_t get_last_synced_time(void);
int is_time_synced(void);
const char* get_sync_status(void);
sync_status_t get_sync_status_enum(void);
void cleanup_time_sync(void);

#endif // SYNC_TIME_H