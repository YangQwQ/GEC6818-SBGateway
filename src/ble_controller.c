// ble_controller.c - 蓝牙遥控器模块实现
//
// 架构：
//   1. ble_controller_init() → 打开串口 /dev/ttySAC2 → AT 配置蓝牙模块
//      → 创建后台接收线程 → 注册 LVGL 定时器
//   2. 接收线程循环：read() 阻塞读取 → 按 '\n' 分割行 → 解析指令
//      → 推入命令队列（mutex 保护）
//   3. LVGL 定时器 (100ms)：消费命令队列 → 调用 video_*() API + UI 更新
//
// 线程模型：
//   - 接收线程：仅做串口读取 + 队列写入，不触碰 LVGL
//   - 主线程 (LVGL 定时器)：消费队列、调用 video API、操作 UI 对象

#include "ble_controller.h"

#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/select.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <termios.h>
#include <unistd.h>

#include "lvgl/lvgl.h"
#include "ui_global.h"
#include "video_player.h"
#include "sensor_data_manager.h"
#include "serial_protocol.h"

/*********************************** 内部常量 ***********************************/

#define AT_TIMEOUT_SEC      3       // AT 指令响应超时（秒）
#define AT_RETRY_COUNT      2       // AT 指令失败重试次数
#define BLE_CONN_TIMEOUT_SEC 10     // 连接超时判定（秒，无数据则认为断开）
#define MAX_VIDEO_FILES     100     // 最大视频文件数

// AT 返回码
#define AT_OK               "OK"
#define AT_ERROR            "ERROR"

/*********************************** 命令队列 ***********************************/

typedef struct {
    char cmds[BLE_CMD_QUEUE_SIZE][BLE_CMD_MAX_LEN];
    int  head;      // 写入位置
    int  tail;      // 读取位置
    int  count;     // 当前队列元素数
    pthread_mutex_t mutex;
} ble_cmd_queue_t;

static ble_cmd_queue_t g_cmd_queue;

// 队列初始化
static void ble_cmd_queue_init(void) {
    memset(&g_cmd_queue, 0, sizeof(g_cmd_queue));
    pthread_mutex_init(&g_cmd_queue.mutex, NULL);
}

// 队列销毁
static void ble_cmd_queue_destroy(void) {
    pthread_mutex_destroy(&g_cmd_queue.mutex);
}

// 推入命令（接收线程调用）
static bool ble_cmd_queue_push(const char *cmd) {
    if (!cmd || strlen(cmd) == 0) return false;

    pthread_mutex_lock(&g_cmd_queue.mutex);

    if (g_cmd_queue.count >= BLE_CMD_QUEUE_SIZE) {
        // 队列满，丢弃最旧的一条
        g_cmd_queue.tail = (g_cmd_queue.tail + 1) % BLE_CMD_QUEUE_SIZE;
        g_cmd_queue.count--;
    }

    strncpy(g_cmd_queue.cmds[g_cmd_queue.head], cmd, BLE_CMD_MAX_LEN - 1);
    g_cmd_queue.cmds[g_cmd_queue.head][BLE_CMD_MAX_LEN - 1] = '\0';
    g_cmd_queue.head = (g_cmd_queue.head + 1) % BLE_CMD_QUEUE_SIZE;
    g_cmd_queue.count++;

    pthread_mutex_unlock(&g_cmd_queue.mutex);
    return true;
}

// 弹出命令（主线程调用），返回 true 表示有命令
static bool ble_cmd_queue_pop(char *cmd_out) {
    pthread_mutex_lock(&g_cmd_queue.mutex);

    if (g_cmd_queue.count == 0) {
        pthread_mutex_unlock(&g_cmd_queue.mutex);
        return false;
    }

    strncpy(cmd_out, g_cmd_queue.cmds[g_cmd_queue.tail], BLE_CMD_MAX_LEN - 1);
    cmd_out[BLE_CMD_MAX_LEN - 1] = '\0';
    g_cmd_queue.tail = (g_cmd_queue.tail + 1) % BLE_CMD_QUEUE_SIZE;
    g_cmd_queue.count--;

    pthread_mutex_unlock(&g_cmd_queue.mutex);
    return true;
}

/*********************************** 内部状态 ***********************************/

