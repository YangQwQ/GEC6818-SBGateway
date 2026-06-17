# CLAUDE.md

This file provides guidance to Claude Code (claude.ai/code) when working with code in this repository.

## 项目概述

SBGateway（水产环境感知管理系统）是一个运行在 GEC6818 ARM Linux 开发板上的嵌入式 C 程序。它通过 MQTT 和 REST API 连接 ThingsBoard IoT 平台，管理 7 路开关设备和 6 类传感器，集成 AI 分析对话功能，提供基于 LVGL v9.1 的触屏图形界面。

## 构建命令

### ARM 交叉编译（主力构建方式，Makefile）

```bash
make              # 编译到 ./build/bin/main
make clean        # 删除 ./build/
make send         # 编译并 scp 到开发板 root@192.168.137.2: （自动 kill 旧进程）
make run          # 编译、发送、杀掉旧进程并在开发板上启动程序
```

交叉编译器路径：`/usr/local/arm/5.4.0/usr/bin/arm-linux-gcc`（GCC 5.4.0, Buildroot 2016.11）。需确保 `~/.zshrc` 中配置了对应的 `PATH` 和 `LD_LIBRARY_PATH`。

`make send` 前需先配置 SSH 免密连接（`./tools/setup_arm_ssh.sh`），否则需要手动输入密码。

**mbedTLS 库**: `mbedtls/` 目录下是交叉编译好的 ARM 静态库（libmbedtls.a, libmbedcrypto.a, libmbedx509.a）和头文件，用于 HTTPS 支持。重新编译需下载 mbedtls-2.28.8 源码，用 cmake 交叉编译安装到 `./mbedtls/`。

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
→ device_init() → http_client_global_init() → dev_reg_init() → ai_agent_init()
→ while(1) { lv_timer_handler(); ui_update_queue_process(); check_system_resources(); }
```

**关键点**：
- `lv_io_init()` 使用 Linux framebuffer (`/dev/fb0`) 和 evdev 触摸 (`/dev/input/event0`)
- 字体必须存在 `/root/zhunyuan.ttf`（中文 TrueType 字体），通过 FreeType 渲染
- 配置和数据文件路径为 `./config.db` 和 `./sensor_data.db`（SQLite 数据库文件，相对于运行目录）
- MQTT 连接已改为异步后台线程方式，不再阻塞 UI 线程
- `ex_custom_style()` 中统一设置所有动态创建对象的 zhunyuan 字体

### 核心模块

| 模块 | 文件 | 职责 |
|------|------|------|
| **UI** | `ui/` | SquareLine Studio v1.4.2 生成的 LVGL 界面代码 |
| **MQTT 管理** | `mqtt_manager.c/h` | 封装 Eclipse Paho MQTT 客户端，异步后台连接，发布/订阅 ThingsBoard |
| **RPC 队列** | `rpc_queue_manager.c/h` | 线程安全的 RPC 命令队列，承接 ThingsBoard 下发的开关控制指令。含内部开关状态跟踪 |
| **设备管理** | `device_manager.c/h` | 传感器设备管理，SensorKV 组件更新（手动进度条+标签+着色），面板可见性控制 |
| **设备注册表** | `device_registry.c/h` | 统一设备注册表，管理全部 14 个设备（6 传感器 + 7 开关 + 1 摄像头），提供 JSON 查询接口 |
| **AI Agent** | `ai_agent.c/h` | OpenAI 兼容 API 客户端，对话历史管理，function calling 循环，选项解析 |
| **AI 工具** | `ai_tools.c/h` | AI function calling 工具定义（传感器查询/历史数据/开关控制/摄像头状态/设备列表） |
| **REST API** | `tb_rest_api.c/h` | ThingsBoard REST API 客户端，后台拉取传感器遥测数据并存入 SQLite |
| **HTTP 客户端** | `http_client.c/h` | 支持 HTTP 和 HTTPS（mbedTLS），原生 socket 实现的轻量客户端（无 libcurl 依赖） |
| **配置管理** | `config_manager.c/h` | 基于 SQLite 的配置读写（config 表 key-value 存储） |
| **传感器数据** | `sensor_data_manager.c/h` | 传感器历史数据 SQLite 存储（25 点/天，每小时一个槽位），线性插值填充缺失数据 |
| **时间同步** | `sync_time.c/h` | SNTP 协议的 NTP 时间同步 |
| **UI 更新队列** | `ui_queue_manager.c/h` | 线程安全的 UI 更新消息队列（后台线程 → LVGL 主线程），支持传感器数据/日志/AI响应/摄像头状态 |
| **全局类型/声明** | `ui_global.h` | 跨模块共享的类型定义、全局变量和函数声明 |
| **SQLite** | `sqlite3/sqlite3.c/h` | SQLite 3 合并源码（嵌入式数据库，ARM 交叉编译） |
| **mbedTLS** | `mbedtls/` | ARM 交叉编译的 mbedTLS 2.28.8 静态库和头文件（HTTPS 支持） |

### 页面导航

```
LoginPage → MainPage → SettingPage
                ↓           ↑
            DetailPage ─────┘
            DebugPage (长按顶栏进入)
