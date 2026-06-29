/**
 * ble_test_standalone.c - 蓝牙模块独立测试程序
 *
 * 用途：验证蓝牙串口模块的硬件连接和基本通信功能
 * 编译：arm-linux-gcc -o ble_test_standalone tools/ble_test_standalone.c -lpthread
 * 运行：./ble_test_standalone
 *
 * 功能：
 *   1. 打开 /dev/ttySAC2 串口（9600 8N1）
 *   2. 发送 AT 指令配置蓝牙模块（名称=AC-Ciallo, 配对码=0721）
 *   3. 独立接收线程循环打印所有收到的数据
 *   4. 主线程接收键盘输入发送到蓝牙模块
 *   5. 输入 'quit' 退出程序
 */

#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/select.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <termios.h>
#include <time.h>
#include <unistd.h>

/*********************************** 配置 ***********************************/

#define SERIAL_DEVICE   "/dev/ttySAC1"
#define BAUD_RATE       B9600
#define DEVICE_NAME     "AC-Ciallo"
#define PIN_CODE        "0721"
#define RECV_BUF_SIZE   1024
#define AT_TIMEOUT_SEC  3

/*********************************** 串口初始化 ***********************************/

static int serial_init(int fd) {
    struct termios new_uart;

    bzero(&new_uart, sizeof(struct termios));

    if (tcgetattr(fd, &new_uart) < 0) {
        perror("tcgetattr");
        return -1;
    }

    cfmakeraw(&new_uart);

    new_uart.c_cflag |= CLOCAL | CREAD;
    cfsetospeed(&new_uart, BAUD_RATE);
    cfsetispeed(&new_uart, BAUD_RATE);
    new_uart.c_cflag &= ~CSIZE;
    new_uart.c_cflag |= CS8;
    new_uart.c_cflag &= ~PARENB;
    new_uart.c_cflag &= ~CSTOPB;
    new_uart.c_cc[VTIME] = 0;
    new_uart.c_cc[VMIN]  = 1;
    new_uart.c_lflag &= ~(ICANON | ECHO | ECHOE | ISIG);

    tcflush(fd, TCIOFLUSH);
    tcsetattr(fd, TCSANOW, &new_uart);

    return 0;
}

/*********************************** 带超时的行读取 ***********************************/

static int serial_read_line(int fd, char *buf, int buf_size, int timeout_sec) {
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
        if (ret == 0) break;  // 超时

        int n = read(fd, buf + total, 1);
        if (n <= 0) {
            if (n < 0 && errno == EINTR) continue;
            break;
        }
        total++;
        if (buf[total - 1] == '\n') break;
    }

    buf[total] = '\0';

    // 去掉末尾换行符
    while (total > 0 && (buf[total - 1] == '\r' || buf[total - 1] == '\n')) {
        buf[--total] = '\0';
    }

    return total;
}

/*********************************** AT 指令 ***********************************/

static void serial_flush(int fd) {
    tcflush(fd, TCIFLUSH);
}

static bool at_send_command(int fd, const char *cmd) {
    serial_flush(fd);

    char full_cmd[128];
    int len = snprintf(full_cmd, sizeof(full_cmd), "%s\r\n", cmd);
    int written = write(fd, full_cmd, len);
    if (written != len) {
        printf("[AT] 发送失败: %s\n", strerror(errno));
        return false;
    }

    printf("[AT] >>> %s\n", cmd);

    // 读取响应行，等待 OK 或 ERROR
    char response[256];
    int attempts = 10;
    bool got_ok = false;
    bool got_error = false;

    while (attempts-- > 0) {
        int n = serial_read_line(fd, response, sizeof(response), 1);
        if (n <= 0) break;

        printf("[AT] <<< %s\n", response);

        if (strstr(response, "OK") != NULL) {
            got_ok = true;
            break;
        }
        if (strstr(response, "ERROR") != NULL) {
            got_error = true;
            break;
        }
        // 有些模块会回显命令本身
        if (strstr(response, "AT") != NULL) continue;
    }

    return got_ok && !got_error;
}

static void at_configure(int fd) {
    printf("\n========== AT 配置开始 ==========\n");

    // 1. 基本连接测试
    printf("\n[1/4] 测试 AT 连接...\n");
    if (at_send_command(fd, "AT")) {
        printf("  ✅ AT 响应正常\n");
    } else {
        printf("  ⚠️  AT 无响应（模块可能已在数据模式或未连接）\n");
    }

    // 2. 设置名称 (JDY 格式: AT+NAME=xxx)
    printf("\n[2/4] 设置蓝牙名称: %s\n", DEVICE_NAME);
    char cmd[64];
    snprintf(cmd, sizeof(cmd), "AT+NAME=%s", DEVICE_NAME);
    if (at_send_command(fd, cmd)) {
        printf("  ✅ 名称设置成功\n");
    } else {
        printf("  ⚠️  名称设置失败\n");
    }

    // 3. 设置配对码 (JDY 格式: AT+PINC=xxxx)
    printf("\n[3/4] 设置配对码: %s\n", PIN_CODE);
    snprintf(cmd, sizeof(cmd), "AT+PINC=%s", PIN_CODE);
    if (at_send_command(fd, cmd)) {
        printf("  ✅ 配对码设置成功\n");
    } else {
        printf("  ⚠️  配对码设置失败\n");
    }

    // 4. 查询模块版本
    printf("\n[4/4] 查询模块版本:\n");
    at_send_command(fd, "AT+VERSION");

    printf("\n========== AT 配置完成 ==========\n\n");
}