static int  g_ble_fd        = -1;       // 串口文件描述符
static bool g_ble_running   = false;    // 是否正在运行
static bool g_initialized   = false;    // 是否已初始化

// 接收线程
static pthread_t    g_recv_thread;
static bool         g_recv_thread_running = false;

// LVGL 定时器
static lv_timer_t  *g_process_timer = NULL;

// 连接状态
static time_t       g_last_data_time = 0;  // 最后一次收到数据的时间

/*********************************** 前向声明 ***********************************/

// ui_events.c 中暴露的视频 UI 状态函数
extern bool ui_video_is_playing(void);
extern void ui_video_set_current_file(const char *path);
extern void ui_video_set_playing(bool playing);
extern void ui_video_update_speed_label_ui(void);
extern bool ui_video_navigate(int direction);
extern void ui_video_timers_start(void);

/*********************************** 串口操作 ***********************************/

// 串口初始化：配置波特率、数据位、停止位、校验位、原始模式
static int ble_serial_init(int fd) {
    struct termios new_uart;

    bzero(&new_uart, sizeof(struct termios));

    // 获取当前属性
    if (tcgetattr(fd, &new_uart) < 0) {
        printf("[BLE] tcgetattr failed: %s\n", strerror(errno));
        return -1;
    }

    // 原始模式
    cfmakeraw(&new_uart);

    // 激活本地连接 + 接收使能
    new_uart.c_cflag |= CLOCAL | CREAD;

    // 设置波特率
    cfsetospeed(&new_uart, BLE_BAUD_RATE);
    cfsetispeed(&new_uart, BLE_BAUD_RATE);

    // 8 数据位
    new_uart.c_cflag &= ~CSIZE;
    new_uart.c_cflag |= CS8;

    // 无校验
    new_uart.c_cflag &= ~PARENB;

    // 1 停止位
    new_uart.c_cflag &= ~CSTOPB;

    // 读取阻塞参数：VMIN=1, VTIME=0（至少 1 字节才返回，无超时）
    new_uart.c_cc[VTIME] = 0;
    new_uart.c_cc[VMIN]  = 1;

    // 关闭行模式、回显、信号处理
    new_uart.c_lflag &= ~(ICANON | ECHO | ECHOE | ISIG);

    // 清空缓冲区
    tcflush(fd, TCIOFLUSH);

    // 应用配置
    if (tcsetattr(fd, TCSANOW, &new_uart) < 0) {
        printf("[BLE] tcsetattr failed: %s\n", strerror(errno));
        return -1;
    }

    return 0;
}

// 带超时的串口读取（读取直到收到完整行或超时）
// 返回读取到的字节数，超时返回 0，出错返回 -1
static int ble_serial_read_line(int fd, char *buf, int buf_size, int timeout_sec) {
    fd_set read_fds;
    struct timeval tv;
    int total = 0;

    while (total < buf_size - 1) {
        FD_ZERO(&read_fds);
        FD_SET(fd, &read_fds);

        tv.tv_sec  = timeout_sec;
        tv.tv_usec = 0;

        int ret = select(fd + 1, &read_fds, NULL, NULL, &tv);
        if (ret < 0) {
            if (errno == EINTR) continue;
            return -1;
        }
        if (ret == 0) {
            // 超时
            break;
        }

        int n = read(fd, buf + total, 1);
        if (n <= 0) {
            if (n < 0 && errno == EINTR) continue;
            break;
        }
        total++;

        // 检测到换行符则停止（\n 或 \r\n）
        if (buf[total - 1] == '\n') break;
    }

    buf[total] = '\0';

    // 去掉末尾的 \r 和 \n
    while (total > 0 && (buf[total - 1] == '\r' || buf[total - 1] == '\n')) {
        buf[--total] = '\0';
    }

    return total;
}

/*********************************** AT 指令 ***********************************/

