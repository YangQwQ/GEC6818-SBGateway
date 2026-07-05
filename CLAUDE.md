# CLAUDE.md

This file provides guidance to Claude Code (claude.ai/code) when working with code in this repository.

## 项目概述

SBGateway（水产环境感知管理系统）是一个运行在 GEC6818 ARM Linux 开发板上的嵌入式 C 程序。它通过 MQTT 和 REST API 连接 ThingsBoard IoT 平台，管理 8 个虚拟开关和 6 类传感器，集成 AI 分析对话功能，提供基于 LVGL v9.1 的触屏图形界面。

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

**mbedTLS 库**: `prebuilt/mbedtls/` 目录下是交叉编译好的 ARM 静态库（libmbedtls.a, libmbedcrypto.a, libmbedx509.a）和头文件，用于 HTTPS 支持。重新编译需下载 mbedtls-2.28.8 源码，用 cmake 交叉编译安装到 `./prebuilt/mbedtls/`。

**FFmpeg 库**: `prebuilt/ffmpeg/` 目录下是交叉编译好的 ARM 动态库（libavcodec.so.59, libavformat.so.59, libavutil.so.57, libswscale.so.6, libswresample.so.4），用于视频解码。版本 5.1.5，精简编译（仅 H.264/H.265/MPEG4/AAC/MP3）。编译时同时生成 .a 和 .so，Makefile 中使用动态链接。重新编译参考 `tools/video_deploy_note.md`。

