// task_scheduler.c — 全局秒级任务调度器
// 连接状态持久显示 + 临时消息倒计时 + MQTT 30s 自动重试
#include "task_scheduler.h"
#include "config_manager.h"
#include "device_manager.h"
#include "mqtt_manager.h"
#include "rpc_queue_manager.h"
#include "sync_time.h"
#include "tb_rest_api.h"
#include "uart_controller.h"
#include "ui_global.h"
#include "./ui/ui.h"
#include <stdio.h>
#include <string.h>
#include <time.h>

extern config_manager_t *config;

// ─── 消息队列（带独立倒计时）───
#define MSG_QUEUE_MAX 5
typedef struct {
    char text[256];
    int  sec_left;       // 剩余秒数，0=已过期/空槽
} cs_msg_t;

static cs_msg_t g_cs_msgs[MSG_QUEUE_MAX];
static lv_timer_t *g_sched_timer = NULL;
static int g_sched_tick = 0;

// MQTT 重试（起始 5s，逐步递增到最多 60s）
#define MQTT_RETRY_MIN  5
#define MQTT_RETRY_MAX 60
static int g_mqtt_retry_countdown = 0;
static int g_mqtt_retry_interval = MQTT_RETRY_MIN;

// 重置重试计数器，触发下一次 tick 立即重连
void scheduler_trigger_mqtt_reconnect(void) {
    g_mqtt_retry_countdown = 1;  // 下个 tick 就触发重连
    g_mqtt_retry_interval = MQTT_RETRY_MIN;
    printf("[调度器] MQTT 重连已触发（下一个 tick）\n");
}

// ─── 消息管理 ───
void cs_show_save_msg(const char *msg) {
    for (int i = 0; i < MSG_QUEUE_MAX; i++) {
        if (g_cs_msgs[i].sec_left <= 0) {
            strncpy(g_cs_msgs[i].text, msg, sizeof(g_cs_msgs[i].text) - 1);
            g_cs_msgs[i].text[sizeof(g_cs_msgs[i].text) - 1] = '\0';
            g_cs_msgs[i].sec_left = 5;
            return;
        }
    }
    // 队列满：覆盖最旧的
    strncpy(g_cs_msgs[0].text, msg, sizeof(g_cs_msgs[0].text) - 1);
    g_cs_msgs[0].text[sizeof(g_cs_msgs[0].text) - 1] = '\0';
    g_cs_msgs[0].sec_left = 5;
}

void cs_mark_expiry(void) {
    cs_show_save_msg("--- 保存完成 ---");
}

// ─── 绘制完整显示（状态 + 消息）───
static void cs_render(void) {
    if (!ui_CfgMsgTextArea || !config) return;

    char buf[768];
    int pos = 0;

    // ── 状态头部 ──
    pos += snprintf(buf + pos, sizeof(buf) - pos, "═════ 连接状态 ═════\n");

    // MQTT（断开/错误时显示重试倒计时）
    {
        const char *mqtt_str = mqtt_get_state_string();
        mqtt_state_t st = mqtt_get_connection_state();
        if ((st == MQTT_STATE_ERROR || st == MQTT_STATE_DISCONNECTED) && g_mqtt_retry_countdown > 0)
            pos += snprintf(buf + pos, sizeof(buf) - pos, "MQTT：%s (%ds后重试)\n", mqtt_str, g_mqtt_retry_countdown);
        else
            pos += snprintf(buf + pos, sizeof(buf) - pos, "MQTT：%s\n", mqtt_str);
    }

    // REST
    bool feat_rest = false;
    config_read_bool(config, "feat_rest", &feat_rest);
    if (!feat_rest) {
        pos += snprintf(buf + pos, sizeof(buf) - pos, "REST：未启用\n");
    } else {
        time_t last = tb_rest_get_last_fetch_time();
        if (last == 0) {
            pos += snprintf(buf + pos, sizeof(buf) - pos, "REST：等待首次获取...\n");
        } else {
            int sec = (int)(time(NULL) - last);
            if (sec < 60)
                pos += snprintf(buf + pos, sizeof(buf) - pos, "REST：运行中 (%ds前)\n", sec);
            else if (sec < 3600)
                pos += snprintf(buf + pos, sizeof(buf) - pos, "REST：运行中 (%dm前)\n", sec / 60);
            else
                pos += snprintf(buf + pos, sizeof(buf) - pos, "REST：运行中 (%dh前)\n", sec / 3600);
        }
    }

    // UART/USB串口
    bool feat_uart = false;
    config_read_bool(config, "feat_uart", &feat_uart);
    if (!feat_uart) {
        pos += snprintf(buf + pos, sizeof(buf) - pos, "USB串口：未启用\n");
    } else {
        const char *dev = uart_controller_get_device();
        if (dev && dev[0]) {
            if (uart_controller_is_connected())
                pos += snprintf(buf + pos, sizeof(buf) - pos, "USB串口：%s (在线)\n", dev);
            else
                pos += snprintf(buf + pos, sizeof(buf) - pos, "USB串口：%s (无数据)\n", dev);
        } else {
            pos += snprintf(buf + pos, sizeof(buf) - pos, "USB串口：未连接\n");
        }
    }

    // Agent
    bool feat_agent = false;
    config_read_bool(config, "feat_agent", &feat_agent);
    if (!feat_agent) {
        pos += snprintf(buf + pos, sizeof(buf) - pos, "AGENT：未启用\n");
    } else {
        char api_key[64] = {0};
        config_read_string(config, "agent_api_key", api_key, sizeof(api_key));
        if (strlen(api_key) == 0) {
            pos += snprintf(buf + pos, sizeof(buf) - pos, "AGENT：未配置\n");
        } else {
            char supplier[32] = {0};
            config_read_string(config, "agent_supplier", supplier, sizeof(supplier));
            pos += snprintf(buf + pos, sizeof(buf) - pos, "AGENT：%s\n",
                            strlen(supplier) ? supplier : "?");
        }
    }

    pos += snprintf(buf + pos, sizeof(buf) - pos, "════════════════");

    // ── 活跃消息 ──
    bool has_msgs = false;
    for (int i = 0; i < MSG_QUEUE_MAX; i++) {
        if (g_cs_msgs[i].sec_left > 0) {
            if (!has_msgs) {
                pos += snprintf(buf + pos, sizeof(buf) - pos, "\n");
                has_msgs = true;
            }
            pos += snprintf(buf + pos, sizeof(buf) - pos, "%s\n",
                            g_cs_msgs[i].text);
        }
    }

    lv_textarea_set_text(ui_CfgMsgTextArea, buf);
}