// 发送 AT 指令并等待响应
// 返回 true 表示收到 OK 响应
static bool ble_at_send_command(const char *cmd) {
    if (g_ble_fd < 0) return false;

    // 先清空接收缓冲区中的残留数据
    tcflush(g_ble_fd, TCIFLUSH);

    // 发送指令（带 \r\n 结尾）
    char full_cmd[128];
    int len = snprintf(full_cmd, sizeof(full_cmd), "%s\r\n", cmd);
    int written = write(g_ble_fd, full_cmd, len);
    if (written != len) {
        printf("[BLE] AT send failed: %s (wrote %d/%d)\n", strerror(errno), written, len);
        return false;
    }

    printf("[BLE] AT -> %s\n", cmd);

    // 读取响应（可能会收到多行，以 OK/ERROR 为准）
    char response[256];
    bool got_ok = false;
    int attempts = 10;  // 最多读 10 行

    while (attempts-- > 0) {
        int n = ble_serial_read_line(g_ble_fd, response, sizeof(response), 1);  // 每行 1s 超时
        if (n <= 0) break;

        printf("[BLE] AT <- %s\n", response);

        if (strstr(response, AT_OK) != NULL) {
            got_ok = true;
            break;
        }
        if (strstr(response, AT_ERROR) != NULL) {
            break;  // 收到 ERROR，失败
        }
    }

    return got_ok;
}

// AT 配置序列：设置名称、配对码（JDY 系列模块）
static bool ble_at_configure(void) {
    printf("[BLE] Starting AT configuration (JDY module)...\n");
    bool ok = false;

    // 1. 基本连接测试
    for (int retry = 0; retry < AT_RETRY_COUNT; retry++) {
        printf("[BLE] AT test (attempt %d)...\n", retry + 1);
        if (ble_at_send_command("AT")) {
            ok = true;
            break;
        }
        usleep(100000);
    }
    if (!ok) {
        printf("[BLE] AT test failed, Bluetooth control may not work\n");
        return false;
    }

    // 2. 查询模块版本
    ble_at_send_command("AT+VERSION");

    // 3. 设置蓝牙名称 (JDY: AT+NAME=xxx)
    ok = false;
    for (int retry = 0; retry < AT_RETRY_COUNT; retry++) {
        char cmd[64];
        snprintf(cmd, sizeof(cmd), "AT+NAME=%s", BLE_DEVICE_NAME);
        printf("[BLE] Setting name: %s (attempt %d)...\n", BLE_DEVICE_NAME, retry + 1);
        if (ble_at_send_command(cmd)) {
            ok = true;
            break;
        }
        usleep(100000);
    }
    if (!ok) printf("[BLE] Set name failed, continuing...\n");

    // 4. 设置配对码 (JDY: AT+PINC=xxxx)
    ok = false;
    for (int retry = 0; retry < AT_RETRY_COUNT; retry++) {
        char cmd[64];
        snprintf(cmd, sizeof(cmd), "AT+PINC=%s", BLE_PIN_CODE);
        printf("[BLE] Setting PIN: %s (attempt %d)...\n", BLE_PIN_CODE, retry + 1);
        if (ble_at_send_command(cmd)) {
            ok = true;
            break;
        }
        usleep(100000);
    }
    if (!ok) printf("[BLE] Set PIN failed, continuing...\n");

    printf("[BLE] AT configuration complete\n");
    return true;
}

/*********************************** 接收线程 ***********************************/

// 解析并清洗接收到的行（去除首尾空白、\r 等）
static void ble_clean_line(char *line) {
    // 去除尾部的 \r, \n, 空格
    int len = strlen(line);
    while (len > 0 && (line[len - 1] == '\r' || line[len - 1] == '\n' ||
                       line[len - 1] == ' '  || line[len - 1] == '\t')) {
        line[--len] = '\0';
    }
    // 去除头部的空格
    char *start = line;
    while (*start == ' ' || *start == '\t') start++;
    if (start != line) {
        memmove(line, start, strlen(start) + 1);
    }
}

// 判断一行是否为有效指令
static bool ble_is_valid_command(const char *line) {
    if (strlen(line) == 0) return false;
    // 过滤 AT 响应（OK/ERROR/模块自发消息）
    if (strncmp(line, "OK", 2) == 0 && strlen(line) <= 3) return false;
    if (strncmp(line, "ERROR", 5) == 0) return false;
    if (strncmp(line, "+", 1) == 0) return false;  // 模块状态消息如 +CONNECTED
    return true;
}

