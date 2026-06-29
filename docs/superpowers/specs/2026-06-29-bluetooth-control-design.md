# 蓝牙遥控视频播放 - 设计文档

## 日期
2026-06-29

## 概述
通过蓝牙串口模块（HC-05/06 等经典蓝牙）接收手机指令，遥控视频播放页的播放/暂停/快进/切换文件等功能。

## 硬件
- 蓝牙转串口模块，连接开发板 `/dev/ttySAC2`
- 波特率 9600, 8N1
- 蓝牙名称: `AC-Ciallo`, 配对码: `0721`

## 架构

```
手机蓝牙 App ──蓝牙──> 蓝牙串口模块 ──UART(/dev/ttySAC2)──> ble_controller
                                                              │
                                              ┌───────────────┼───────────────┐
                                              │               │               │
                                         命令队列         video_*()API    safe_add_log()
                                        (链表+mutex)      (线程安全)      (日志通知)
                                              │
                                    LVGL定时器消费(主线程)
                                    执行命令 + UI更新
```

## 线程安全
- BLE 接收线程：阻塞读取串口 → 分割行 → 解析指令 → 推入命令队列
- LVGL 定时器（主线程 100ms）：消费命令队列 → 调用 video_*() API + 更新 LVGL UI

## AT 初始化流程
1. `AT` — 检测模块响应
2. `AT+NAMEAC-Ciallo` — 设置广播名称
3. `AT+PIN0721` — 设置配对码（HC-05 用 AT+PSWD）

## 指令协议

| 指令 | 动作 |
|------|------|
| PLAY | 播放/暂停切换 |
| PAUSE | 暂停 |
| STOP | 停止 |
| NEXT | 下一个视频文件 |
| PREV | 上一个视频文件 |
| FORWARD | 升速一档 |
| BACKWARD | 降速/倒放一档 |
| SEEK_FWD | 快进 5 秒 |
| SEEK_BACK | 快退 5 秒 |
| VOL_UP | 音量 +10 |
| VOL_DOWN | 音量 -10 |
| VOL <num> | 设置音量 |

## 新增文件
- `ble_controller.h` — 模块头文件
- `ble_controller.c` — 蓝牙控制器实现
- `tools/ble_test_standalone.c` — 独立硬件测试程序

## 修改文件
- `ui/ui_events.c` — 暴露视频 UI 状态访问函数
- `main.c` — 初始化 ble_controller
- `Makefile` — 编译 ble_controller.c