**ALSA 库**: `prebuilt/alsa/` 目录下是交叉编译好的 ARM 动态库（libasound.so.2），用于音频输出。版本 1.2.12。链接时需额外加 `-ldl`。Makefile 中使用动态链接。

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
→ http_client_global_init() → tb_rest_init() + tb_rest_start_thread() (检查 feat_rest 开关)
→ mqtt_manager_init() → ui_update_queue_init() → mqtt_start_connection()
→ device_init() → device_refresh_panels_from_db()
→ dev_reg_init() → rpc_load_switch_states() + UI 开关同步 → 绑定开关事件
→ ai_agent_init() → video_player_init()
→ ble_controller_init() (检查 feat_bt 开关)
→ uart_controller_init() (检查 feat_uart 开关)
→ while(1) { lv_timer_handler(); ui_update_queue_process(); check_system_resources(); }
```

**关键点**：
- `lv_io_init()` 使用 Linux framebuffer (`/dev/fb0`) 和 evdev 触摸 (`/dev/input/event0`)
- 字体必须存在 `/root/zhunyuan.ttf`（中文 TrueType 字体），通过 FreeType 渲染
- 配置和数据文件路径为 `./config.db` 和 `./sensor_data.db`（SQLite 数据库文件，相对于运行目录）
- MQTT 连接已改为异步后台线程方式，不再阻塞 UI 线程
- `ex_custom_style()` 中统一设置所有动态创建对象的 zhunyuan 字体（新增组件由 SquareLine Studio 生成时自带字体，不需手动添加）
- `device_refresh_panels_from_db()` 在 `device_init()` 之后调用，从本地 SQLite 中读取每个传感器的最新数据并显示到面板上

### 核心模块

| 模块 | 文件 | 职责 |
|------|------|------|
| **UI** | `ui/` | SquareLine Studio v1.4.2 生成的 LVGL 界面代码 |
| **MQTT 管理** | `src/mqtt_manager.c/h` | Paho MQTT 客户端封装，异步后台连接，conn_lost/stopping 双标志可靠重连，异步发布队列（mutex+cond 链表），设备级主题，传感器数据上传 (`mqtt_publish_sensor_telemetry`) |
| **RPC 队列** | `src/rpc_queue_manager.c/h` | 线程安全的 RPC 命令队列，承接 ThingsBoard 下发的开关控制指令 (`setSwitch`)。内部开关状态跟踪，本地持久化（SQLite 延迟写入），传感器电源查询 |
| **任务调度** | `src/task_scheduler.c/h` | 全局秒级调度器：MQTT 重试倒计时（5s 起指数退避至 60s）+ 立即重连触发 + 设置页连接状态显示 + 消息队列倒计时 + 开关状态延迟持久化 (`rpc_save_switches_if_dirty`) |
| **设备管理** | `src/device_manager.c/h` | 传感器设备管理，SensorKV 组件更新（进度条+标签），面板可见性控制，`device_refresh_panels_from_db()` 统一从本地 DB 刷新面板。`device_time_update()` 中根据开关状态显示"在线/离线/已关闭" |
| **设备注册表** | `src/device_registry.c/h` | 统一设备注册表，管理全部 14 个设备（6 传感器 + 7 开关 + 1 摄像头），提供 JSON 查询接口 |
| **AI Agent** | `src/ai_agent.c/h` | OpenAI 兼容 API 客户端，对话历史管理，function calling 循环，选项解析 |
| **AI 工具** | `src/ai_tools.c/h` | AI function calling 工具定义（传感器查询/历史数据/开关控制/摄像头状态/设备列表） |
| **REST API** | `src/tb_rest_api.c/h` | ThingsBoard REST API 客户端，后台拉取传感器遥测数据，保留 ThingsBoard 返回的真实时间戳写入 SQLite |
| **HTTP 客户端** | `src/http_client.c/h` | 支持 HTTP 和 HTTPS（mbedTLS），原生 socket 实现的轻量客户端（无 libcurl 依赖） |
| **配置管理** | `src/config_manager.c/h` | 基于 SQLite 的配置读写（config 表 key-value 存储），支持 MQTT/REST API/Agent/功能开关四类配置 |
| **传感器数据** | `src/sensor_data_manager.c/h` | 传感器历史数据 SQLite 存储（25 点/天，每小时一个槽位），线性插值填充缺失数据。`update_sensor_data_at_time()` 支持指定日期时间的写入 |
| **时间同步** | `src/sync_time.c/h` | SNTP 协议的 NTP 时间同步 |
| **UI 更新队列** | `src/ui_queue_manager.c/h` | 线程安全的 UI 更新消息队列（后台线程 → LVGL 主线程），支持传感器数据/日志/AI响应/摄像头状态/刷新面板 |
| **全局类型/声明** | `src/ui_global.h` | 跨模块共享的类型定义、全局变量和函数声明 |
| **SQLite** | `lib/sqlite3/sqlite3.c/h` | SQLite 3 合并源码（嵌入式数据库，ARM 交叉编译） |
| **视频播放器** | `src/video_player.c/h` | FFmpeg 解码 + ALSA 音频输出，后台解码线程，支持播放/暂停/变速/倒放/音量/帧获取 |
| **mbedTLS** | `prebuilt/mbedtls/` | ARM 交叉编译的 mbedTLS 2.28.8 静态库和头文件（HTTPS 支持） |
| **FFmpeg** | `prebuilt/ffmpeg/` | ARM 交叉编译的 FFmpeg 5.1.5 静态库和头文件（视频解码） |
| **ALSA** | `prebuilt/alsa/` | ARM 交叉编译的 ALSA 1.2.12 静态库和头文件（音频输出） |
| **蓝牙控制器** | `src/ble_controller.c/h` | 蓝牙串口遥控器（JDY BLE 模块），后台接收线程 + 主线程命令队列。仅支持 JSON 指令格式（不再兼容纯文本），控制视频播放/暂停/变速/切歌/音量 |
| **UART 控制器** | `src/uart_controller.c/h` | USB 转串口传感器数据接收（CH340 模块），后台接收线程 + JSON 深度追踪解析（自动过滤非 JSON 垃圾），仅处理传感器数据消息，接入统一数据管道 |
| **串口协议** | `src/serial_protocol.h` | 统一的串口数据 JSON 协议定义（UART/蓝牙共用）。4 种消息类型：传感器数据上报、视频/开关控制指令、状态心跳、响应。含 inline cJSON 解析/构建函数 |

### 页面导航

```
LoginPage → MainPage → SettingPage
                ↓           ↑
            DetailPage ─────┘
            DebugPage (长按顶栏进入)
            AlbumPage (点击 Tab4 视频预览区进入)