// 串口接收线程
static void *ble_recv_thread_func(void *arg) {
    (void)arg;
    char *buf = (char *)malloc(BLE_RECV_BUF_SIZE);
    if (!buf) {
        printf("[BLE] Failed to allocate receive buffer\n");
        return NULL;
    }

    // 行缓冲区：用于处理分包到达的数据
    char line_buf[BLE_LINE_MAX_LEN];
    int  line_pos = 0;

    printf("[BLE] Receive thread started\n");

    while (g_ble_running) {
        // 阻塞读取单字节（VMIN=1, 无超时）
        char ch;
        int n = read(g_ble_fd, &ch, 1);
        if (n <= 0) {
            if (n < 0 && errno == EINTR) continue;
            if (n < 0) {
                printf("[BLE] Read error: %s\n", strerror(errno));
                usleep(100000);  // 出错后稍等
            }
            continue;
        }

        // 更新最后接收时间
        g_last_data_time = time(NULL);

        // 按行处理
        if (ch == '\n') {
            line_buf[line_pos] = '\0';
            ble_clean_line(line_buf);

            if (ble_is_valid_command(line_buf)) {
                printf("[BLE] CMD: %s\n", line_buf);
                ble_cmd_queue_push(line_buf);
            }

            line_pos = 0;
        } else if (ch == '\r') {
            // 忽略 \r（与 \n 一起或单独的 \r 都当作行分隔符）
            if (line_pos > 0) {
                line_buf[line_pos] = '\0';
                ble_clean_line(line_buf);

                if (ble_is_valid_command(line_buf)) {
                    printf("[BLE] CMD: %s\n", line_buf);
                    ble_cmd_queue_push(line_buf);
                }
                line_pos = 0;
            }
        } else {
            // 普通字符，累积到行缓冲
            if (line_pos < BLE_LINE_MAX_LEN - 1) {
                line_buf[line_pos++] = ch;
            } else {
                // 行太长，丢弃
                printf("[BLE] Line too long, discarding\n");
                line_pos = 0;
            }
        }
    }

    free(buf);
    printf("[BLE] Receive thread stopped\n");
    return NULL;
}

/*********************************** 命令处理（主线程） ***********************************/

// 处理 PLAY 指令：播放/暂停切换
static void ble_cmd_play(void) {
    video_playback_state_t state = video_get_state();
    bool playing = ui_video_is_playing();

    if (!playing) {
        // 当前暂停/停止 → 播放
        if (state == VIDEO_STATE_STOPPED) {
            // 需要重新打开文件
            safe_add_log("BLE: 重新播放\n");
            // 不能直接重新打开，需要知道当前文件
            // 如果播放器已停止，播放按钮会处理重新打开
        }
        video_set_speed(1.0f);
        ui_video_update_speed_label_ui();
        if (video_play()) {
            ui_video_set_playing(true);
            ui_video_timers_start();
            safe_add_log("BLE: 播放\n");
        }
    } else {
        // 当前播放中 → 暂停
        if (video_pause()) {
            ui_video_set_playing(false);
            safe_add_log("BLE: 暂停\n");
        }
    }
}

// 处理 PAUSE 指令
static void ble_cmd_pause(void) {
    if (video_pause()) {
        ui_video_set_playing(false);
        safe_add_log("BLE: 暂停\n");
    }
}

// 处理 STOP 指令
static void ble_cmd_stop(void) {
    if (video_stop()) {
        ui_video_set_playing(false);
        safe_add_log("BLE: 停止\n");
    }
}

// 处理 NEXT 指令：下一个视频
static void ble_cmd_next(void) {
    if (ui_video_navigate(1)) {
        // ui_video_navigate 内部处理了日志和状态更新
    } else {
        safe_add_log("BLE: 无法切换到下一个视频\n");
    }
}

// 处理 PREV 指令：上一个视频
static void ble_cmd_prev(void) {
    if (ui_video_navigate(-1)) {
        // ui_video_navigate 内部处理了日志和状态更新
    } else {
        safe_add_log("BLE: 无法切换到上一个视频\n");
    }
}

// 速度档位（与 ui_events.c 一致）
static const float SPEED_STEPS[] = { -1.0f, 0.5f, 1.0f, 2.0f, 4.0f };
static const int   SPEED_STEP_COUNT = sizeof(SPEED_STEPS) / sizeof(SPEED_STEPS[0]);

// 根据当前速度找到步进索引
static int speed_to_index(float speed) {
    int best = 2;  // 默认 1x
    float best_diff = 999;
    for (int i = 0; i < SPEED_STEP_COUNT; i++) {
        float diff = speed - SPEED_STEPS[i];
        if (diff < 0) diff = -diff;
        if (diff < best_diff) { best_diff = diff; best = i; }
    }
    return best;
}

