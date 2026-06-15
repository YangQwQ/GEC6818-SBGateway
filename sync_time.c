// sync_time.c - 时间同步模块
#include "sync_time.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <sys/socket.h>
#include <netinet/in.h>
#include <arpa/inet.h>
#include <sys/time.h>
#include <netdb.h>
#include <errno.h>
#include <stdbool.h>

/*********************************** 宏定义 ***********************************/
#define NTP_SERVER "ntp.aliyun.com"
#define NTP_PORT 123
#define NTP_PACKET_SIZE 48
#define NTP_TIMESTAMP_DELTA 2208988800ull

/*********************************** 静态变量 ***********************************/
static time_sync_context_t sync_ctx = {
    .sync_thread = 0,
    .mutex = PTHREAD_MUTEX_INITIALIZER,
    .should_exit = false,
    .synced_time = 0,
    .status = SYNC_NOT_STARTED,
    .status_msg = {0},
    .retry_count = 0
};

/*********************************** 静态函数声明 ***********************************/
static time_t get_ntp_time_internal(void);
static int set_system_time_internal(time_t new_time);
static void* time_sync_thread_func(void* arg);

/*********************************** 内部函数 ***********************************/
static time_t get_ntp_time_internal(void) {
    int sockfd;
    struct sockaddr_in serv_addr;
    char packet[NTP_PACKET_SIZE];
    char buffer[NTP_PACKET_SIZE];
    time_t ntp_time = 0;

    // 创建UDP socket
    if ((sockfd = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP)) < 0) {
        perror("socket creation failed");
        return 0;
    }

    // 设置服务器地址和端口
    memset(&serv_addr, 0, sizeof(serv_addr));
    serv_addr.sin_family = AF_INET;
    serv_addr.sin_port = htons(NTP_PORT);

    // 解析NTP服务器主机名
    struct hostent *server = gethostbyname(NTP_SERVER);
    if (server == NULL) {
        fprintf(stderr, "Error: Could not resolve host %s\n", NTP_SERVER);
        close(sockfd);
        return 0;
    }
    memcpy(&serv_addr.sin_addr.s_addr, server->h_addr, server->h_length);

    // 设置超时 (2秒)
    struct timeval timeout;
    timeout.tv_sec = 2;
    timeout.tv_usec = 0;
    setsockopt(sockfd, SOL_SOCKET, SO_RCVTIMEO, &timeout, sizeof(timeout));

    // 构建NTP请求数据包
    memset(packet, 0, NTP_PACKET_SIZE);
    packet[0] = 0x1B; // LI=0, Version=3, Mode=3 (Client)

    // 发送请求
    if (sendto(sockfd, packet, NTP_PACKET_SIZE, 0,
               (struct sockaddr *)&serv_addr, sizeof(serv_addr)) < 0) {
        perror("sendto failed");
        close(sockfd);
        return 0;
    }

    // 接收响应
    socklen_t addr_len = sizeof(serv_addr);
    ssize_t recv_len = recvfrom(sockfd, buffer, NTP_PACKET_SIZE, 0,
                                (struct sockaddr *)&serv_addr, &addr_len);
    if (recv_len < NTP_PACKET_SIZE) {
        if (recv_len < 0 && errno == EWOULDBLOCK) {
            fprintf(stderr, "NTP request timeout\n");
        } else {
            fprintf(stderr, "Error: NTP response too short\n");
        }
        close(sockfd);
        return 0;
    }

    close(sockfd);

    // 解析时间
    unsigned int seconds_since_1900;
    memcpy(&seconds_since_1900, &buffer[40], sizeof(seconds_since_1900));
    seconds_since_1900 = ntohl(seconds_since_1900);

    ntp_time = (time_t)(seconds_since_1900 - NTP_TIMESTAMP_DELTA);
    return ntp_time;
}

static int set_system_time_internal(time_t new_time) {
    struct timeval tv;
    tv.tv_sec = new_time;
    tv.tv_usec = 0;

    if (settimeofday(&tv, NULL) < 0) {
        perror("settimeofday failed");
        return -1;
    }
    return 0;
}

