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

#define AT_TIMEOUT_SEC        3     // AT 指令响应超时（秒）
#define AT_RETRY_COUNT        1     // AT 指令失败重试次数（串口直连，失败即透传模式）
#define BLE_READ_ERR_MAX      10    // 连续读错误上限，超过则退出接收线程等待重连
#define BLE_CONN_TIMEOUT_SEC  10    // 连接超时判定（秒，无数据则认为断开）
#define MAX_VIDEO_FILES       100   // 最大视频文件数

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
static int ble_serial_init(int fd, speed_t baud) {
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
    cfsetospeed(&new_uart, baud);
    cfsetispeed(&new_uart, baud);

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
// timeout_ms: 每字节超时时间（毫秒）
static int ble_serial_read_line(int fd, char *buf, int buf_size, int timeout_ms) {
    fd_set read_fds;
    struct timeval tv;
    int total = 0;

    while (total < buf_size - 1) {
        FD_ZERO(&read_fds);
        FD_SET(fd, &read_fds);

        tv.tv_sec  = timeout_ms / 1000;
        tv.tv_usec = (timeout_ms % 1000) * 1000;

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

    // 读取响应（最多读 3 行，每行 500ms 超时）
    char response[256];
    bool got_ok = false;
    bool got_echo = false;  // 检测到透传模式回显
    int attempts = 3;

    while (attempts-- > 0) {
        int n = ble_serial_read_line(g_ble_fd, response, sizeof(response), 500);
        if (n < 0) {
            printf("[BLE] AT read error\n");
            break;
        }
        if (n == 0) {
            printf("[BLE] AT read timeout (no data)\n");
            break;
        }

        // 调试：打印原始字节（hex）
        printf("[BLE] AT <- (raw hex):");
        for (int i = 0; i < n; i++) {
            printf(" %02X", (unsigned char)response[i]);
        }
        printf("\n");
        printf("[BLE] AT <- (text):   %s\n", response);

        if (strstr(response, AT_OK) != NULL) {
            got_ok = true;
            break;
        }
        if (strstr(response, AT_ERROR) != NULL) {
            break;
        }

        // 检测透传模式：回复中包含发送的命令本身（echo），
        // 说明模块已连接手机，AT 指令被转发而不是被处理
        if (strstr(response, cmd) != NULL) {
            got_echo = true;
            printf("[BLE] AT echo detected — module in transparent mode "
                   "(BLE connected), AT commands ignored\n");
            break;
        }
    }

    if (got_echo) return false;  // 透传模式，不可能收到 OK

    return got_ok;
}

// AT 配置序列：设置名称、配对码（JDY 系列模块）
// 注意：JDY 模块在 BLE 连接活跃时处于透传模式，AT 指令无效（会被转发到手机）
// 模块的 AT 设置（名称/PIN）保存在 Flash 中，一旦配置过就会持久保留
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
        printf("[BLE] AT test failed — module may be in transparent mode "
               "(BLE connected) or not responding\n");
        printf("[BLE] If previously configured, settings persist in flash "
               "and data reception will still work\n");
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

// 串口接收线程（JSON-only，不兼容纯文本指令）
//
// 逻辑极简：
//   1. 逐字节读取，追踪 JSON {} 嵌套深度
//   2. 遇到 { 且缓冲区有旧垃圾数据 → 丢弃旧数据
//   3. 遇到 } 且深度归零 → flush 完整 JSON → 推入队列
//   4. 完全没有 \r/\n 依赖
//
static void *ble_recv_thread_func(void *arg) {
    (void)arg;
    char *buf = (char *)malloc(BLE_RECV_BUF_SIZE);
    if (!buf) {
        printf("[BLE] Failed to allocate receive buffer\n");
        return NULL;
    }

    char line_buf[BLE_LINE_MAX_LEN];
    int  line_pos   = 0;
    int  json_depth = 0;   // {+1, }-1, ==0 表示 JSON 外

    printf("[BLE] Receive thread started (JSON-only mode)\n");

    int read_err_count = 0;
    char chunk[256];       // 块读取缓冲区（减少 syscall 开销）
    int  chunk_pos = 0;
    int  chunk_len = 0;

    while (g_ble_running) {
        // 块缓冲区用完 → 一次 read() 拿尽量多字节
        if (chunk_pos >= chunk_len) {
            chunk_len = read(g_ble_fd, chunk, sizeof(chunk));
            chunk_pos = 0;
            if (chunk_len <= 0) {
                if (chunk_len < 0 && errno == EINTR) continue;
                if (chunk_len < 0) {
                    // EBADF = fd 已被关闭（deinit），立即退出，不 sleep
                    if (errno == EBADF) break;
                    read_err_count++;
                    printf("[BLE] Read error (%d/%d): %s\n",
                           read_err_count, BLE_READ_ERR_MAX, strerror(errno));
                    if (read_err_count >= BLE_READ_ERR_MAX) {
                        printf("[BLE] Too many read errors, exiting\n");
                        break;
                    }
                    usleep(100000);
                }
                continue;
            }
            read_err_count = 0;
            g_last_data_time = time(NULL);
        }

        char ch = chunk[chunk_pos++];

        // ─── { 开始新的 JSON 对象 ───
        if (ch == '{') {
            if (json_depth == 0) {
                // 非 JSON 垃圾 → 丢弃
                if (line_pos > 0) {
                    printf("[BLE] Discarding %d bytes of garbage\n", line_pos);
                }
                line_pos = 0;
            } else {
                // 已在 JSON 内，检查是否合法嵌套
                // 唯一合法情况：{ 前是 :（如 "values":{"temp":25}）
                char prev = (line_pos > 0) ? line_buf[line_pos - 1] : 0;
                if (prev != ':') {
                    // 非法嵌套 → 前面有消息的 } 丢了 → 丢掉旧数据重新开始
                    printf("[BLE] Reset depth=%d, %d bytes (prev='%c')\n",
                           json_depth, line_pos,
                           (prev >= 0x20 && prev < 0x7F) ? prev : '?');
                    line_pos = 0;
                    json_depth = 0;
                }
            }
            json_depth++;
        }
        // ─── } 闭合一层 ───
        else if (ch == '}') {
            if (json_depth > 0) json_depth--;
        }

        // ─── 累积字符 ───
        if (line_pos < BLE_LINE_MAX_LEN - 1) {
            line_buf[line_pos++] = ch;
        } else {
            // 缓冲区满：丢弃并重置
            printf("[BLE] Buffer full (%d bytes), discarding\n", BLE_LINE_MAX_LEN);
            line_pos = 0;
            json_depth = 0;
            continue;
        }

        // ─── 非 JSON 垃圾保护：不在 JSON 内且缓冲区没有 { 开头 → 超阈值自动丢弃 ───
        if (json_depth == 0 && line_pos >= 128 && line_buf[0] != '{') {
            char dbg[256];
            int dbg_pos = 0;
            for (int i = 0; i < line_pos && i < 100 && dbg_pos < 240; i++) {
                unsigned char c = (unsigned char)line_buf[i];
                if (c >= 0x20 && c < 0x7F) {
                    dbg[dbg_pos++] = (char)c;
                } else {
                    dbg_pos += snprintf(dbg + dbg_pos, sizeof(dbg) - dbg_pos,
                                        "[%02X]", c);
                }
            }
            dbg[dbg_pos] = '\0';
            printf("[BLE] GARBAGE %d bytes: %s\n", line_pos, dbg);
            line_pos = 0;
        }

        // ─── JSON 深度归零 → 完整 JSON，flush（支持拼接拆分）───
        if (ch == '}' && json_depth == 0 && line_pos > 0) {
            line_buf[line_pos] = '\0';

            // 检查是否有多条 JSON 拼接（BLE 分包导致 }{ 连在一起）
            char *split = strstr(line_buf, "}{");
            if (split) {
                // 第一条 JSON: buf[0] ~ split[0]
                int first_len = split - line_buf + 1;  // 包含 }
                char saved = line_buf[first_len];
                line_buf[first_len] = '\0';
                if (line_buf[0] == '{') {
                    printf("[BLE] JSON(split): %s\n", line_buf);
                    ble_cmd_queue_push(line_buf);
                }
                line_buf[first_len] = saved;

                // 保留剩余数据到缓冲区头部
                int remaining = line_pos - first_len;
                if (remaining > 0 && remaining < BLE_LINE_MAX_LEN) {
                    memmove(line_buf, line_buf + first_len, remaining);
                    line_pos = remaining;
                    // 重新计算剩余数据的深度
                    json_depth = 0;
                    for (int i = 0; i < line_pos; i++) {
                        if (line_buf[i] == '{') json_depth++;
                        else if (line_buf[i] == '}') json_depth--;
                    }
                } else {
                    line_pos = 0;
                }
            } else {
                // 单条 JSON，直接 flush
                if (line_buf[0] == '{') {
                    printf("[BLE] JSON: %s\n", line_buf);
                    ble_cmd_queue_push(line_buf);
                } else {
                    printf("[BLE] Discarding non-JSON: %s\n", line_buf);
                }
                line_pos = 0;
            }
        }
    }

    free(buf);
    g_recv_thread_running = false;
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

// 分发 JSON 指令（仅支持 JSON，不再兼容纯文本）
static void ble_dispatch_command(const char *cmd) {
    if (!cmd || strlen(cmd) == 0) return;
    if (cmd[0] != '{') return;  // 非 JSON，忽略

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
        printf("[BLE] Status message received\n");
        break;
    default:
        printf("[BLE] Unknown JSON message type: %s\n", cmd);
        break;
    }
}

// LVGL 定时器回调——在主线程处理命令队列
static void ble_process_timer_cb(lv_timer_t *timer) {
    (void)timer;

    // 检测接收线程是否异常退出，尝试自动恢复
    if (g_initialized && !g_recv_thread_running && g_ble_fd >= 0) {
        printf("[BLE] Receive thread died, attempting auto-recovery...\n");
        safe_add_log("蓝牙: 接收线程异常，尝试恢复...\n");

        // 尝试重新打开串口（旧 fd 可能已损坏）
        close(g_ble_fd);
        g_ble_fd = open(BLE_SERIAL_DEVICE, O_RDWR | O_NOCTTY);
        if (g_ble_fd >= 0 && ble_serial_init(g_ble_fd, BLE_BAUD_RATE) == 0) {
            printf("[BLE] Serial re-opened for recovery\n");
            g_ble_running = true;
            if (pthread_create(&g_recv_thread, NULL,
                               ble_recv_thread_func, NULL) == 0) {
                pthread_detach(g_recv_thread);
                g_recv_thread_running = true;
                g_last_data_time = time(NULL);
                printf("[BLE] Receive thread restarted\n");
                safe_add_log("蓝牙: 接收线程已恢复\n");
            } else {
                printf("[BLE] Failed to recreate receive thread\n");
                close(g_ble_fd);
                g_ble_fd = -1;
                g_ble_running = false;
            }
        } else {
            printf("[BLE] Auto-recovery failed: cannot reopen serial\n");
            g_ble_fd = -1;
            g_ble_running = false;
        }
    }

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
    // 如果已经初始化，先完整清理再重新初始化（用于运行时重新启用或错误恢复）
    if (g_initialized) {
        printf("[BLE] Already initialized, performing reinit...\n");
        ble_controller_deinit();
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
    if (ble_serial_init(g_ble_fd, BLE_BAUD_RATE) < 0) {
        printf("[BLE] Serial init failed\n");
        close(g_ble_fd);
        g_ble_fd = -1;
        ble_cmd_queue_destroy();
        return false;
    }

    printf("[BLE] Serial port %s opened (baud=%d)\n", BLE_SERIAL_DEVICE, 9600);

    // 等待模块上电就绪（JDY 模块需要约 200-500ms 启动）
    usleep(500000);

    // 4. AT 指令配置蓝牙模块（仅尝试一次，串口直连，失败即透传模式）
    bool at_ok = ble_at_configure();
    if (at_ok) {
        // AT 基础配置成功，尝试设置更高的波特率
        // JDY 不同固件版本的指令格式不同，逐个尝试
        static const char *baud_cmds[] = {
            "AT+BAUD8",     // 索引 8 = 115200 (常见格式)
            "AT+BAUD=8",    // 带 = 的版本
            "AT+BAUD7",     // 索引 7 = 115200 (某些固件)
            "AT+BAUD=7",
        };
        bool baud_ok = false;
        for (int i = 0; i < 4; i++) {
            printf("[BLE] Trying baud cmd: %s\n", baud_cmds[i]);
            if (ble_at_send_command(baud_cmds[i])) {
                baud_ok = true;
                printf("[BLE] Baud rate set to 115200 with: %s\n", baud_cmds[i]);
                break;
            }
            usleep(200000);
        }

        if (baud_ok) {
            // 模块波特率已改为 115200，重新打开串口
            printf("[BLE] Switching to 115200 baud...\n");
            close(g_ble_fd);
            g_ble_fd = open(BLE_SERIAL_DEVICE, O_RDWR | O_NOCTTY);
            if (g_ble_fd >= 0 && ble_serial_init(g_ble_fd, B115200) == 0) {
                printf("[BLE] Serial port reopened at 115200 baud\n");
            } else {
                printf("[BLE] Failed to reopen at 115200, falling back\n");
                if (g_ble_fd >= 0) close(g_ble_fd);
                g_ble_fd = open(BLE_SERIAL_DEVICE, O_RDWR | O_NOCTTY);
                if (g_ble_fd < 0 || ble_serial_init(g_ble_fd, BLE_BAUD_RATE) < 0) {
                    ble_cmd_queue_destroy();
                    return false;
                }
            }
        } else {
            printf("[BLE] Baud rate change not supported by this firmware, "
                   "staying at 9600\n");
        }
    } else {
        printf("[BLE] AT configure failed — module in transparent mode "
               "(BLE connected), data reception still works\n");
        safe_add_log("蓝牙: AT 配置失败，但接收功能仍可用\n");

        // AT 失败可能是模块已经是 115200（之前配置过），尝试 115200
        printf("[BLE] AT failed, trying 115200 in case module was already configured...\n");
        close(g_ble_fd);
        g_ble_fd = open(BLE_SERIAL_DEVICE, O_RDWR | O_NOCTTY);
        if (g_ble_fd >= 0 && ble_serial_init(g_ble_fd, B115200) == 0) {
            printf("[BLE] Opened at 115200 (module previously configured)\n");
        } else {
            // 115200 不行，回退到 9600
            if (g_ble_fd >= 0) close(g_ble_fd);
            g_ble_fd = open(BLE_SERIAL_DEVICE, O_RDWR | O_NOCTTY);
            if (g_ble_fd >= 0 && ble_serial_init(g_ble_fd, BLE_BAUD_RATE) == 0) {
                printf("[BLE] Fallback to 9600 OK\n");
            } else {
                printf("[BLE] Cannot open serial at any baud rate\n");
                if (g_ble_fd >= 0) close(g_ble_fd);
                g_ble_fd = -1;
                ble_cmd_queue_destroy();
                return false;
            }
        }
    }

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
    pthread_detach(g_recv_thread);  // 线程自行退出，无需 join 阻塞 UI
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
    // 通知接收线程退出（已 detach，无需 join）
    g_ble_running = false;
    // 关闭串口 fd → read() 返回 EBADF → 线程检测到 g_ble_running=false → 自行退出
    if (g_ble_fd >= 0) {
        close(g_ble_fd);
        g_ble_fd = -1;
    }
    // 不调用 pthread_join，避免阻塞 UI 线程
    // g_recv_thread_running 由接收线程退出时自动设为 false

    ble_cmd_queue_destroy();
    g_initialized = false;

    printf("[BLE] Deinitialized\n");
}

bool ble_controller_is_connected(void) {
    if (!g_initialized) return false;

    time_t now = time(NULL);
    return (now - g_last_data_time) < BLE_CONN_TIMEOUT_SEC;
}