```

- **LoginPage**: 用户名/密码登录和注册（使用 LineEdit 组件）
- **MainPage**: 4 个 Tab 页
  - Tab1 监测：5 组传感器面板（温度+湿度共享面板）+ 6 个传感器电源开关 + 电机电源开关
  - Tab2 数据：6 张历史图表（始终显示当天日期数据，不受 DetailPage 选择影响）
  - Tab3 分析：AI 对话界面（聊天气泡 + 动态选项按钮）
  - Tab4 控制：摄像头预览面板 + 控制按钮（History/Power/Capture）。点击视频预览区 `ui_CamVideoSourceImg` 跳转到 AlbumPage
  - 左侧设备列表和日志（设备关闭时显示"已关闭"）
- **AlbumPage**: 视频播放页面——文件下拉选择（自动扫描 `./video/` 目录）、534x300 视频显示区 `ui_AlbumVideoSourceImg`、播放进度条、速度控制按钮（Forward 升速/Backward 降速）、播放/暂停按钮（"▶"/"||"）、音量滑块
- **SettingPage**: `ui_CfgTabView` 4 个 Tab——MQTT 配置、REST API 配置、Agent 配置（供应商选择 + API Key）、功能开关。右侧为统一的日志输出区 `ui_CfgMsgTextArea`（需在 `ex_custom_style()` 中手动设置字体）。底部统一的"保存配置"按钮 `ui_CfgSaveBtn` 自动检测有变更的部分并执行对应连接测试，结果输出到日志区
- **DetailPage**: 6 类传感器按年月日选择的历史数据折线图（`update_all_charts()` 同时更新 TodayChart 和 DetailChart）
- **DebugPage**: 选择传感器类型（6 种独立：温度/湿度/光照/溶解氧/PH/浊度）、输入模拟值、选择月/日/时间（灵活解析：支持 `1200`/`12:00`/`12;00` 等格式）、本地写入指定时间槽位并刷新图表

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

### 统一数据流（所有数据源 → 本地 DB → 面板刷新）

传感器面板的数据来源有多个（REST API 远程拉取、DebugPage 模拟设置），采用**统一写入本地 DB，再从 DB 刷新面板**的架构：

1. 任何数据源只调用 `update_sensor_data()` 或 `update_sensor_data_at_time()` 写入 SQLite + 内存
2. 写入后触发 `device_refresh_panels_from_db()`（主线程直接调用）或 `safe_refresh_panels()`（后台线程通过 UI 队列 `UI_UPDATE_REFRESH_PANELS` 间接调用）
3. 刷新函数遍历全部传感器，在内存 `sensors[]` 中找每个传感器最新的非 `INVALID_VALUE` 数据点，更新对应 SensorKV 面板的进度条和标签
4. 这样本地数据和远程数据自然合并——DB 中时间最新的数据显示在面板上

关键函数：
- `device_refresh_panels_from_db()` — 主线程中从 DB 刷新所有面板（定义于 `device_manager.c`）
- `safe_refresh_panels()` — 后台线程安全版本，通过 UI 队列 `UI_UPDATE_REFRESH_PANELS` 通知主线程刷新
- `safe_update_charts()` — 后台线程安全版本，通过 UI 队列 `UI_UPDATE_CHART_DATA` 通知主线程调用 `update_all_charts()` 刷新全部图表
- `update_sensor_data_at_time(type, v1, v2, v3, date_str, hour)` — 指定日期时间写入（定义于 `sensor_data_manager.c`）
- REST API worker 线程处理完所有传感器后只调用一次 `safe_refresh_panels()` + `safe_update_charts()`，不在每个传感器单独刷新

### MQTT 异步发布队列

Paho 同步 API 的 `MQTTClient_publish` / `MQTTClient_publishMessage` 是阻塞调用，在 LVGL 定时器回调（主线程）中直接调用会阻塞 UI。解决方案：

- `mqtt_manager.c` 中维护一个 `mqtt_publish_task_t` 链表队列（mutex + cond）
- 后台线程 `publish_worker()` 阻塞在 `pthread_cond_wait`，有任务时出队并执行实际的 `MQTTClient_publish`
- 主线程调用 `publish_enqueue(topic, payload, len, qos, retained)` 仅做 malloc + 链表插入 + signal（微秒级）
- 开关属性上报 (`mqtt_publish_all_switches`) 和 RPC 响应 (`send_rpc_response`) 均通过队列异步发送
- 连接成功后 `publish_worker_start()`，断开前 `publish_worker_stop()` 清空队列

### REST API — ThingsBoard Cloud 遥测数据

**API 端点**（与自部署版完全相同）：

| 用途 | 端点 | 方法 |
|------|------|------|
| 登录获取 JWT | `{server_url}/api/auth/login` | POST |
| 按名称查设备 ID | `{server_url}/api/tenant/devices?deviceName={name}` | GET |
| 获取最新遥测 | `{server_url}/api/plugins/telemetry/DEVICE/{id}/values/timeseries` | GET |

**遥测字段**（全部存在网关设备 `GateWay` 自身，不建子设备以节省 ThingsBoard 免费额度）：

| ThingsBoard 键 | 传感器类型 |
|---------------|-----------|
| `temperature` | SENSOR_TEMPERATURE |
| `humidity` | SENSOR_HUMIDITY |
| `light_intensity` | SENSOR_LIGHT |
| `dissolved_oxygen` | SENSOR_DISSOLVED_OXYGEN |
| `ph` | SENSOR_PH |
| `turbidity` | SENSOR_TURBIDITY |

REST API 每次只查询 GateWay 一个设备，一次响应中包含全部 6 个遥测字段。`/api/plugins/telemetry/DEVICE/{id}/values/timeseries` 仅返回每个字段的**最新值**；历史数据随时间自然累积在本地 SQLite 中。

**时间戳保留**：ThingsBoard 返回的每条数据 `[{"ts": <epoch_ms>, "value": <val>}]` 中的 `ts` 字段会被 `extract_value_and_ts()` 提取，通过 `sensor_telemetry_t` 的每字段 `ts_*` 成员传递，最终用 `update_sensor_data_at_time()` 保存到数据真实产生的日期和小时槽位。不再硬编码为"当前时间"。

**jwt_token 缓冲区**：`tb_rest_config_t.jwt_token[2048]`——HS512 JWT 可达 ~900 字符，必须足够大。

**设备查询**：REST API 通过 `GET /api/tenant/devices?pageSize=50&page=0` 列出所有设备，在列表中按名称查找 `GateWay` 获取设备 ID，再查遥测数据。

**chunked 编码**：ThingsBoard Cloud 返回 `transfer-encoding: chunked`（小写），`http_client.c` 中用三种大小写变体搜索该头并解码。

**认证**：用户名/密码登录获取 JWT token（与网页端登录的租户账号相同），后续请求带 `X-Authorization: Bearer <token>`。Token 过期前 5 分钟自动续期。

**REST API 配置**（存储在 config.db）：

| 配置键 | 默认值 | 说明 |
|--------|--------|------|
| `rest_server_url` | `https://thingsboard.cloud` | ThingsBoard 服务器地址 |
| `rest_username` | 空 | 租户登录用户名（邮箱） |
| `rest_password` | 空 | 租户登录密码 |
| `data_fetch_interval` | `300` | 数据获取间隔（秒） |