// 处理 FORWARD 指令：升速一档
static void ble_cmd_forward(void) {
    float cur = video_get_speed();
    int idx = speed_to_index(cur);
    int new_idx = idx + 1;
    if (new_idx >= SPEED_STEP_COUNT) new_idx = SPEED_STEP_COUNT - 1;

    float new_speed = SPEED_STEPS[new_idx];
    video_set_speed(new_speed);
    ui_video_update_speed_label_ui();

    // 如果暂停中，自动开始播放
    if (!ui_video_is_playing() && new_speed != 0) {
        if (video_get_state() == VIDEO_STATE_STOPPED) {
            video_play();  // 尝试播放
        } else {
            video_play();
        }
        ui_video_set_playing(true);
        ui_video_timers_start();
    }

    safe_add_log("BLE: 速度 %.1fx\n", new_speed);
}

// 处理 BACKWARD 指令：降速/倒放一档
static void ble_cmd_backward(void) {
    float cur = video_get_speed();
    int idx = speed_to_index(cur);
    int new_idx = idx - 1;
    if (new_idx < 0) new_idx = 0;

    float new_speed = SPEED_STEPS[new_idx];
    video_set_speed(new_speed);
    ui_video_update_speed_label_ui();

    // 如果暂停中，自动开始播放
    if (!ui_video_is_playing() && new_speed != 0) {
        if (video_get_state() == VIDEO_STATE_STOPPED) {
            video_play();
        } else {
            video_play();
        }
        ui_video_set_playing(true);
        ui_video_timers_start();
    }

    safe_add_log("BLE: 速度 %.1fx\n", new_speed);
}

// 处理 SEEK_FWD 指令：快进 5 秒
static void ble_cmd_seek_fwd(void) {
    if (video_seek_relative(5.0f)) {
        float pos = video_get_position();
        safe_add_log("BLE: 快进 → %.1fs\n", pos);
    }
}

// 处理 SEEK_BACK 指令：快退 5 秒
static void ble_cmd_seek_back(void) {
    if (video_seek_relative(-5.0f)) {
        float pos = video_get_position();
        safe_add_log("BLE: 快退 → %.1fs\n", pos);
    }
}

// 处理 VOL_UP 指令：音量 +10
static void ble_cmd_vol_up(void) {
    int vol = video_get_volume();
    vol = (vol + 10 > 100) ? 100 : vol + 10;
    video_set_volume(vol);
    safe_add_log("BLE: 音量 %d\n", vol);
}

// 处理 VOL_DOWN 指令：音量 -10
static void ble_cmd_vol_down(void) {
    int vol = video_get_volume();
    vol = (vol - 10 < 0) ? 0 : vol - 10;
    video_set_volume(vol);
    safe_add_log("BLE: 音量 %d\n", vol);
}

// 处理 VOL <num> 指令：设置音量到指定值
static void ble_cmd_vol_set(const char *cmd) {
    // 解析 "VOL 80" 格式
    const char *num_str = cmd + 3;  // 跳过 "VOL"
    while (*num_str == ' ') num_str++;
    int vol = atoi(num_str);
    if (vol < 0) vol = 0;
    if (vol > 100) vol = 100;
    video_set_volume(vol);
    safe_add_log("BLE: 音量 %d\n", vol);
}

