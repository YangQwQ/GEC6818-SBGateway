# CLAUDE.md

This file provides guidance to Claude Code (claude.ai/code) when working with code in this repository.

## 项目概述

SBGateway（水产环境感知管理系统）是一个运行在 GEC6818 ARM Linux 开发板上的嵌入式 C 程序。它通过 MQTT 和 REST API 连接 ThingsBoard IoT 平台，管理 7 路开关设备和 6 类传感器，提供基于 LVGL v9.1 的触屏图形界面。

## 构建命令

### ARM 交叉编译（主力构建方式，Makefile）

```bash
make              # 编译到 ./build/bin/main
make clean        # 删除 ./build/
make send         # 编译并 scp 到开发板 root@192.168.137.2:
make run          # 编译、发送、杀掉旧进程并在开发板上启动程序
```

交叉编译器路径：`/usr/local/arm/5.4.0/usr/bin/arm-linux-gcc`（GCC 5.4.0, Buildroot 2016.11）。需确保 `~/.zshrc` 中配置了对应的 `PATH` 和 `LD_LIBRARY_PATH`。

`make send` 前需先配置 SSH 免密连接（`./tools/setup_arm_ssh.sh`），否则需要手动输入密码。

### PC 桌面构建（CMake + SDL2，用于开发调试）

```bash
mkdir build && cd build
cmake ..
make
./bin/main
```

PC 构建使用 SDL2 模拟 framebuffer 和触摸输入，需要 `libsdl2-dev`、`libsdl2-image-dev`、`libdrm-dev`。

## 架构总览

### 初始化流程（main.c）

```
lv_init() → lv_io_init() → 加载字体 → ui_init() → ex_custom_style()
→ config_manager_create() → init_time_sync() → sensor_data_init()
→ tb_rest_init() + tb_rest_start_thread() → mqtt_manager_init()
→ ui_update_queue_init() → mqtt_start_connection()
→ while(1) { lv_timer_handler(); ui_update_queue_process(); check_system_resources(); }
```

**关键点**：
- `lv_io_init()` 使用 Linux framebuffer (`/dev/fb0`) 和 evdev 触摸 (`/dev/input/event0`)
- 字体必须存在 `/root/zhunyuan.ttf`（中文 TrueType 字体），通过 FreeType 渲染
- 配置和数据文件路径为 `./config.db` 和 `./sensor_data.db`（SQLite 数据库文件，相对于运行目录）

### 核心模块

| 模块 | 文件 | 职责 |
|------|------|------|
| **UI** | `ui/` | SquareLine Studio v1.4.2 生成的 LVGL 界面代码 |
| **MQTT 管理** | `mqtt_manager.c/h` | 封装 Eclipse Paho MQTT 客户端，连接/发布/订阅 ThingsBoard |
| **RPC 队列** | `rpc_queue_manager.c/h` | 线程安全的 RPC 命令队列，承接 ThingsBoard 下发的开关控制指令 |
| **设备管理** | `device_manager.c/h` | 传感器设备管理，SensorKV 组件更新，面板可见性控制，进度条按比例着色 |
| **REST API** | `tb_rest_api.c/h` | ThingsBoard REST API 客户端，后台拉取传感器遥测数据并存入 SQLite |
| **HTTP 客户端** | `http_client.c/h` | 原生 socket 实现的轻量 HTTP 客户端（无 libcurl 依赖） |
| **配置管理** | `config_manager.c/h` | 基于 SQLite 的配置读写（config 表 key-value 存储） |
| **传感器数据** | `sensor_data_manager.c/h` | 传感器历史数据 SQLite 存储和图表数据查询 |
| **时间同步** | `sync_time.c/h` | SNTP 协议的 NTP 时间同步 |
| **UI 更新队列** | `ui_queue_manager.c/h` | 线程安全的 UI 更新消息队列（后台线程 → LVGL 主线程） |
| **全局类型/声明** | `ui_global.h` | 跨模块共享的类型定义、全局变量和函数声明 |
| **SQLite** | `sqlite3/sqlite3.c/h` | SQLite 3 合并源码（嵌入式数据库，ARM 交叉编译） |

### 页面导航

```
LoginPage → MainPage → SettingPage
                ↓           ↑
            DetailPage ─────┘
            DebugPage (长按顶栏进入)
```

- **LoginPage**: 设备 Token 和 MQTT 服务地址输入（使用 LineEdit 组件）
- **MainPage**: 4 个 Tab 页（监测：5 组传感器面板 + 数据：6 张历史图表 + 分析 + 控制：7 路开关），左侧设备列表和日志
- **SettingPage**: MQTT 配置保存、Agent 配置（LLM 供应商和 API Key）、网络连通性测试
- **DetailPage**: 6 类传感器按年月日选择的历史数据折线图
- **DebugPage**: 选择传感器类型、输入模拟值、本地更新或上传云端（长按 MainPage 顶栏 `ui_TopBar2` 进入）

### 线程安全模型