**功能开关配置**（存储在 config.db，bool 类型，默认全部为 true）：

| 配置键 | UI Switch | 控制作用 |
|--------|-----------|----------|
| `feat_uart` | `ui_FetchUartSwitch` | USB 串口传感器数据接收（控制 `uart_controller_init()` 是否启动，扫描 `/dev/ttyUSB0~7`，波特率 115200） |
| `feat_bt` | `ui_FetchBTSwitch` | 蓝牙串口数据收发（控制 `ble_controller_init()` 是否启动） |
| `feat_rest` | `ui_FetchRestSwitch` | REST API 定时获取传感器数据（控制 `tb_rest_start_thread()` 是否启动） |
| `feat_rpc` | `ui_FetchRPCSwitch` | 远程控制——MainPage Tab4（控制）标签页可见性 + 开关属性 MQTT 同步 |
| `feat_upload` | `ui_FetchUploadSwitch` | MQTT 直接上传传感器数据（已实现，非 REST 来源数据更新时触发） |
| `feat_agent` | `ui_FetchAgentSwitch` | AI 功能——MainPage Tab3（分析）标签页可见性 |

功能开关在 `LoginConfirmBtnClick()` 登录成功后通过 `load_feature_toggles()` 加载并设置 UI switch 状态，同时调用 `apply_feature_toggles()` 控制标签页可见性。保存配置时通过 `save_feature_toggles()` 写入并根据开关状态启停对应模块（如 REST API 的 `tb_rest_start_thread()` / `tb_rest_stop_thread()`）。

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
| `get_switch_states` | 查询 8 个虚拟开关状态 | rpc_queue_manager |
| `control_switch` | 控制开关（支持中文名或键名匹配） | rpc_queue_manager |
| `get_camera_status` | 查询摄像头状态 | device_registry |
| `list_all_devices` | 列出所有设备 | device_registry |

## ThingsBoard RPC 远程开关配置

SBGateway 订阅 MQTT 主题 `v1/devices/me/rpc/request/+` 接收 ThingsBoard 下发的 RPC 指令。

### RPC 协议

| 字段 | 类型 | 说明 |
|------|------|------|
| `method` | string | 固定为 `setSwitch` |
| `params.switch` | string | 开关键名（见下方对照表） |
| `params.value` | bool | `true`=开，`false`=关 |

**JSON 格式**（ThingsBoard 实际发送的 payload）：

```json
{
  "method": "setSwitch",
  "params": {
    "switch": "motor_power",
    "value": true
  }
}
```

### 8 个开关键名对照表