// 分发 JSON 格式的 ctrl 指令
static void ble_dispatch_json_ctrl(const sp_ctrl_msg_t *ctrl) {
    if (strcmp(ctrl->target, "video") == 0) {
        // 视频控制指令
        if (strcmp(ctrl->cmd, "play") == 0) {
            ble_cmd_play();
        } else if (strcmp(ctrl->cmd, "pause") == 0) {
            ble_cmd_pause();
        } else if (strcmp(ctrl->cmd, "stop") == 0) {
            ble_cmd_stop();
        } else if (strcmp(ctrl->cmd, "next") == 0) {
            ble_cmd_next();
        } else if (strcmp(ctrl->cmd, "prev") == 0) {
            ble_cmd_prev();
        } else if (strcmp(ctrl->cmd, "forward") == 0) {
            ble_cmd_forward();
        } else if (strcmp(ctrl->cmd, "backward") == 0) {
            ble_cmd_backward();
        } else if (strcmp(ctrl->cmd, "seek_fwd") == 0) {
            ble_cmd_seek_fwd();
        } else if (strcmp(ctrl->cmd, "seek_back") == 0) {
            ble_cmd_seek_back();
        } else if (strcmp(ctrl->cmd, "vol_up") == 0) {
            ble_cmd_vol_up();
        } else if (strcmp(ctrl->cmd, "vol_down") == 0) {
            ble_cmd_vol_down();
        } else if (strcmp(ctrl->cmd, "vol") == 0) {
            int v = ctrl->value;
            if (v < 0) v = 0;
            if (v > 100) v = 100;
            video_set_volume(v);
            safe_add_log("BLE: 音量 %d\n", v);
        } else if (strcmp(ctrl->cmd, "seek") == 0) {
            float sec = (float)ctrl->value;
            if (video_seek_relative(sec)) {
                safe_add_log("BLE: 跳转 %.0fs\n", sec);
            }
        } else {
            printf("[BLE] Unknown JSON video cmd: %s\n", ctrl->cmd);
            safe_add_log("BLE: 未知视频指令 '%s'\n", ctrl->cmd);
        }
    } else if (strcmp(ctrl->target, "switch") == 0) {
        // 开关控制（预留，由 RPC 模块处理）
        printf("[BLE] Switch ctrl: id=%d state=%d\n", ctrl->id, ctrl->state);
        safe_add_log("BLE: 开关 %d → %s\n", ctrl->id, ctrl->state ? "开" : "关");
    } else {
        printf("[BLE] Unknown JSON target: %s\n", ctrl->target);
        safe_add_log("BLE: 未知目标 '%s'\n", ctrl->target);
    }
}

// 处理 JSON 格式的传感器数据
static void ble_handle_json_sensor_data(const char *json_str) {
    sp_sensor_data_t data;
    if (sp_parse_sensor_data(json_str, &data)) {
        if (data.ts == 0) data.ts = time(NULL);

        // 写入各传感器数据
        for (int i = 0; i < data.value_count; i++) {
            update_sensor_data(data.values[i].type,
                               data.values[i].value, 0, 0, false);
        }

        // 刷新面板和图表
        safe_refresh_panels();
        safe_update_charts();

        safe_add_log("串口: 收到 %d 个传感器数据\n", data.value_count);
    }
}

// 分发指令到对应的处理函数（支持 JSON 和纯文本）
static void ble_dispatch_command(const char *cmd) {
    if (!cmd || strlen(cmd) == 0) return;

    // ─── 尝试 JSON 解析 ───
    if (sp_is_json(cmd)) {
        sp_msg_type_t msg_type = sp_parse_type(cmd);

        switch (msg_type) {
        case SP_MSG_CTRL: {
            sp_ctrl_msg_t ctrl;
            if (sp_parse_ctrl(cmd, &ctrl)) {
                ble_dispatch_json_ctrl(&ctrl);
            } else {
                printf("[BLE] Failed to parse JSON ctrl: %s\n", cmd);
            }
            break;
        }
        case SP_MSG_DATA:
            ble_handle_json_sensor_data(cmd);
            break;
        case SP_MSG_STATUS:
            // 心跳消息，更新 last_data_time 即可（已在接收线程中更新）
            printf("[BLE] Status message received\n");
            break;
        default:
            printf("[BLE] Unknown JSON message type: %s\n", cmd);
            break;
        }
        return;
    }

    // ─── 纯文本指令（兼容旧格式） ───
    if (strcmp(cmd, "PLAY") == 0) {
        ble_cmd_play();
    } else if (strcmp(cmd, "PAUSE") == 0) {
        ble_cmd_pause();
    } else if (strcmp(cmd, "STOP") == 0) {
        ble_cmd_stop();
    } else if (strcmp(cmd, "NEXT") == 0) {
        ble_cmd_next();
    } else if (strcmp(cmd, "PREV") == 0) {
        ble_cmd_prev();
    } else if (strcmp(cmd, "FORWARD") == 0) {
        ble_cmd_forward();
    } else if (strcmp(cmd, "BACKWARD") == 0) {
        ble_cmd_backward();
    } else if (strcmp(cmd, "SEEK_FWD") == 0) {
        ble_cmd_seek_fwd();
    } else if (strcmp(cmd, "SEEK_BACK") == 0) {
        ble_cmd_seek_back();
    } else if (strcmp(cmd, "VOL_UP") == 0) {
        ble_cmd_vol_up();
    } else if (strcmp(cmd, "VOL_DOWN") == 0) {
        ble_cmd_vol_down();
    } else if (strncmp(cmd, "VOL ", 4) == 0 || strncmp(cmd, "VOL\t", 4) == 0) {
        ble_cmd_vol_set(cmd);
    } else {
        // 未知指令
        printf("[BLE] Unknown command: %s\n", cmd);
        safe_add_log("BLE: 未知指令 '%s'\n", cmd);
    }
}