后台线程（MQTT、REST API、NTP）不能直接操作 LVGL 对象。所有跨线程 UI 更新通过 `ui_update_queue_t` 中转：
1. 后台线程调用 `safe_device_set_value()` 或 `safe_add_log()` 将消息推入队列
2. 主循环中 `ui_update_queue_process()` 消费队列并安全更新 UI

RPC 命令同理：MQTT 回调将 RPC 消息推入 `rpc_queue_t`，LVGL 定时器 `process_rpc_queue()` 在主线程处理。

### LVGL 定时器体系

所有周期性任务通过 `lv_timer_create()` 注册，在主循环的 `lv_timer_handler()` 中回调：
- `update_time_display` (1s) — 刷新时间标签
- `update_sync_status_display` (500ms) — NTP 同步状态
- `mqtt_heartbeat_callback` (1s) — 每 60s 上报所有开关状态
- `monitor_mqtt_connection` (1.5s) — MQTT 连接状态变化监控
- `process_rpc_queue` (100ms) — RPC 命令处理
- `check_system_resources` (5ms, 每 60s 打印) — 系统资源诊断

### UI 代码（SquareLine Studio 生成）

`ui/` 下的所有文件由 SquareLine Studio v1.4.2 导出生成。**不应手动修改这些文件来调整布局**——布局修改应在 SquareLine Studio 中完成并重新导出。

业务逻辑应通过以下方式接入：
- `ui_events.c/h`：事件回调实现（包含完整的登录/注册、MQTT 配置、Ping 测试、图表更新等业务逻辑）
- `main.c` 中通过 `lv_obj_add_event_cb()` 动态绑定事件回调到已声明的 UI 对象
- `ui/ui.h` 声明了所有可访问的 UI 对象 extern 变量

**LineEdit 组件**：输入框统一使用 SquareLine Studio 的 LineEdit 组件，读取/设置文本需通过子组件：
```c
// 获取文本
lv_textarea_get_text(ui_comp_get_child(obj, UI_COMP_LINEEDIT_TEXTINPUT));
// 设置文本
lv_textarea_set_text(ui_comp_get_child(obj, UI_COMP_LINEEDIT_TEXTINPUT), "text");
```
组件定义见 `ui/components/ui_comp_lineedit.h`（`UI_COMP_LINEEDIT_DESC`=1 为描述标签，`UI_COMP_LINEEDIT_TEXTINPUT`=2 为文本输入框）。

## 开发注意事项

- **语言标准**: C99（gnu99），`snake_case` 命名，`UPPER_CASE` 枚举/宏
- **头文件保护**: `#ifndef MODULE_H` 模式
- **错误处理**: 函数返回 `bool` 表示成功/失败
- **内存**: 几乎不使用动态内存分配，全局变量为主
- **SQLite**: 配置管理器（`config_manager.c`）和传感器数据管理器（`sensor_data_manager.c`）均使用 SQLite 存储。SQLite 合并源码位于 `sqlite3/` 目录，编译参数 `-DSQLITE_THREADSAFE=0 -DSQLITE_OMIT_LOAD_EXTENSION`。数据库文件：`./config.db`（配置）、`./sensor_data.db`（传感器历史数据）。
- **cJSON**: 仅用于 ThingsBoard REST API JSON 响应解析（`tb_rest_api.c`）和 RPC 消息解析（`rpc_queue_manager.c`），不再用于配置存储
- **MQTT 库**: Eclipse Paho MQTT C 客户端位于 `MQTT/` 目录，非子模块，直接源码编译
- **MQTT 认证**: 使用网关 Token 认证（Token 作为 MQTT username，密码留空），配置键为 `mqtt_gateway_token`
- **FreeType**: 交叉编译好的库位于 `freetype_tmp/`，开发板需部署 `libfreetype.so.6` 到 `/lib/`
- **UI 字体**: 界面使用 `ui_font_Maple`（已嵌入），中文渲染依赖 FreeType + `/root/zhunyuan.ttf`
- **传感器类型** (sensor_type_t): SENSOR_TEMPERATURE(1)/HUMIDITY(2)/LIGHT(3)/DISSOLVED_OXYGEN(4)/PH(5)/TURBIDITY(6)，对应 ThingsBoard 设备 Sensor1-Sensor6
- **SensorKV 组件**: `ui_SensorKV_set_value()` 更新进度条时自动按比例着色（低值绿色 → 高值红色），初始值也会设置颜色
- **面板可见性**: `update_sensor_visibility()` 自动隐藏离线且从未收到数据的传感器面板/图表，收到数据后自动显示
- **ThingsBoard RPC**: 开关控制指令方法名为 `setSwitchState`，参数 `{'id': <1-7>, 'state': <bool>}`
- **设备命名**: 7 个开关设备名为 `Switch_01` 到 `Switch_07`
- **Agent 配置** (ui_events.c): 供应商和 API Key 写入 config.db 但暂无读取逻辑，预留后续 LLM Agent 功能使用
- 此项目没有自动化测试框架