| 索引 | 键名 (`switch`) | 中文名 | 对应 UI 对象 |
|------|----------------|--------|-------------|
| 0 | `motor_power` | 电机电源 | `ui_MotorPowerSwitch` |
| 1 | `camera_power` | 摄像头电源 | `ui_CamPowerBtn` (按钮) |
| 2 | `temp_sensor_power` | 温度传感器 | `ui_TempSensorSwitch` |
| 3 | `humidity_sensor_power` | 湿度传感器 | `ui_HumiSensorSwitch` |
| 4 | `light_sensor_power` | 光照传感器 | `ui_LightSensorSwitch` |
| 5 | `do_sensor_power` | 溶解氧传感器 | `ui_OxygenSensorSwitch` |
| 6 | `ph_sensor_power` | PH传感器 | `ui_PHSensorSwitch` |
| 7 | `turbidity_sensor_power` | 浊度传感器 | `ui_TurbiditySensorSwitch` |

### ThingsBoard Dashboard 配置步骤

**前提**：SBGateway 已通过 MQTT 连接 GateWay 设备，连接状态正常。

**步骤 1 — 创建仪表板**：ThingsBoard → "仪表板" → 新建或打开已有仪表板 → 点击右上角铅笔图标进入编辑模式。

**步骤 2 — 添加开关 Widget**：点击 "添加新的部件" → 选择 "Control widgets" 类别 → 拖入 **Switch**（或 Round Switch）到仪表板。

**步骤 3 — 配置 RPC 调用**：在 Widget 配置面板中：

| 配置项 | 值 | 说明 |
|--------|-----|------|
| **Target device** | 选择 `GateWay` | 必须选网关设备本身 |
| **Method** | `setSwitch` | RPC 方法名，区分大小写 |
| **Params** | 见下方 | 每行一个开关的 key |

Params 格式（ThingsBoard 使用 `${attributeKey}` 语法引用 widget 的 attribute）：

```
{"switch":"motor_power","value":${value}}
```

或者用 ThingsBoard 的 key-value 部件属性方式：
1. Widget 设置 → Advanced → "Use key-value attributes"
2. 添加 attribute: `switch` = `motor_power`（静态值）
3. 在 Params 中使用 `{"switch":"motor_power","value":${value}}`

**推荐做法**：每个开关单独一个 Widget，params 直接写死对应 key：

```
# Widget 1 — 电机电源
Params: {"switch":"motor_power","value":${value}}

# Widget 2 — 温度传感器
Params: {"switch":"temp_sensor_power","value":${value}}

# ... 依此类推
```

**步骤 4 — 保存**：点击 "Apply" 保存 Widget 配置 → 点击仪表板右上角保存按钮。

### RPC 处理流程（程序内部）

```
MQTT 订阅 v1/devices/me/rpc/request/+
    ↓ 收到消息
mqtt_handle_rpc_message(topic, payload)
    ↓ 解析 JSON → method + params
parse_json_rpc_message() → switch_key + value
    ↓ 入队（mutex 保护）
enqueue_rpc_message(switch_key, value)
    ↓ 主线程 100ms 定时器
process_rpc_queue()
    ↓ 更新内部状态 + 持久化
update_switch_by_rpc(switch_key, value)
    → g_switch_states[index] = value
    → g_switch_dirty = true（延迟写 SQLite）
    → 日志通知
```

### 开关属性上报

程序每 60 秒自动上报所有开关状态到 `v1/devices/me/attributes`：

```json
{"motor_power":false,"camera_power":false,"temp_sensor_power":true,...}
```

本地切换时也会立即通过 MQTT 异步队列上报，云端状态保持同步。

### 传感器断电效果

当传感器电源开关关闭时：
- 设备列表中该传感器状态显示 **"已关闭"**（替代"在线/离线"）
- MQTT 数据上传不受影响（C 程序内部仍可接收数据）
- 状态持久化到 `config.db`，重启后恢复

## 开发注意事项