/*********************************** 接收线程 ***********************************/

static volatile bool g_running = true;
static time_t g_last_recv_time = 0;

static void *recv_thread_func(void *arg) {
    int fd = *(int *)arg;
    char *buf = (char *)malloc(RECV_BUF_SIZE);
    if (!buf) {
        printf("[接收线程] 内存分配失败\n");
        return NULL;
    }

    char line[256];
    int  line_pos = 0;

    printf("[接收线程] 已启动，等待数据...\n");

    while (g_running) {
        char ch;
        int n = read(fd, &ch, 1);
        if (n <= 0) {
            if (n < 0 && errno == EINTR) continue;
            if (n < 0) {
                printf("[接收线程] read 错误: %s\n", strerror(errno));
            }
            usleep(10000);
            continue;
        }

        g_last_recv_time = time(NULL);

        if (ch == '\n' || ch == '\r') {
            if (line_pos > 0) {
                line[line_pos] = '\0';
                printf("📱 <<< %s\n", line);
                line_pos = 0;
            }
        } else {
            if (line_pos < 255) {
                line[line_pos++] = ch;
            }
        }
    }

    free(buf);
    printf("[接收线程] 已退出\n");
    return NULL;
}

/*********************************** 主函数 ***********************************/

int main(void) {
    printf("╔══════════════════════════════════════╗\n");
    printf("║   蓝牙模块独立测试程序               ║\n");
    printf("║   设备: %s                  ║\n", SERIAL_DEVICE);
    printf("║   名称: %s                    ║\n", DEVICE_NAME);
    printf("║   配对码: %s                        ║\n", PIN_CODE);
    printf("╚══════════════════════════════════════╝\n\n");

    // 1. 打开串口
    printf("打开串口 %s ...\n", SERIAL_DEVICE);
    int fd = open(SERIAL_DEVICE, O_RDWR | O_NOCTTY);
    if (fd < 0) {
        perror("open");
        printf("❌ 无法打开串口设备！请检查:\n");
        printf("   - 设备文件 %s 是否存在\n", SERIAL_DEVICE);
        printf("   - 蓝牙模块是否正确连接到串口\n");
        return 1;
    }
    printf("✅ 串口已打开 (fd=%d)\n\n", fd);

    // 2. 配置串口
    printf("配置串口 (9600 8N1)...\n");
    if (serial_init(fd) < 0) {
        printf("❌ 串口配置失败\n");
        close(fd);
        return 1;
    }
    printf("✅ 串口配置成功\n\n");

    // 3. AT 指令配置
    at_configure(fd);

    // 4. 创建接收线程
    pthread_t recv_tid;
    if (pthread_create(&recv_tid, NULL, recv_thread_func, (void *)&fd) != 0) {
        printf("❌ 创建接收线程失败\n");
        close(fd);
        return 1;
    }

    printf("\n━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━\n");
    printf("📱 现在请用手机蓝牙:\n");
    printf("   1. 搜索设备，找到 '%s'\n", DEVICE_NAME);
    printf("   2. 配对，输入配对码 '%s'\n", PIN_CODE);
    printf("   3. 使用蓝牙串口 App 连接并发送指令\n");
    printf("━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━\n");
    printf("本程序支持的命令:\n");
    printf("  PLAY     - 播放/暂停\n");
    printf("  PAUSE    - 暂停\n");
    printf("  STOP     - 停止\n");
    printf("  NEXT     - 下一个视频\n");
    printf("  PREV     - 上一个视频\n");
    printf("  FORWARD  - 加速\n");
    printf("  BACKWARD - 减速/倒放\n");
    printf("  SEEK_FWD - 快进5秒\n");
    printf("  SEEK_BACK- 快退5秒\n");
    printf("  VOL_UP   - 音量+10\n");
    printf("  VOL_DOWN - 音量-10\n");
    printf("  VOL 80   - 设置音量\n");
    printf("━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━\n");
    printf("你也可以通过键盘输入发送任意 AT 指令\n");
    printf("输入 'quit' 退出程序\n\n");

    // 5. 主循环：键盘输入 → 串口发送
    char input[512];
    while (g_running) {
        printf(">>> ");
        fflush(stdout);

        if (!fgets(input, sizeof(input), stdin)) break;

        // 去掉末尾换行符
        int len = strlen(input);
        while (len > 0 && (input[len - 1] == '\r' || input[len - 1] == '\n')) {
            input[--len] = '\0';
        }

        if (len == 0) continue;

        // 检查退出
        if (strcmp(input, "quit") == 0) {
            printf("退出...\n");
            break;
        }

        // 显示连接状态
        time_t now = time(NULL);
        if (now - g_last_recv_time < 10) {
            printf("  [已连接] ");
        } else if (g_last_recv_time > 0) {
            printf("  [未连接] ");
        }

        // 发送（带 \r\n）
        char tx_buf[520];
        snprintf(tx_buf, sizeof(tx_buf), "%s\r\n", input);
        int written = write(fd, tx_buf, strlen(tx_buf));
        if (written > 0) {
            printf("已发送: %s (%d bytes)\n", input, written);
        } else {
            printf("发送失败: %s\n", strerror(errno));
        }
    }

    // 清理
    printf("\n清理资源...\n");
    g_running = false;
    pthread_join(recv_tid, NULL);
    close(fd);
    printf("程序退出\n");

    return 0;
}