static void* time_sync_thread_func(void* arg) {
    (void)arg; // 未使用参数
    
    // 第一次尝试前等待一小段时间
    usleep(500000);
    
    pthread_mutex_lock(&sync_ctx.mutex);
    sync_ctx.status = SYNC_IN_PROGRESS;
    strncpy(sync_ctx.status_msg, "正在同步时间...", sizeof(sync_ctx.status_msg));
    pthread_mutex_unlock(&sync_ctx.mutex);
    
    time_t ntp_time = 0;
    
    // 最多尝试3次
    for (int i = 0; i < 3 && !sync_ctx.should_exit; i++) {
        sync_ctx.retry_count = i + 1;
        
        pthread_mutex_lock(&sync_ctx.mutex);
        snprintf(sync_ctx.status_msg, sizeof(sync_ctx.status_msg), 
                "正在同步时间 (%d/3)...", i + 1);
        pthread_mutex_unlock(&sync_ctx.mutex);
        
        ntp_time = get_ntp_time_internal();
        
        if (ntp_time != 0) break;
        
        if (i < 2 && !sync_ctx.should_exit) {
            sleep(2);
        }
    }
    
    pthread_mutex_lock(&sync_ctx.mutex);
    
    if (ntp_time != 0) {
        // 设置系统时间
        if (set_system_time_internal(ntp_time) == 0) {
            sync_ctx.synced_time = ntp_time;
            sync_ctx.status = SYNC_SUCCESS;
            strncpy(sync_ctx.status_msg, "时间同步成功", sizeof(sync_ctx.status_msg));
            
            // 设置时区
            setenv("TZ", "CST-8", 1);
            tzset();
        } else {
            sync_ctx.status = SYNC_FAILED;
            strncpy(sync_ctx.status_msg, "设置系统时间失败", sizeof(sync_ctx.status_msg));
        }
    } else {
        sync_ctx.status = SYNC_FAILED;
        strncpy(sync_ctx.status_msg, "时间同步失败", sizeof(sync_ctx.status_msg));
    }
    
    pthread_mutex_unlock(&sync_ctx.mutex);
    
    return NULL;
}

/*********************************** 公共接口函数 ***********************************/
int init_time_sync(void) {
    // 检查是否已经初始化
    if (sync_ctx.sync_thread)
        return 0;
    
    sync_ctx.should_exit = false;
    sync_ctx.retry_count = 0;
    
    // 创建线程
    int ret = pthread_create(&sync_ctx.sync_thread, NULL, 
                            time_sync_thread_func, NULL);
    if (ret != 0) {
        fprintf(stderr, "Failed to create time sync thread: %d\n", ret);
        return -1;
    }
    
    // 设置线程为分离状态
    pthread_detach(sync_ctx.sync_thread);
    
    return 0;
}

time_t get_last_synced_time(void) {
    pthread_mutex_lock(&sync_ctx.mutex);
    time_t result = sync_ctx.synced_time;
    pthread_mutex_unlock(&sync_ctx.mutex);
    return result;
}

int is_time_synced(void) {
    pthread_mutex_lock(&sync_ctx.mutex);
    int result = (sync_ctx.status == SYNC_SUCCESS);
    pthread_mutex_unlock(&sync_ctx.mutex);
    return result;
}

const char* get_sync_status(void) {
    static const char* default_msg = "时间同步未启动";
    
    pthread_mutex_lock(&sync_ctx.mutex);
    const char* result = sync_ctx.status_msg[0] ? 
                        sync_ctx.status_msg : default_msg;
    pthread_mutex_unlock(&sync_ctx.mutex);
    
    return result;
}

sync_status_t get_sync_status_enum(void) {
    pthread_mutex_lock(&sync_ctx.mutex);
    sync_status_t result = sync_ctx.status;
    pthread_mutex_unlock(&sync_ctx.mutex);
    return result;
}

void cleanup_time_sync(void) {
    sync_ctx.should_exit = true;
    
    // 等待线程结束
    if (sync_ctx.sync_thread != 0) {
        void* retval;
        pthread_join(sync_ctx.sync_thread, &retval);
        sync_ctx.sync_thread = 0;
    }
    
    pthread_mutex_destroy(&sync_ctx.mutex);
}