// LVGL 定时器回调——在主线程处理命令队列
static void ble_process_timer_cb(lv_timer_t *timer) {
    (void)timer;

    char cmd[BLE_CMD_MAX_LEN];
    bool had_command = false;

    while (ble_cmd_queue_pop(cmd)) {
        ble_dispatch_command(cmd);
        had_command = true;
    }

    // 批量处理完毕后刷新一次 UI（避免频繁刷新）
    if (had_command) {
        lv_refr_now(NULL);
    }
}

/*********************************** 公开 API ***********************************/

bool ble_controller_init(void) {
    if (g_initialized) {
        printf("[BLE] Already initialized\n");
        return true;
    }

    printf("[BLE] Initializing Bluetooth controller...\n");

    // 1. 初始化命令队列
    ble_cmd_queue_init();

    // 2. 打开串口设备
    g_ble_fd = open(BLE_SERIAL_DEVICE, O_RDWR | O_NOCTTY);
    if (g_ble_fd < 0) {
        printf("[BLE] Failed to open %s: %s\n", BLE_SERIAL_DEVICE, strerror(errno));
        printf("[BLE] Bluetooth control disabled (device not available)\n");
        ble_cmd_queue_destroy();
        return false;  // 不影响主程序运行
    }

    // 3. 配置串口
    if (ble_serial_init(g_ble_fd) < 0) {
        printf("[BLE] Serial init failed\n");
        close(g_ble_fd);
        g_ble_fd = -1;
        ble_cmd_queue_destroy();
        return false;
    }

    printf("[BLE] Serial port %s opened (baud=%d)\n", BLE_SERIAL_DEVICE, 9600);

    // 4. AT 指令配置蓝牙模块
    ble_at_configure();

    // 5. 启动后台接收线程
    g_ble_running = true;
    if (pthread_create(&g_recv_thread, NULL, ble_recv_thread_func, NULL) != 0) {
        printf("[BLE] Failed to create receive thread\n");
        g_ble_running = false;
        close(g_ble_fd);
        g_ble_fd = -1;
        ble_cmd_queue_destroy();
        return false;
    }
    g_recv_thread_running = true;

    // 6. 注册 LVGL 命令处理定时器（100ms，主线程执行）
    g_process_timer = lv_timer_create(ble_process_timer_cb, 100, NULL);
    if (!g_process_timer) {
        printf("[BLE] Failed to create LVGL timer\n");
    }

    g_last_data_time = time(NULL);
    g_initialized = true;

    printf("[BLE] Bluetooth controller initialized\n");
    safe_add_log("蓝牙遥控器已启动 (名称: %s)\n", BLE_DEVICE_NAME);

    return true;
}

void ble_controller_deinit(void) {
    if (!g_initialized) return;

    printf("[BLE] Deinitializing...\n");

    // 停止 LVGL 定时器
    if (g_process_timer) {
        lv_timer_del(g_process_timer);
        g_process_timer = NULL;
    }

    // 停止接收线程
    g_ble_running = false;
    if (g_recv_thread_running) {
        // 等待线程退出
        pthread_join(g_recv_thread, NULL);
        g_recv_thread_running = false;
    }

    // 关闭串口
    if (g_ble_fd >= 0) {
        close(g_ble_fd);
        g_ble_fd = -1;
    }

    ble_cmd_queue_destroy();
    g_initialized = false;

    printf("[BLE] Deinitialized\n");
}

bool ble_controller_is_connected(void) {
    if (!g_initialized) return false;

    time_t now = time(NULL);
    return (now - g_last_data_time) < BLE_CONN_TIMEOUT_SEC;
}
