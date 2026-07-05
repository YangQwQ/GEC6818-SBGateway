// uart_controller.c - UART 串口传感器数据接收模块
//
// 架构：
//   1. uart_controller_init() → 扫描 /dev/ttyUSB0~7 → 打开第一个可用的
//      → 配置 115200 8N1 → 创建接收线程 + uevent 监听线程 → 注册 LVGL 定时器
//   2. 接收线程：read() 阻塞读取 → JSON 深度追踪分割 → 推入命令队列
//   3. uevent 监听线程：阻塞在 netlink socket 上接收内核热插拔事件
//      → 检测 ttyUSB 设备的 add/remove → 通知 LVGL 定时器处理
//   4. LVGL 定时器 (100ms)：消费命令队列 + 处理热插拔事件
//      → USB 插入 → 自动扫描连接 / USB 拔出 → 自动断开通知
//
// 线程模型：
//   - 接收线程：仅做串口读取 + 队列写入，不触碰 LVGL
//   - uevent 线程：仅监听内核事件 + 设置标志位，不触碰 LVGL
//   - 主线程 (LVGL 定时器)：消费队列、处理热插拔、更新 UI

#include "uart_controller.h"

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/socket.h>
#include <linux/netlink.h>
#include <termios.h>
#include <unistd.h>

#include "lvgl/lvgl.h"
#include "ui_global.h"
#include "sensor_data_manager.h"
#include "serial_protocol.h"

/*********************************** 内部常量 ***********************************/

#define UART_DEV_SCAN_MIN      0       // 扫描 /dev/ttyUSB0 起始索引
#define UART_DEV_SCAN_MAX      7       // 扫描 /dev/ttyUSB7 结束索引
#define UART_BAUD_RATE         B115200
#define UART_CMD_MAX_LEN       512
#define UART_CMD_QUEUE_SIZE    16
#define UART_LINE_MAX_LEN      512
#define UART_READ_ERR_MAX      10
#define UART_CONN_TIMEOUT_SEC  10
#define UART_UEVENT_BUF_SIZE   4096    // netlink uevent 消息缓冲区

/*********************************** 命令队列 ***********************************/

typedef struct {
    char cmds[UART_CMD_QUEUE_SIZE][UART_CMD_MAX_LEN];
    int  head;
    int  tail;
    int  count;
    pthread_mutex_t mutex;
} uart_cmd_queue_t;

static uart_cmd_queue_t g_cmd_queue;

static void uart_cmd_queue_init(void) {
    memset(&g_cmd_queue, 0, sizeof(g_cmd_queue));
    pthread_mutex_init(&g_cmd_queue.mutex, NULL);
}

static void uart_cmd_queue_destroy(void) {
    pthread_mutex_destroy(&g_cmd_queue.mutex);
}

static bool uart_cmd_queue_push(const char *cmd) {
    if (!cmd || strlen(cmd) == 0) return false;
    pthread_mutex_lock(&g_cmd_queue.mutex);
    if (g_cmd_queue.count >= UART_CMD_QUEUE_SIZE) {
        g_cmd_queue.tail = (g_cmd_queue.tail + 1) % UART_CMD_QUEUE_SIZE;
        g_cmd_queue.count--;
    }
    strncpy(g_cmd_queue.cmds[g_cmd_queue.head], cmd, UART_CMD_MAX_LEN - 1);
    g_cmd_queue.cmds[g_cmd_queue.head][UART_CMD_MAX_LEN - 1] = '\0';
    g_cmd_queue.head = (g_cmd_queue.head + 1) % UART_CMD_QUEUE_SIZE;
    g_cmd_queue.count++;
    pthread_mutex_unlock(&g_cmd_queue.mutex);
    return true;
}