// ─── 消息倒计时递减 ───
static void cs_tick_messages(void) {
    for (int i = 0; i < MSG_QUEUE_MAX; i++) {
        if (g_cs_msgs[i].sec_left > 0) {
            g_cs_msgs[i].sec_left--;
            if (g_cs_msgs[i].sec_left <= 0) {
                g_cs_msgs[i].text[0] = '\0';
            }
        }
    }
}

// ─── 主 tick（每秒触发）───
static void scheduler_tick(lv_timer_t *timer) {
    (void)timer;
    g_sched_tick++;
    time_t now = time(NULL);

    // ── 时间显示 ──
    struct tm *tm_info = localtime(&now);
    char time_str[20];
    strftime(time_str, sizeof(time_str), "%Y-%m-%d %H:%M:%S", tm_info);
    lv_label_set_text(ui_Time, time_str);

    // ── 设备离线计时 ──
    device_time_update();

    // ── MQTT 状态监控 + 自动重试 ──
    {
        static mqtt_state_t last_mqtt = MQTT_STATE_DISCONNECTED;
        mqtt_state_t cur = mqtt_get_connection_state();

        if (cur != last_mqtt) {
            printf("MQTT状态变化: %s\n", mqtt_get_state_string());
            if (cur == MQTT_STATE_CONNECTED) {
                g_mqtt_retry_countdown = 0;     // 连接成功，停止重试
                g_mqtt_retry_interval = MQTT_RETRY_MIN;  // 重置重试间隔
                static bool initial_sent = false;
                if (!initial_sent) {
                    initial_sent = true;
                    if (mqtt_publish_all_switches())
                        add_log("已发送开关初始状态\n");
                }
                add_log("MQTT: %s\n", mqtt_get_state_string());
            } else if (cur == MQTT_STATE_ERROR || cur == MQTT_STATE_DISCONNECTED) {
                if (g_mqtt_retry_countdown <= 0) {
                    g_mqtt_retry_countdown = g_mqtt_retry_interval;
                    // 指数退避：下次重试间隔翻倍（上限 60s）
                    if (g_mqtt_retry_interval < MQTT_RETRY_MAX)
                        g_mqtt_retry_interval *= 2;
                }
                add_log("MQTT: %s\n", mqtt_get_state_string());
            } else {
                add_log("MQTT: %s\n", mqtt_get_state_string());
            }
            last_mqtt = cur;
        }

        // 断开/错误时倒计时重试
        if (cur != MQTT_STATE_CONNECTED && cur != MQTT_STATE_CONNECTING) {
            if (g_mqtt_retry_countdown > 0) {
                g_mqtt_retry_countdown--;
                if (g_mqtt_retry_countdown <= 0) {
                    printf("MQTT: 尝试重连 (间隔=%ds)...\n", g_mqtt_retry_interval);
                    mqtt_reconnect_now();
                }
            }
        }

        // 连接断开时重置初始状态标志
        if (cur != MQTT_STATE_CONNECTED) {
            static bool initial_sent = false;
            initial_sent = false;
        }
    }

    // ── NTP 同步状态 ──
    {
        static sync_status_t last_sync = SYNC_NOT_STARTED;
        sync_status_t cur = get_sync_status_enum();
        if (cur != last_sync) {
            const char *msg = get_sync_status();
            if (cur == SYNC_SUCCESS) {
                time_t synced = get_last_synced_time();
                struct tm *ti = localtime(&synced);
                char buf[20];
                strftime(buf, sizeof(buf), "%Y-%m-%d %H:%M:%S", ti);
                add_log("%s (%s)\n", msg, buf);
            } else {
                add_log("%s\n", msg);
            }
            last_sync = cur;
        }
    }

    // ── 开关状态延迟持久化（避免 UI 线程写 SQLite 阻塞）──
    rpc_save_switches_if_dirty(config);

    // ── 消息倒计时 ──
    cs_tick_messages();

    // ── 每秒刷新设置页显示 ──
    cs_render();

    // ── 每 60 秒任务 ──
    if (g_sched_tick % 60 == 0) {
        printf("系统资源检查...\n");
        printf("MQTT状态: %s\n", mqtt_get_state_string());
    }
}

// ─── 初始化 ───
void scheduler_init(void) {
    if (g_sched_timer) return;
    memset(g_cs_msgs, 0, sizeof(g_cs_msgs));
    g_sched_timer = lv_timer_create(scheduler_tick, 1000, NULL);
    cs_render();
}
