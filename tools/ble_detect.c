// ble_detect.c - 蓝牙模块波特率探测工具
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <fcntl.h>
#include <unistd.h>
#include <termios.h>
#include <sys/select.h>
#include <errno.h>
#include <time.h>

static int serial_open(const char *dev, speed_t baud) {
    int fd = open(dev, O_RDWR | O_NOCTTY);
    if (fd < 0) return -1;
    struct termios t;
    bzero(&t, sizeof(t));
    cfmakeraw(&t);
    t.c_cflag |= CLOCAL | CREAD;
    cfsetospeed(&t, baud);
    cfsetispeed(&t, baud);
    t.c_cflag &= ~CSIZE; t.c_cflag |= CS8;
    t.c_cflag &= ~PARENB;
    t.c_cflag &= ~CSTOPB;
    t.c_cc[VTIME] = 0; t.c_cc[VMIN] = 1;
    t.c_lflag &= ~(ICANON | ECHO | ECHOE | ISIG);
    tcflush(fd, TCIOFLUSH);
    tcsetattr(fd, TCSANOW, &t);
    return fd;
}

int main() {
    int speeds[] = {B9600, B38400, B115200, B57600, B19200, B4800, B2400};
    const char *speed_names[] = {"9600","38400","115200","57600","19200","4800","2400"};

    printf("=== 蓝牙模块波特率探测 ===\n\n");

    for (int i = 0; i < 7; i++) {
        int fd = serial_open("/dev/ttySAC2", speeds[i]);
        if (fd < 0) { printf("%s: 无法打开\n", speed_names[i]); continue; }

        // 发送 AT 指令
        tcflush(fd, TCIOFLUSH);
        write(fd, "AT\r\n", 4);
        usleep(300000);

        char buf[256];
        int total = 0;
        fd_set fds;
        struct timeval tv = {0, 500000};

        FD_ZERO(&fds);
        FD_SET(fd, &fds);
        if (select(fd+1, &fds, NULL, NULL, &tv) > 0) {
            total = read(fd, buf, sizeof(buf)-1);
            if (total < 0) total = 0;
            buf[total] = '\0';
            for (int j = 0; j < total; j++) {
                if (buf[j] < 32) buf[j] = '.';
            }
        }
        printf("%s baud: %s (%d bytes)\n", speed_names[i],
               total > 0 ? buf : "无响应", total);
        close(fd);
    }

    // 监听自发数据
    printf("\n=== 监听自发数据 (9600, 5秒) ===\n");
    int fd = serial_open("/dev/ttySAC2", B9600);
    if (fd >= 0) {
        time_t start = time(NULL);
        while (time(NULL) - start < 5) {
            fd_set fds;
            struct timeval tv = {1, 0};
            FD_ZERO(&fds);
            FD_SET(fd, &fds);
            if (select(fd+1, &fds, NULL, NULL, &tv) > 0) {
                char c;
                int n = read(fd, &c, 1);
                if (n > 0) printf("%02x ", (unsigned char)c);
                fflush(stdout);
            }
        }
        printf("\n监听结束\n");
        close(fd);
    }
    return 0;
}