static bool uart_cmd_queue_pop(char *cmd_out) {
    pthread_mutex_lock(&g_cmd_queue.mutex);
    if (g_cmd_queue.count == 0) {
        pthread_mutex_unlock(&g_cmd_queue.mutex);
        return false;
    }
    strncpy(cmd_out, g_cmd_queue.cmds[g_cmd_queue.tail], UART_CMD_MAX_LEN - 1);
    cmd_out[UART_CMD_MAX_LEN - 1] = '\0';
    g_cmd_queue.tail = (g_cmd_queue.tail + 1) % UART_CMD_QUEUE_SIZE;
    g_cmd_queue.count--;
    pthread_mutex_unlock(&g_cmd_queue.mutex);
    return true;
}

/*********************************** 内部状态 ***********************************/

static int  g_uart_fd       = -1;
static bool g_running       = false;    // 接收线程运行标志
static bool g_uevent_running = false;   // uevent 监听线程运行标志
static bool g_initialized   = false;

static char g_active_device[32] = "";

// 接收线程
static pthread_t    g_recv_thread;
static bool         g_recv_thread_running = false;

// uevent 监听线程
static pthread_t    g_uevent_thread;
static bool         g_uevent_thread_running = false;
static int          g_uevent_fd = -1;

// LVGL 定时器
static lv_timer_t  *g_process_timer = NULL;

// 连接状态
static time_t       g_last_data_time = 0;

// 热插拔事件标志（uevent 线程写，LVGL 定时器读+清）
// 用 mutex 保护，但实际上简单 bool 的读写冲突不会造成严重问题
// 用 volatile 确保可见性
static volatile bool g_uevent_device_added   = false;
static volatile bool g_uevent_device_removed = false;

// 是否需要尝试连接（初始化时没设备，等 uevent 通知后再尝试）
static volatile bool g_pending_connect = false;

/*********************************** 串口操作 ***********************************/

static int uart_serial_init(int fd) {
    struct termios new_uart;
    bzero(&new_uart, sizeof(struct termios));

    if (tcgetattr(fd, &new_uart) < 0) {
        printf("[UART] tcgetattr failed: %s\n", strerror(errno));
        return -1;
    }

    cfmakeraw(&new_uart);
    new_uart.c_cflag |= CLOCAL | CREAD;
    cfsetospeed(&new_uart, UART_BAUD_RATE);
    cfsetispeed(&new_uart, UART_BAUD_RATE);
    new_uart.c_cflag &= ~CSIZE;
    new_uart.c_cflag |= CS8;
    new_uart.c_cflag &= ~PARENB;
    new_uart.c_cflag &= ~CSTOPB;
    new_uart.c_cc[VTIME] = 0;
    new_uart.c_cc[VMIN]  = 1;
    new_uart.c_lflag &= ~(ICANON | ECHO | ECHOE | ISIG);
    tcflush(fd, TCIOFLUSH);

    if (tcsetattr(fd, TCSANOW, &new_uart) < 0) {
        printf("[UART] tcsetattr failed: %s\n", strerror(errno));
        return -1;
    }
    return 0;
}

static int uart_scan_and_open(void) {
    // 1. 优先尝试上次成功的设备
    if (g_active_device[0] != '\0') {
        int fd = open(g_active_device, O_RDWR | O_NOCTTY);
        if (fd >= 0) {
            if (uart_serial_init(fd) == 0) {
                printf("[UART] Reconnected to %s\n", g_active_device);
                return fd;
            }
            close(fd);
        }
    }

    // 2. 按序号扫描 ttyUSB0 ~ ttyUSB7
    for (int i = UART_DEV_SCAN_MIN; i <= UART_DEV_SCAN_MAX; i++) {
        char dev[32];
        snprintf(dev, sizeof(dev), "/dev/ttyUSB%d", i);
        if (strcmp(dev, g_active_device) == 0) continue;

        int fd = open(dev, O_RDWR | O_NOCTTY);
        if (fd >= 0) {
            if (uart_serial_init(fd) == 0) {
                strncpy(g_active_device, dev, sizeof(g_active_device) - 1);
                g_active_device[sizeof(g_active_device) - 1] = '\0';
                printf("[UART] Opened %s (baud=115200)\n", dev);
                return fd;
            }
            close(fd);
        }
    }

    return -1;
}

/*********************************** 接收线程 ***********************************/