- **语言标准**: C99（gnu99），`snake_case` 命名，`UPPER_CASE` 枚举/宏
- **头文件保护**: `#ifndef MODULE_H` 模式
- **错误处理**: 函数返回 `bool` 表示成功/失败
- **内存**: 几乎不使用动态内存分配，全局变量为主
- **SQLite**: 配置管理器（`config_manager.c`）和传感器数据管理器（`sensor_data_manager.c`）均使用 SQLite 存储。SQLite 合并源码位于 `lib/sqlite3/` 目录，编译参数 `-DSQLITE_THREADSAFE=0 -DSQLITE_OMIT_LOAD_EXTENSION`。数据库文件：`./config.db`（配置）、`./sensor_data.db`（传感器历史数据）。
- **cJSON**: 用于 JSON 解析/构建（tb_rest_api.c、rpc_queue_manager.c、ai_agent.c、ai_tools.c）
- **MQTT 库**: Eclipse Paho MQTT C 客户端位于 `lib/MQTT/` 目录，非子模块，直接源码编译。使用同步 API + 后台连接线程。
- **MQTT 认证**: 使用设备 Token 认证（Token 作为 MQTT username，密码留空）。使用 Device 级 MQTT 主题 (`v1/devices/me/...`)，配置键为 `mqtt_gateway_token`
- **MQTT 连接管理**: `mqtt_context_t` 中含 `conn_lost`（Paho 内部判定断线）和 `stopping`（主动停止）标志。`mqtt_reconnect_now()` 检测 `conn_lost=true` 时跳过 `MQTTClient_disconnect`（已断线，调了会卡死），直接销毁重建。`mqtt_start_connection()` 创建新连接前自动清理残留旧 client 对象。重试间隔 5s 起，指数退避至 60s 上限。`save_feature_toggles()` 中 RPC/Upload 开关从关→开时触发 `scheduler_trigger_mqtt_reconnect()` 立即重连。
- **MQTT 客户端 ID**: 默认 `GW_<PID>`，手动配置时追加 `_<PID>` 后缀，避免多实例冲突。Python 模拟器不连 MQTT，走 HTTP REST API。
- **外部设备数据上传**: Python 模拟器 (`tools/simulate_sensors.py`) 使用裸 socket + SSL 实现 HTTP POST 到 `/api/v1/{token}/telemetry`。ESP8266 等设备照此模式用 `WiFiClientSecure` + `client.print()` 实现，脚本顶部有完整 Arduino 参考代码。
- **MQTT 连接**: 异步后台线程连接，连接回调由主线程 `monitor_mqtt_connection` 定时器安全触发。程序与模拟器共用 GateWay token（不同 Client ID），不冲突
- **FreeType**: 交叉编译好的库位于 `prebuilt/freetype/`，开发板需部署 `libfreetype.so.6` 到 `/lib/`
- **FFmpeg**: ARM 静态库位于 `prebuilt/ffmpeg/lib/`，头文件位于 `prebuilt/ffmpeg/include/`。编译标志 `-I./prebuilt/ffmpeg/include -D__STDC_CONSTANT_MACROS`，链接标志 `-lavcodec -lavformat -lavutil -lswscale -lswresample`（`--start-group` 包裹）。启用解码器：h264/hevc/mpeg4/mpeg2video/mpeg1video/mjpeg/aac/mp3/ac3/flac/pcm_s16le
- **ALSA**: ARM 静态库位于 `prebuilt/alsa/lib/`，头文件位于 `prebuilt/alsa/include/`。链接标志 `-lasound -ldl`。开发板内核需有 ALSA 驱动（`/dev/snd/` 设备节点）
- **mbedTLS**: ARM 静态库位于 `prebuilt/mbedtls/lib/`，头文件位于 `prebuilt/mbedtls/include/`。编译参数 `-DUSE_MBEDTLS`。证书验证当前为 `MBEDTLS_SSL_VERIFY_NONE`（生产环境应启用）。
- **UI 字体**: 中文渲染依赖 FreeType + `/root/zhunyuan.ttf`。所有动态创建的标签（聊天气泡、选项按钮等）需在代码中手动设置字体。
- **传感器类型** (sensor_type_t): 从 `None=0` 开始，SENSOR_TEMPERATURE(1)/HUMIDITY(2)/LIGHT(3)/DISSOLVED_OXYGEN(4)/PH(5)/TURBIDITY(6)，对应 ThingsBoard 设备 Sensor1-Sensor6。DebugPage 设备下拉框索引+1 直接映射 sensor_type_t
- **`update_all_charts()`** 同时更新 Tab2 的 6 个 TodayChart 和 DetailPage 的 6 个 DetailChart。主页 TodayChart 始终使用当前日期 (`time()` + `localtime()`)，DetailPage DetailChart 使用下拉框选中日期。DetailPage 日期变更时通过 `OnDetailDayChange` → `update_all_charts()` 联动刷新
- **传感器面板/图表数值范围**（SensorKV 进度条 = TodayChart = DetailChart Y 轴）:
  - 温度: 0-50 | 湿度: 20-90 | 光照: 0-100 | 溶解氧: 0-50 | PH: 0-14 | 浊度: 0-1000