```

- **LoginPage**: 用户名/密码登录和注册（使用 LineEdit 组件）
- **MainPage**: 4 个 Tab 页
  - Tab1 监测：5 组传感器面板（温度+湿度共享面板）
  - Tab2 数据：6 张历史图表
  - Tab3 分析：AI 对话界面（聊天气泡 + 动态选项按钮）
  - Tab4 控制：摄像头预览面板 + 控制按钮（History/Power/Capture）
  - 左侧设备列表和日志
- **SettingPage**: MQTT 配置、Agent 配置（LLM 供应商选择 + API Key）、网络连通性测试（Ping）
- **DetailPage**: 6 类传感器按年月日选择的历史数据折线图
- **DebugPage**: 选择传感器类型、输入单一模拟值、本地更新或上传云端（长按 MainPage 顶栏 `ui_TopBar2` 进入）

### 线程安全模型

后台线程（MQTT、REST API、NTP、AI Agent）不能直接操作 LVGL 对象。所有跨线程 UI 更新通过 `ui_update_queue_t` 中转：
1. 后台线程调用 `safe_device_set_value()`、`safe_add_log()` 或直接 `ui_update_queue_push()` 将消息推入队列
2. 主循环中 `ui_update_queue_process()` 消费队列并安全更新 UI

AI 对话流程：用户点击选项按钮 → 创建后台线程 → `ai_agent_process_message()` 执行 HTTPS 请求和 function calling → 通过 `UI_UPDATE_AGENT_RESPONSE` 推入队列 → 主线程创建聊天气泡和动态按钮。

RPC 命令同理：MQTT 回调将 RPC 消息推入 `rpc_queue_t`，LVGL 定时器 `process_rpc_queue()` 在主线程处理。

### LVGL 定时器体系

所有周期性任务通过 `lv_timer_create()` 注册，在主循环的 `lv_timer_handler()` 中回调：
- `update_time_display` (1s) — 刷新时间标签
- `update_sync_status_display` (500ms) — NTP 同步状态
- `mqtt_heartbeat_callback` (1s) — 每 60s 上报所有开关状态（使用内部状态而非 UI 对象）
- `monitor_mqtt_connection` (1.5s) — MQTT 连接状态变化监控 + 触发 on_mqtt_connected 回调
- `process_rpc_queue` (100ms) — RPC 命令处理
- `check_system_resources` (5ms, 每 60s 打印) — 系统资源诊断

### UI 代码（SquareLine Studio 生成）

`ui/` 下的所有文件由 SquareLine Studio v1.4.2 导出生成。**不应手动修改这些文件来调整布局**——布局修改应在 SquareLine Studio 中完成并重新导出。

以下内容需要在 `main.c` 或 `ui_events.c` 中动态设置（SquareLine 重新导出后会丢失）：
- `ex_custom_style()` 中的 zhunyuan 字体设置
- `lv_dropdown_set_options(ui_ModelSupplier, ...)` 供应商选项更新
- 动态创建的选项按钮和聊天气泡

业务逻辑应通过以下方式接入：
- `ui_events.c/h`：事件回调实现（包含完整的登录/注册、MQTT 配置、Ping 测试、图表更新、AI 对话等业务逻辑）
- `main.c` 中通过 `lv_obj_add_event_cb()` 动态绑定事件回调到已声明的 UI 对象
- `ui/ui.h` 声明了所有可访问的 UI 对象 extern 变量

**LineEdit 组件**：输入框统一使用 SquareLine Studio 的 LineEdit 组件，读取/设置文本需通过子组件：
```c
// 读取
lv_textarea_get_text(ui_comp_get_child(obj, UI_COMP_LINEEDIT_TEXTINPUT));
// 设置
lv_textarea_set_text(ui_comp_get_child(obj, UI_COMP_LINEEDIT_TEXTINPUT), "text");
```
组件定义见 `ui/components/ui_comp_lineedit.h`（`UI_COMP_LINEEDIT_DESC`=1 为描述标签，`UI_COMP_LINEEDIT_TEXTINPUT`=2 为文本输入框）。

**SensorKV 组件**：更新传感器值需手动操作子组件：
```c
lv_obj_t *bar = ui_comp_get_child(kv, UI_COMP_SENSORKV_VALUEBAR);
lv_obj_t *label = ui_comp_get_child(kv, UI_COMP_SENSORKV_VALUELABEL);
lv_bar_set_value(bar, value, LV_ANIM_ON);
// 按比例着色: 低值绿色 → 高值红色
// 见 device_manager.c:device_set_value()
```

**DevicePanelItem 组件**：创建新设备面板使用 `ui_DevicePanelItem_create(parent)`，子组件索引见 `ui/components/ui_comp_devicepanelitem.h`。

## AI Agent 功能

### 供应商支持（6 个，OpenAI 兼容格式）

| 供应商 | 模型 | API 端点 |
|--------|------|----------|
| DeepSeek | deepseek-chat | https://api.deepseek.com/v1/chat/completions |
| DouBao | DouBao-lite | https://ark.cn-beijing.volces.com/api/v3/chat/completions |
| ChatGPT | gpt-3.5-turbo | https://api.openai.com/v1/chat/completions |
| Moonshot | moonshot-v1-8k | https://api.moonshot.cn/v1/chat/completions |
| Zhipu | glm-4-flash | https://open.bigmodel.cn/api/paas/v4/chat/completions |
| Qwen | qwen-turbo | https://dashscope.aliyuncs.com/compatible-mode/v1/chat/completions |

配置键：`agent_api_key`、`agent_supplier`、`agent_model`（均存储在 config.db 中）。

### AI 对话流程

1. 用户点击选项按钮 → `OnAgentCtrlOptBtnClick` 创建后台线程
2. `ai_agent_process_message(message)` 在后台线程运行
3. 构建 OpenAI 请求 JSON（含对话历史 + tools 定义）
4. HTTPS POST（mbedTLS）→ 解析响应
5. 如果 AI 返回 tool_calls：执行对应工具 → 结果加入历史 → 回到步骤 3（最多 5 轮）
6. 最终文本响应：解析 `<<<OPTIONS>>>` 块 → 推入 UI 队列 (`UI_UPDATE_AGENT_RESPONSE`)
7. 主线程处理：创建聊天气泡 + 动态重建选项按钮

### System Prompt 约定

AI 回复末尾必须包含选项 JSON 块：
```
<<<OPTIONS>>>
[{"text":"查询温度","type":"affirmative"},{"text":"不了","type":"negative"}]
<<<END>>>
```
- `text` 限制 4-5 字，`type` 为 affirmative（肯定/继续）或 negative（否定/结束）
- 选项数量 2-5 个，必须包含至少一个 affirmative 和一个 negative

### AI 可调用的工具（Function Calling）

| 工具名 | 功能 | 依赖模块 |
|--------|------|----------|
| `get_sensor_values` | 查询指定/所有传感器当前值 | device_registry |
| `get_historical_data` | 按日期查询历史数据 | sensor_data_manager |
| `get_switch_states` | 查询所有开关状态 | rpc_queue_manager |
| `control_switch` | 控制开关（预留接口） | rpc_queue_manager |
| `get_camera_status` | 查询摄像头状态 | device_registry |
| `list_all_devices` | 列出所有设备 | device_registry |

## 开发注意事项

- **语言标准**: C99（gnu99），`snake_case` 命名，`UPPER_CASE` 枚举/宏
- **头文件保护**: `#ifndef MODULE_H` 模式
- **错误处理**: 函数返回 `bool` 表示成功/失败
- **内存**: 几乎不使用动态内存分配，全局变量为主
- **SQLite**: 配置管理器（`config_manager.c`）和传感器数据管理器（`sensor_data_manager.c`）均使用 SQLite 存储。SQLite 合并源码位于 `sqlite3/` 目录，编译参数 `-DSQLITE_THREADSAFE=0 -DSQLITE_OMIT_LOAD_EXTENSION`。数据库文件：`./config.db`（配置）、`./sensor_data.db`（传感器历史数据）。
- **cJSON**: 用于 JSON 解析/构建（tb_rest_api.c、rpc_queue_manager.c、ai_agent.c、ai_tools.c）
- **MQTT 库**: Eclipse Paho MQTT C 客户端位于 `MQTT/` 目录，非子模块，直接源码编译。使用同步 API + 后台连接线程。
- **MQTT 认证**: 使用网关 Token 认证（Token 作为 MQTT username，密码留空），配置键为 `mqtt_gateway_token`
- **MQTT 连接**: 异步后台线程连接，连接回调由主线程 `monitor_mqtt_connection` 定时器安全触发
- **FreeType**: 交叉编译好的库位于 `freetype_tmp/`，开发板需部署 `libfreetype.so.6` 到 `/lib/`
- **mbedTLS**: ARM 静态库位于 `mbedtls/lib/`，头文件位于 `mbedtls/include/`。编译参数 `-DUSE_MBEDTLS`。证书验证当前为 `MBEDTLS_SSL_VERIFY_NONE`（生产环境应启用）。
- **UI 字体**: 中文渲染依赖 FreeType + `/root/zhunyuan.ttf`。所有动态创建的标签（聊天气泡、选项按钮等）需在代码中手动设置字体。
- **传感器类型** (sensor_type_t): SENSOR_TEMPERATURE(1)/HUMIDITY(2)/LIGHT(3)/DISSOLVED_OXYGEN(4)/PH(5)/TURBIDITY(6)，对应 ThingsBoard 设备 Sensor1-Sensor6
- **传感器面板/图表数值范围**（SensorKV 进度条 = TodayChart = DetailChart Y 轴）:
  - 温度: 0-50 | 湿度: 20-90 | 光照: 0-100 | 溶解氧: 0-50 | PH: 0-14 | 浊度: 0-1000