static void *uart_recv_thread_func(void *arg) {
    (void)arg;

    char line_buf[UART_LINE_MAX_LEN];
    int  line_pos   = 0;
    int  json_depth = 0;

    printf("[UART] Receive thread started\n");

    int read_err_count = 0;
    char chunk[256];
    int  chunk_pos = 0;
    int  chunk_len = 0;

    while (g_running) {
        if (chunk_pos >= chunk_len) {
            chunk_len = read(g_uart_fd, chunk, sizeof(chunk));
            chunk_pos = 0;
            if (chunk_len <= 0) {
                if (chunk_len < 0 && errno == EINTR) continue;
                if (chunk_len < 0) {
                    read_err_count++;
                    printf("[UART] Read error (%d/%d): %s\n",
                           read_err_count, UART_READ_ERR_MAX, strerror(errno));
                    if (read_err_count >= UART_READ_ERR_MAX) {
                        printf("[UART] Too many read errors, exiting\n");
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

        if (ch == '{') {
            if (json_depth == 0) {
                if (line_pos > 0) {
                    printf("[UART] Discarding %d bytes of garbage\n", line_pos);
                }
                line_pos = 0;
            } else {
                char prev = (line_pos > 0) ? line_buf[line_pos - 1] : 0;
                if (prev != ':' && prev != '[' && prev != ',' &&
                    prev != ' ' && prev != '\t' && prev != '\r' && prev != '\n') {
                    printf("[UART] CORRUPT depth=%d, %d bytes\n",
                           json_depth, line_pos);
                    line_pos = 0;
                    json_depth = 0;
                }
            }
            json_depth++;
        } else if (ch == '}') {
            if (json_depth > 0) json_depth--;
        }

        if (line_pos < UART_LINE_MAX_LEN - 1) {
            line_buf[line_pos++] = ch;
        } else {
            printf("[UART] Buffer full, discarding\n");
            line_pos = 0;
            json_depth = 0;
            continue;
        }

        if (json_depth == 0 && line_pos >= 128 && line_buf[0] != '{') {
            printf("[UART] GARBAGE %d bytes, discarding\n", line_pos);
            line_pos = 0;
        }

        if (ch == '}' && json_depth == 0 && line_pos > 0) {
            line_buf[line_pos] = '\0';
            if (line_buf[0] == '{') {
                printf("[UART] JSON: %s\n", line_buf);
                uart_cmd_queue_push(line_buf);
            }
            line_pos = 0;
        }
    }

    g_recv_thread_running = false;
    printf("[UART] Receive thread stopped\n");
    return NULL;
}

/*********************************** uevent 监听线程 ***********************************/

// 解析 netlink uevent 消息中的字段值
// 消息格式：以 \0 分隔的 key=value 对，以空行（双 \0）结束
static bool uevent_get_field(const char *buf, int buf_len,
                             const char *key, char *value, int value_len) {
    const char *end = buf + buf_len;
    const char *p   = buf;
    int key_len     = (int)strlen(key);

    while (p < end) {
        if (*p == '\0') { p++; continue; }
        if (strncmp(p, key, key_len) == 0 && p[key_len] == '=') {
            const char *v = p + key_len + 1;
            int i = 0;
            while (v + i < end && v[i] != '\0' && i < value_len - 1) {
                value[i] = v[i];
                i++;
            }
            value[i] = '\0';
            return true;
        }
        // 跳到下一个以 \0 分隔的字段
        while (p < end && *p != '\0') p++;
        p++; // 跳过 \0
    }
    return false;
}

// uevent 监听线程：阻塞接收内核热插拔广播
static void *uart_uevent_thread_func(void *arg) {
    (void)arg;
    char buf[UART_UEVENT_BUF_SIZE];

    printf("[UART] Uevent listener started\n");

    while (g_uevent_running) {
        // 使用 recv 阻塞等待，但如果 g_running 变为 false 需要能退出
        // 设置 1 秒超时以定期检查退出条件
        struct timeval tv;
        tv.tv_sec  = 1;
        tv.tv_usec = 0;
        fd_set fds;
        FD_ZERO(&fds);
        FD_SET(g_uevent_fd, &fds);

        int ret = select(g_uevent_fd + 1, &fds, NULL, NULL, &tv);
        if (ret < 0) {
            if (errno == EINTR) continue;
            printf("[UART] uevent select error: %s\n", strerror(errno));
            break;
        }
        if (ret == 0) continue;  // 超时，检查退出条件

        int len = (int)recv(g_uevent_fd, buf, sizeof(buf) - 1, 0);
        if (len <= 0) {
            if (len < 0 && errno == EINTR) continue;
            printf("[UART] uevent recv error: %s\n", strerror(errno));
            break;
        }
        buf[len] = '\0';

        // 提取 DEVNAME 和 ACTION
        char devname[64] = "";
        char action[16]  = "";
        uevent_get_field(buf, len, "DEVNAME", devname, sizeof(devname));
        uevent_get_field(buf, len, "ACTION",  action,  sizeof(action));

        // 只关心 ttyUSB 设备
        if (strncmp(devname, "ttyUSB", 6) != 0) continue;

        printf("[UART] Uevent: %s %s\n", action, devname);

        if (strcmp(action, "add") == 0) {
            g_uevent_device_added = true;
        } else if (strcmp(action, "remove") == 0) {
            // 只关心我们当前使用的设备
            if (g_active_device[0] != '\0') {
                // 从路径中提取设备名（如 /dev/ttyUSB0 → ttyUSB0）
                const char *name = strrchr(g_active_device, '/');
                name = name ? name + 1 : g_active_device;
                if (strcmp(devname, name) == 0) {
                    g_uevent_device_removed = true;
                }
            }
        }
    }

    g_uevent_thread_running = false;
    printf("[UART] Uevent listener stopped\n");
    return NULL;
}

// 初始化 netlink uevent socket
static int uart_uevent_init(void) {
    int fd = socket(PF_NETLINK, SOCK_RAW, NETLINK_KOBJECT_UEVENT);
    if (fd < 0) {
        printf("[UART] Failed to create netlink socket: %s\n", strerror(errno));
        return -1;
    }

    struct sockaddr_nl addr;
    memset(&addr, 0, sizeof(addr));
    addr.nl_family = AF_NETLINK;
    addr.nl_pid    = getpid();
    addr.nl_groups = 1;  // 不订阅特定多播组，接收所有 uevent

    if (bind(fd, (struct sockaddr *)&addr, sizeof(addr)) < 0) {
        printf("[UART] Failed to bind netlink socket: %s\n", strerror(errno));
        close(fd);
        return -1;
    }

    return fd;
}

/*********************************** 命令分发 ***********************************/

static void uart_handle_sensor_data(const char *json_str) {
    sp_sensor_data_t data;
    if (sp_parse_sensor_data(json_str, &data)) {
        if (data.ts == 0) data.ts = time(NULL);

        for (int i = 0; i < data.value_count; i++) {
            update_sensor_data(data.values[i].type,
                               data.values[i].value, 0, 0, false);
        }

        safe_refresh_panels();
        safe_update_charts();
        safe_add_log("UART: 收到 %d 个传感器数据\n", data.value_count);
    }
}

static void uart_dispatch_command(const char *cmd) {
    if (!cmd || strlen(cmd) == 0) return;
    if (cmd[0] != '{') return;

    sp_msg_type_t msg_type = sp_parse_type(cmd);

    switch (msg_type) {
    case SP_MSG_DATA:
        uart_handle_sensor_data(cmd);
        break;
    case SP_MSG_CTRL:
        printf("[UART] Ignored ctrl message (UART is data-only)\n");
        break;
    case SP_MSG_STATUS:
        printf("[UART] Status message received\n");
        break;
    default:
        printf("[UART] Unknown JSON message type: %s\n", cmd);
        break;
    }
}

/*********************************** 连接管理（在 LVGL 定时器中调用） ***********************************/

// 启动接收线程
static void uart_start_recv_thread(void) {
    g_running = true;
    if (pthread_create(&g_recv_thread, NULL, uart_recv_thread_func, NULL) == 0) {
        g_recv_thread_running = true;
        g_last_data_time = time(NULL);
    } else {
        printf("[UART] Failed to create receive thread\n");
        g_running = false;
        close(g_uart_fd);
        g_uart_fd = -1;
    }
}

// 连接到设备（扫描、打开、启动接收线程）
// 返回 true 表示连接成功
static bool uart_do_connect(void) {
    if (g_uart_fd >= 0 && g_recv_thread_running) return true;  // 已连接

    g_uart_fd = uart_scan_and_open();
    if (g_uart_fd < 0) return false;

    uart_start_recv_thread();
    if (g_recv_thread_running) {
        safe_add_log("UART: 已连接 (%s)\n", g_active_device);
        return true;
    }
    return false;
}

// 断开当前设备连接
static void uart_do_disconnect(void) {
    if (g_uart_fd < 0 && !g_recv_thread_running) return;  // 已断开

    printf("[UART] Disconnecting from %s\n",
           g_active_device[0] ? g_active_device : "unknown");

    // 停止接收线程
    g_running = false;
    if (g_uart_fd >= 0) {
        close(g_uart_fd);
        g_uart_fd = -1;
    }
    if (g_recv_thread_running) {
        pthread_join(g_recv_thread, NULL);
        g_recv_thread_running = false;
    }

    safe_add_log("UART: USB串口已断开 (%s)\n",
                 g_active_device[0] ? g_active_device : "unknown");
    g_active_device[0] = '\0';
}

/*********************************** LVGL 定时器 ***********************************/

static void uart_process_timer_cb(lv_timer_t *timer) {
    (void)timer;

    if (!g_initialized) return;

    // ─── 处理热插拔事件 ───

    // 1. 设备移除
    if (g_uevent_device_removed) {
        g_uevent_device_removed = false;
        printf("[UART] Hotplug: device removed\n");
        if (g_uart_fd >= 0 || g_recv_thread_running) {
            uart_do_disconnect();
        }
        // 标记等待下次插入
        g_pending_connect = true;
    }

    // 2. 设备插入
    if (g_uevent_device_added) {
        g_uevent_device_added = false;
        printf("[UART] Hotplug: new device detected\n");
        // 无论当前状态如何都尝试连接（设备可能换了端口号）
        uart_do_connect();
        g_pending_connect = false;
    }

    // 3. 接收线程异常退出（read 报错等兜底检测）
    if (!g_recv_thread_running && g_uart_fd >= 0) {
        printf("[UART] Receive thread died unexpectedly, cleaning up...\n");
        // 关闭旧 fd
        close(g_uart_fd);
        g_uart_fd = -1;
        g_active_device[0] = '\0';
        g_pending_connect = true;
        safe_add_log("UART: 接收线程异常退出，等待设备重新插入...\n");
    }

    // ─── 消费命令队列 ───
    char cmd[UART_CMD_MAX_LEN];
    bool had_command = false;

    while (uart_cmd_queue_pop(cmd)) {
        uart_dispatch_command(cmd);
        had_command = true;
    }

    if (had_command) {
        lv_refr_now(NULL);
    }

    // ─── 定期检查：uevent 线程是否挂了 ───
    // （uevent 线程退出本身不影响数据接收，但会失去热插拔检测能力）
    static int uevent_dead_count = 0;
    if (g_uevent_thread_running) {
        uevent_dead_count = 0;
    } else if (g_uevent_fd >= 0) {
        uevent_dead_count++;
        if (uevent_dead_count == 1) {
            printf("[UART] Uevent thread dead, hotplug detection lost\n");
        }
    }
}

/*********************************** 公开 API ***********************************/

bool uart_controller_init(void) {
    bool was_init = g_initialized;
    if (g_initialized) {
        printf("[UART] Already initialized, performing reinit...\n");
        uart_controller_deinit();
    }

    // 非首次 init（reinit）时，收割上一次 deinit 遗留的线程
    // deinit 已设停止标志+关 fd，线程大概率已自行退出
    if (was_init) {
        // 只 join 已退出的线程（flag=false），还在跑的跳过不阻塞 UI
        if (!g_recv_thread_running) {
            pthread_join(g_recv_thread, NULL);
        }
        if (!g_uevent_thread_running) {
            pthread_join(g_uevent_thread, NULL);
        }
        uart_cmd_queue_destroy();  // 销毁旧队列的 mutex
    }
    // 确保状态干净
    g_running = false;
    g_recv_thread_running = false;
    g_uevent_running = false;
    g_uevent_thread_running = false;
    if (g_uart_fd >= 0) { close(g_uart_fd); g_uart_fd = -1; }
    if (g_uevent_fd >= 0) { close(g_uevent_fd); g_uevent_fd = -1; }

    printf("[UART] Initializing UART controller...\n");

    // 1. 初始化命令队列
    uart_cmd_queue_init();

    // 2. 初始化 uevent 监听 socket
    g_uevent_fd = uart_uevent_init();
    if (g_uevent_fd < 0) {
        printf("[UART] Uevent monitoring unavailable, falling back to poll\n");
        // uevent 不可用时仍然可以尝试连接，但无法检测热插拔
    }

    // 3. 扫描并连接设备
    bool connected = uart_do_connect();
    if (!connected) {
        printf("[UART] No USB serial device found (scanned ttyUSB%d~%d), "
               "waiting for hotplug...\n",
               UART_DEV_SCAN_MIN, UART_DEV_SCAN_MAX);
        g_pending_connect = true;
        // 不返回 false——初始化"成功"但等待设备插入
    }

    // 4. 启动 uevent 监听线程
    if (g_uevent_fd >= 0) {
        g_uevent_running = true;
        g_uevent_thread_running = true;  // 先设为 true，避免定时器在窗口期内误判
        if (pthread_create(&g_uevent_thread, NULL,
                           uart_uevent_thread_func, NULL) != 0) {
            printf("[UART] Failed to create uevent thread\n");
            g_uevent_thread_running = false;
            g_uevent_running = false;
            close(g_uevent_fd);
            g_uevent_fd = -1;
        }
    }

    // 5. 注册 LVGL 定时器（100ms）
    g_process_timer = lv_timer_create(uart_process_timer_cb, 100, NULL);
    if (!g_process_timer) {
        printf("[UART] Failed to create LVGL timer\n");
    }

    g_initialized = true;
    g_last_data_time = time(NULL);

    if (connected) {
        printf("[UART] UART controller initialized on %s\n", g_active_device);
    } else {
        printf("[UART] UART controller initialized (waiting for device)\n");
    }

    return true;  // 始终返回 true——无设备时等待热插拔而非直接失败
}

void uart_controller_deinit(void) {
    if (!g_initialized) return;

    printf("[UART] Deinitializing...\n");

    // 1. 删除 LVGL 定时器（先删，避免定时器在清理期间触发连接操作）
    if (g_process_timer) {
        lv_timer_del(g_process_timer);
        g_process_timer = NULL;
    }

    // 2. 置停止标志 + 关闭 fd（让线程从阻塞 syscall 中退出）
    g_running = false;
    g_uevent_running = false;
    if (g_uart_fd >= 0) {
        close(g_uart_fd);
        g_uart_fd = -1;
    }
    if (g_uevent_fd >= 0) {
        close(g_uevent_fd);
        g_uevent_fd = -1;
    }

    // 3. 不在这里 join 线程——join 会阻塞 LVGL 主线程导致 UI 卡顿。
    //    线程在检测到停止标志/fd 关闭后会自行退出（最多 1 秒内）。
    //    下次 init 时会在创建新线程前收割旧线程。

    g_active_device[0] = '\0';
    g_initialized = false;

    printf("[UART] Deinitialized (threads detaching)\n");
}

bool uart_controller_is_connected(void) {
    if (!g_initialized) return false;
    time_t now = time(NULL);
    return (now - g_last_data_time) < UART_CONN_TIMEOUT_SEC;
}

const char *uart_controller_get_device(void) {
    if (!g_initialized || g_active_device[0] == '\0') return "";
    return g_active_device;
}