- **图表设计**: TodayChart（Tab2）和 DetailChart（DetailPage）统一为 25 个数据点（当日 0 点至次日 0 点，每小时一个槽位）。X 轴刻度范围 0-6，共 25 个 tick（6×4+1），主刻度每 4 个（对应 0h/4h/8h/12h/16h/20h/24h）。图表对象命名: `ui_{Sensor}TodayChart` / `ui_{Sensor}DetailChart`，X/Y 轴对象带 `_Xaxis`/`_Yaxis1`/`_Yaxis2` 后缀
- **图表数据插值**: 缺失数据点通过 `fill_invalid_values()` 线性插值填充（最近两个有效点之间按比例计算），无有效点时全部置为 0
- **面板可见性**: `update_sensor_visibility()` 自动隐藏离线且从未收到数据的传感器面板/图表，收到数据后自动显示
- **ThingsBoard RPC**: 开关控制指令通过 Device RPC 下发（订阅 `v1/devices/me/rpc/request/+`）。方法名 `setSwitch`，参数 `{"switch":"<key>","value":<bool>}`。详见下方 [ThingsBoard RPC 远程开关配置](#thingsboard-rpc-远程开关配置) 章节。
- **虚拟开关**: 8 个虚拟开关作为网关自身属性管理（不再创建 ThingsBoard 子设备）。开关定义见 `src/ui_global.h` 的 `g_switch_defs[]` 表。MQTT 属性发布为扁平 JSON：`{"motor_power":false,...}`，通过 `v1/devices/me/attributes` 主题上报。状态内存数组 `g_switch_states[8]` + SQLite 延迟持久化（`config_save` 为 no-op，写入由 scheduler 检查 dirty 标志每秒执行）
- **Agent 配置**: 供应商选择、API Key 存储在 config.db（键：`agent_api_key`、`agent_supplier`、`agent_model`），由 `ai_agent_load_config()` 读取
- **REST API 配置**: 服务器地址、用户名、密码、获取间隔存储在 config.db（键：`rest_server_url`、`rest_username`、`rest_password`、`data_fetch_interval`）
- **MQTT 配置**: 服务器、端口、网关ID、Token、Topic 存储在 config.db（键：`mqtt_server`、`mqtt_port`、`mqtt_gateway_id`、`mqtt_gateway_token`、`mqtt_topic`）
- **SettingPage 配置面板**: 使用 `ui_CfgTabView`（lv_tabview），包含 4 个 Tab：MQTT、REST、Agent、功能。底部统一的"保存配置"按钮 `ui_CfgSaveBtn` 触发 `OnSaveCfgBtnClick()`：
  - `detect_config_changes()` 逐字段比较 UI 输入值与 config.db 存储值，返回位掩码（`CFG_CHANGED_MQTT | CFG_CHANGED_REST | CFG_CHANGED_AGENT | CFG_CHANGED_FEAT`）
  - 仅保存有变更的部分，未变更的部分跳过
  - 保存后自动对变更部分执行连接测试（后台线程，结果异步输出到 `ui_CfgMsgTextArea`）
  - 日志辅助函数 `cfg_msg_append()` / `cfg_msg_clear()` 操作 `ui_CfgMsgTextArea`
- **摄像头功能**: 目前为本地 UI 交互（Power 切换、Capture 时间戳更新、History 占位），不涉及远程画面获取
- **视频播放功能**: 通过 `video_player.c/h` 模块实现。FFmpeg 软解 + ALSA 音频。支持播放/暂停、速度控制（0.5x/1x/2x/4x 正向，-1x 正常速度倒放）、拖动 seek、音量调节。输出格式 BGR24 → LVGL `LV_COLOR_FORMAT_RGB888`（ARM 上避免使用 `AV_PIX_FMT_BGRA`，其 C 回退路径有对齐 bug）。两个 LVGL 定时器：帧刷新（30ms）和进度条更新（200ms）。速度 ≠ 1x 时自动静音。ALSA 使用 `plughw:0,0` 直接指定 I2S 声卡。倒放使用 seek-back + 重解码方式，有 300 包搜索上限 + fallback 防止死循环。`av_read_frame` 阻塞通过 `interrupt_callback` 中断。
- **开关 UI 对象**: Tab1 监测页有 7 个电源开关——`ui_MotorPowerSwitch`(电机) + 6 个传感器开关（`ui_TempSensorSwitch` / `ui_HumiSensorSwitch` / `ui_LightSensorSwitch` / `ui_OxygenSensorSwitch` / `ui_PHSensorSwitch` / `ui_TurbiditySensorSwitch`）。所有开关通过 `lv_obj_add_event_cb(sw, OnSensorPowerSwitch, LV_EVENT_VALUE_CHANGED, (void *)(intptr_t)sw_idx)` 绑定到同一回调，`user_data` 传递 `g_switch_defs` 索引。开关状态内存数组 `g_switch_states[SWITCH_COUNT]`，API: `rpc_get_switch_state_by_key(key)` / `rpc_get_switch_state_by_index(index)` / `rpc_set_switch_state(idx, state)` / `rpc_is_sensor_powered_on(type)`。
- **视频播放 UI 对象**: `ui_CamVideoSourceImg`（Tab4 视频预览区，点击进入 AlbumPage）、`ui_AlbumVideoSourceImg`（播放画面，534x300）、`ui_AlbumProgressSlider`（进度条）、`ui_AlbumVolumnSlider`（音量条）、`ui_AlbumVideoFilesDropdown`（文件选择下拉框）、`ui_AlbumOptPlayBtn`（播放/暂停，"▶"/"||"）、`ui_AlbumOptBackwardBtn`（降速）、`ui_AlbumOptForwardBtn`（升速）。视频事件处理在 `ui_events.c` 末尾 `视频播放事件` 区域。
- **FFmpeg/ALSA 交叉编译**: 详见 `tools/video_deploy_note.md`
- **蓝牙遥控器** (`ble_controller.c/h`): JDY 系列 BLE 串口模块，设备路径 `BLE_SERIAL_DEVICE` (`/dev/ttySAC1`)，默认波特率 9600。初始化时发送 AT 指令配置名称 `AC-Ciallo` 和配对码 `0721`，并尝试 `AT+BAUD8` 切换到 115200（保存 Flash 永久生效）。**AT 仅尝试一次**（串口直连，失败=手机已连处于透传模式，不重试）。后台接收线程 256 字节块读取串口，通过 JSON `{}` 深度追踪分割消息（不依赖 `\r`/`\n`）。深度异常恢复：`{` 前不是 `:` 说明前面消息缺 `}` → 丢旧数据重新开始。推入命令队列（mutex 保护），LVGL 定时器（100ms）消费队列。连接判定：10 秒内有数据视为已连接。线程异常退出后定时器自动恢复。仅支持 JSON，不兼容纯文本。
  - **JSON 视频指令**: `{"type":"ctrl","target":"video","cmd":"play"}` — cmd 支持 play/pause/stop/next/prev/forward/backward/seek_fwd/seek_back/vol_up/vol_down/vol/seek
  - **JSON 传感器数据**: `{"type":"data","ts":...,"values":{"temperature":25.5,...}}` — 直接调用 `update_sensor_data()` 写入 DB 并 `safe_refresh_panels()` + `safe_update_charts()`
- **UART 控制器** (`uart_controller.c/h`): USB 转串口传感器数据接收（CH340 模块），波特率 115200（8N1 原始模式）。**自动扫描** `/dev/ttyUSB0~7` 端口（初始化时 + 断开重连时），优先复用上次成功的设备路径。**无 AT 配置**（纯串口，非 BLE 模块），后台接收线程使用与 BLE 相同的 JSON `{}` 深度追踪算法分割消息并过滤非 JSON 垃圾（如 MCU 调试输出）。**仅处理传感器数据**（`SP_MSG_DATA`），控制/状态/响应消息仅打日志忽略。**USB 断开/换口自动恢复**：接收线程连续读错误 ≥10 次后退出 → LVGL 定时器检测到线程死亡 → 重新扫描所有 ttyUSB 端口 → 找到设备后自动重连（2 秒冷却间隔避免高频扫描）。数据通过 `sp_parse_sensor_data()` → `update_sensor_data()` → `safe_refresh_panels()` + `safe_update_charts()` 接入统一数据管道。功能开关 `feat_uart` 控制启停，支持运行时开关。
- **串口协议** (`serial_protocol.h`): 统一的 JSON 数据协议头文件，定义 4 种消息类型（`SP_MSG_DATA`/`SP_MSG_CTRL`/`SP_MSG_STATUS`/`SP_MSG_RESP`）和全部 inline 解析/构建函数。`ble_controller.c` 和 `uart_controller.c` 共用此协议。依赖 cJSON。
- **cJSON include 路径**: 项目中混用 `"cjson/cJSON.h"`、`<cjson/cJSON.h>`、`"cjson/cJSON.h"` 三种写法。Makefile 同时设置了 `-I.` 和 `-I./lib` 和 `-I./lib/cjson`，均可正常解析。新文件统一使用 `"cjson/cJSON.h"`。
- 此项目没有自动化测试框架