- **图表设计**: TodayChart（Tab2）和 DetailChart（DetailPage）统一为 25 个数据点（当日 0 点至次日 0 点，每小时一个槽位）。X 轴刻度范围 0-6，共 25 个 tick（6×4+1），主刻度每 4 个（对应 0h/4h/8h/12h/16h/20h/24h）。图表对象命名: `ui_{Sensor}TodayChart` / `ui_{Sensor}DetailChart`，X/Y 轴对象带 `_Xaxis`/`_Yaxis1`/`_Yaxis2` 后缀
- **图表数据插值**: 缺失数据点通过 `fill_invalid_values()` 线性插值填充（最近两个有效点之间按比例计算），无有效点时全部置为 0
- **面板可见性**: `update_sensor_visibility()` 自动隐藏离线且从未收到数据的传感器面板/图表，收到数据后自动显示
- **ThingsBoard RPC**: 开关控制指令方法名为 `setSwitchState`，参数 `{'id': <1-7>, 'state': <bool>}`
- **设备命名**: 7 个开关设备名为 `Switch_01` 到 `Switch_07`
- **Agent 配置**: 供应商选择、API Key 存储在 config.db（键：`agent_api_key`、`agent_supplier`、`agent_model`），由 `ai_agent_load_config()` 读取
- **摄像头功能**: 目前为本地 UI 交互（Power 切换、Capture 时间戳更新、History 占位），不涉及远程画面获取
- **开关 UI 对象**: `ui_Tab4Switch1-7` 在 UI 重构中已移除。开关状态跟踪通过 `rpc_queue_manager.c` 的内部 `g_switch_states` 数组实现。获取开关状态使用 `rpc_get_switch_state(id)`。
- 此项目没有自动化测试框架
