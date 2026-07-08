# 水产环境感知管理系统 (SBGateway)

运行在 GEC6818 ARM Linux 开发板上的嵌入式 C 程序，集成 MQTT 物联网通信、REST API 数据同步、AI 智能对话、视频播放和 LVGL 触屏图形界面。

## 项目架构

```
SBGateway/
├── src/                       # 应用源码
│   ├── main.c                 # 程序入口，初始化流程，主循环
│   ├── video_player.c/h       # 视频播放器：FFmpeg 解码 + ALSA 音频
│   ├── ble_controller.c/h     # 蓝牙遥控器：JDY BLE 串口模块驱动
│   ├── uart_controller.c/h    # UART 控制器：USB 转串口传感器数据接收（CH340）
│   ├── serial_protocol.h      # 统一串口 JSON 数据协议（UART/蓝牙共用）
│   ├── ai_agent.c/h           # AI 对话：OpenAI 兼容 API + function calling
│   ├── ai_tools.c/h           # AI 工具定义：传感器查询/开关控制/历史数据
│   ├── http_client.c/h        # HTTP/HTTPS 客户端（mbedTLS，无 libcurl 依赖）
│   ├── mqtt_manager.c/h       # MQTT 管理：Paho 封装 + 异步发布队列
│   ├── rpc_queue_manager.c/h  # RPC 命令队列：ThingsBoard 开关控制
│   ├── tb_rest_api.c/h        # REST API：ThingsBoard 遥测数据拉取
│   ├── device_manager.c/h     # 设备管理：传感器面板刷新/可见性
│   ├── device_registry.c/h    # 设备注册表：统一查询接口（14 个设备）
│   ├── config_manager.c/h     # 配置管理：SQLite key-value 存储
│   ├── sensor_data_manager.c/h# 传感器数据：SQLite 历史存储 + 插值
│   ├── sync_time.c/h          # NTP 时间同步（SNTP 协议）
│   ├── task_scheduler.c/h     # 全局秒级调度器：MQTT 重连 + 状态显示
│   ├── ui_queue_manager.c/h   # UI 更新队列：后台线程 → LVGL 主线程
│   ├── ui_global.h            # 全局类型定义与跨模块声明
│   └── lv_conf.h              # LVGL 配置（32bpp, 1024x600, FreeType）
│
├── ui/                        # SquareLine Studio v1.4.2 生成的 LVGL 界面
│   ├── ui.h / ui.c            # UI 对象声明 + 事件分派器
│   ├── ui_events.c/h          # 业务事件回调实现
│   ├── screens/               # 6 个页面初始化
│   │   ├── ui_LoginPage.c
│   │   ├── ui_MainPage.c      # 主界面（4 个 Tab）
│   │   ├── ui_SettingPage.c   # 配置面板（MQTT/REST/Agent）
│   │   ├── ui_DetailPage.c    # 历史图表
│   │   ├── ui_DebugPage.c     # 调试面板
│   │   └── ui_AlbumPage.c     # 视频播放页
│   ├── components/            # 自定义复合组件（LineEdit/SensorKV/DevicePanelItem）
│   ├── images/                # 图片资源
│   └── fonts/                 # 字体资源
│
├── lib/                       # 源码级第三方库
│   ├── lvgl/                  # LVGL v9.0.1 图形库
│   ├── MQTT/                  # Eclipse Paho MQTT C 客户端
│   ├── sqlite3/               # SQLite 3 合并源码
│   └── cjson/                 # cJSON 轻量 JSON 解析器
│
├── prebuilt/                  # ARM 交叉编译库
│   ├── mbedtls/               # mbedTLS 2.28.8（HTTPS）
│   ├── ffmpeg/                # FFmpeg 5.1.5（视频解码）
│   ├── alsa/                  # ALSA 1.2.12（音频输出）
│   └── freetype/              # FreeType（字体渲染）
│
├── assets/                    # 静态资源
│   └── zhunyuan.ttf           # 中文字体（准圆）
│
├── Makefile                   # ARM 交叉编译（主力构建）
├── CMakeLists.txt             # PC 桌面构建（SDL2 模拟，仅开发调试用）
│
└── tools/
    ├── video_deploy_note.md   # FFmpeg/ALSA 交叉编译与部署说明
    ├── simulate_sensors.py    # ThingsBoard 传感器数据模拟器（HTTP REST API）
    ├── test_dual_connection.py # MQTT 双连接诊断工具
    └── setup_arm_ssh.sh       # SSH 免密连接一键配置
```

### 页面导航

```
LoginPage → MainPage ─┬→ SettingPage
                  ↓    ↑
              DetailPage
              DebugPage (长按顶栏)
              AlbumPage (点击 Tab4 视频预览区)
```

| 页面 | 说明 |
|------|------|
| **LoginPage** | 用户名/密码登录和注册 |
| **MainPage** | 4 Tab：监测（传感器面板 + 7 个电源开关）/ 数据（6 图表，始终当天日期）/ 分析（AI 对话）/ 控制（摄像头+视频入口） |
| **SettingPage** | MQTT / REST API / Agent / 功能开关 四组配置面板（TabView），统一保存按钮自动检测变更并执行连接测试 |
| **DetailPage** | 6 类传感器按年月日选择的历史折线图 |
| **DebugPage** | 模拟传感器数据写入，灵活的时间格式解析 |
| **AlbumPage** | 视频文件选择、播放/暂停、速度控制、进度/音量调节 |

### 线程安全模型

```
后台线程                      UI 更新队列               LVGL 主线程
─────────                    ────────────              ───────────
MQTT 回调 ──→ RPC 队列 ──→  process_rpc_queue() ──→  开关状态更新
REST API  ──→ safe_add_log() ──→ UI_UPDATE_LOG ──→   日志显示
AI Agent  ──→ UI_UPDATE_AGENT ──→ 消息队列 ──────→   聊天气泡创建
视频解码  ──→ 帧缓冲 (mutex) ←── video_frame_update_cb ←  lv_image 刷新
```

- 后台线程**不能直接操作 LVGL 对象**
- 跨线程通信：传感器/日志/AI 响应走 `ui_update_queue`，视频帧走直接 mutex 保护的帧缓冲
- 30ms 定时器轮询视频帧，200ms 定时器更新进度条

### 核心模块

| 模块 | 职责 |
|------|------|
| **video_player** | FFmpeg 软解 + ALSA 音频，后台解码线程。播放/暂停、变速（0.5x/1x/2x/4x）、-1x 倒放、seek、音量 |
| **ai_agent** | OpenAI 兼容 API，6 供应商，对话历史，function calling 循环（最多 5 轮） |
| **mqtt_manager** | Paho 封装，异步后台连接，发布队列（mutex+cond 链表）。Device 级 MQTT 主题 (`v1/devices/me/...`)，开关属性上报、RPC 接收 |
| **tb_rest_api** | ThingsBoard REST 客户端，JWT 认证，后台定时拉取传感器遥测数据 |
| **ble_controller** | JDY BLE 模块，AT 配置 + 串口接收线程，JSON-only 指令，控制视频播放 |
| **uart_controller** | USB 转串口（CH340）传感器数据接收，JSON 深度追踪过滤垃圾，仅处理传感器数据 |
| **serial_protocol** | 统一串口 JSON 协议（inline 函数），传感器数据/视频控制/开关控制/心跳 4 种消息类型 |
| **sensor_data_manager** | SQLite 历史存储，25 点/天（每小时槽位），线性插值填充 |
| **config_manager** | SQLite key-value 配置（MQTT/REST/Agent 三类） |
| **http_client** | 原生 socket + mbedTLS，HTTP/HTTPS 轻量客户端 |

### 虚拟开关

8 个虚拟开关作为网关自身属性管理（不再创建 ThingsBoard 子设备）：

| 属性 Key | 中文名 | 说明 |
|----------|--------|------|
| `motor_power` | 电机电源 | 总电机电源控制 |
| `camera_power` | 摄像头电源 | 摄像头供电 |
| `temp_sensor_power` | 温度传感器 | 温度传感器开关 |
| `humidity_sensor_power` | 湿度传感器 | 湿度传感器开关 |
| `light_sensor_power` | 光照传感器 | 光照传感器开关 |
| `do_sensor_power` | 溶解氧传感器 | 溶解氧传感器开关 |
| `ph_sensor_power` | PH传感器 | PH 传感器开关 |
| `turbidity_sensor_power` | 浊度传感器 | 浊度传感器开关 |

开关状态通过 `v1/devices/me/attributes` 发布为扁平 JSON：`{"motor_power":false,"camera_power":false,...}`。
RPC 指令通过 `v1/devices/me/rpc/request/+` 接收，格式为 `{"method":"setSwitch","params":{"switch":"<key>","value":<bool>}}`。

## 界面展示

### 登录与注册

| 登录界面 | 注册错误提示 |
|:---:|:---:|
| ![登录界面](docs/img/插图7-1-登录界面.jpg) | ![注册错误窗口](docs/img/插图7-2-注册时的错误窗口展示.jpg) |

### 主界面（MainPage）

**Tab1 — 监测**：6 类传感器面板（进度条 + 数值）+ 7 个设备电源开关 + 左侧设备状态列表

![Tab1 监测](docs/img/插图8-Tab1.jpg)

**Tab2 — 数据**：6 类传感器历史折线图（全天 24 小时，每小时一个数据点）

![Tab2 数据](docs/img/插图9-Tab2.jpg)

**Tab3 — 分析**：AI 智能对话界面，聊天气泡 + 动态选项按钮，支持 function calling

![Tab3 分析](docs/img/插图10-Tab3.jpg)

**Tab4 — 控制**：摄像头预览面板 + 控制按钮（History/Power/Capture），点击视频预览区进入视频播放

![Tab4 控制](docs/img/插图11-Tab4.jpg)

### 设置页面（SettingPage）

| MQTT 配置 | REST API 配置 |
|:---:|:---:|
| ![MQTT 配置](docs/img/插图12-1-Mqtt.jpg) | ![REST API 配置](docs/img/插图12-2-Rest.jpg) |

| Agent 配置 | 功能开关 |
|:---:|:---:|
| ![Agent 配置](docs/img/插图12-3-Agent.jpg) | ![功能开关](docs/img/插图12-4-功能开关.jpg) |

### 详情与调试

| 历史详情页 | 调试页面 |
|:---:|:---:|
| ![详情页面](docs/img/插图13-详情页面.jpg) | ![调试页面](docs/img/插图14-调试页面.jpg) |

按年月日选择传感器历史数据折线图，支持灵活的时间格式解析和模拟数据写入。

### 视频播放页面

![视频播放页面](docs/img/插图15-视频播放页面.jpg)

视频文件选择、播放/暂停、速度控制（-1x/0.5x/1x/2x/4x）、进度条拖动 seek、音量调节。

### 硬件接线图
- 串口连接开发板是可选行为，也可以让其它的开发板自己上传数据
![硬件接线图](docs/img/插图4-硬件完整接线图.jpg)

| 端到端数据流 | ThingsBoard 仪表盘 |
|:---:|:---:|
| ![端到端数据流图](docs/img/插图16-端到端数据流图.png) | ![ThingsBoard仪表盘](docs/img/插图17-Thingsboard仪表盘.png) |

## 开发环境配置

### 交叉编译器

交叉编译器位于 `/usr/local/arm/5.4.0/`（Buildroot 2016.11, GCC 5.4.0）。

需确保 `~/.bashrc` 中配置了：

```bash
export PATH=/usr/local/arm/5.4.0/usr/bin:$PATH
export LD_LIBRARY_PATH=/usr/local/arm/5.4.0/usr/lib:$LD_LIBRARY_PATH
```

### SSH 免密连接（一键配置）

```bash
./tools/setup_arm_ssh.sh
```

### 编译与部署

```bash
make              # 编译到 ./build/bin/main
make send         # 编译并 scp 到 root@192.168.137.2（自动 kill 旧进程）
make run          # 编译、发送、启动
make clean        # 删除 ./build/
```

### 开发板依赖

首次部署时需拷贝以下文件：

```bash
# FreeType 动态库
scp -O prebuilt/freetype/lib/libfreetype.so.6 prebuilt/freetype/lib/libfreetype.so.6.18.3 root@192.168.137.2:/lib/

# 字体文件
scp -O assets/zhunyuan.ttf root@192.168.137.2:/root/

# 视频测试文件
ssh root@192.168.137.2 "mkdir -p /root/video"
scp -O your_video.mp4 root@192.168.137.2:/root/video/
```

### 预编译库

以下库已交叉编译为 ARM 静态库，不需要重新编译（除非修改了编译选项）：

| 库 | 版本 | 路径 | 用途 |
|----|------|------|------|
| mbedTLS | 2.28.8 | `prebuilt/mbedtls/` | HTTPS/TLS |
| FFmpeg | 5.1.5 | `prebuilt/ffmpeg/` | 视频解码 (H.264/H.265/MPEG4/AAC/MP3) |
| ALSA | 1.2.12 | `prebuilt/alsa/` | 音频输出 |
| FreeType | — | `prebuilt/freetype/` | 字体渲染 |

> `prebuilt/alsa/` 和 `prebuilt/ffmpeg/` 已加入 `.gitignore`（体积较大），`prebuilt/mbedtls/` 和 `prebuilt/freetype/` 保持版本控制。重新编译方法见各库目录下的说明和 `tools/video_deploy_note.md`。

## 使用说明

### 界面概览

主界面包含 4 个标签页：

| 标签 | 功能 |
|------|------|
| 监测 | 温度/湿度/光照/溶解氧/PH/浊度 传感器面板 + 7 个设备电源开关（电机+6传感器） |
| 数据 | 6 类传感器历史数据折线图（始终显示当天日期） |
| 分析 | AI 智能对话（聊天气泡 + 动态选项按钮） |
| 控制 | 摄像头预览 + History/Power/Capture 按钮。点击视频预览区进入视频播放页 |

### 视频播放

1. 进入控制标签页，点击视频预览区域进入 AlbumPage
2. 下拉框自动显示 `/root/video/` 目录下的视频文件，默认选中第一个
3. 按钮功能：
   - **▶ / ||** — 播放/暂停
   - **<<-** — 降速一档（4x → 2x → 1x → 0.5x → -1x）
   - **->>** — 升速一档（-1x → 0.5x → 1x → 2x → 4x）
4. 进度条拖动 seek，音量条调节音量
5. 倍速标签 `AlbumPlaybackRateLabel` 显示当前速度

**推荐视频格式**：H.264 + AAC, MP4 容器, ≤720p, ≤30fps

```bash
# 转换命令（板子性能最优）
ffmpeg -i input.mp4 \
  -vf "scale=534:300:force_original_aspect_ratio=decrease,pad=534:300:(ow-iw)/2:(oh-ih)/2" \
  -c:v libx264 -profile:v baseline -level 3.0 -preset fast -crf 26 -r 20 -pix_fmt yuv420p \
  -c:a aac -b:a 64k -ar 22050 -ac 1 -movflags +faststart \
  output.mp4
```

### 配置说明

- **MQTT**：服务器端需部署 ThingsBoard，创建网关设备，认证方式为 MQTT Basic + 访问令牌（Token）
- **AI**：设置页面中配置 Agent 供应商和 API Key，保存后自动连接生成操作选项
  - DeepSeek / DouBao / ChatGPT / Moonshot / Zhipu (GLM) / Qwen (通义千问)
- **调试**：主界面长按顶栏进入调试页面，可模拟传感器数据

### ThingsBoard Cloud 配置

系统在 ThingsBoard Cloud 中需要**一个网关设备 `GateWay`**。C 程序通过 MQTT 连接 GateWay（接收 RPC 指令 + 上传开关属性），外部数据源通过 HTTP REST API 写入遥测数据（不会和 MQTT 连接冲突）。

- **C 程序 MQTT**：独占 GateWay 的 MQTT 连接，上报开关属性 + 接收 RPC 指令（Client ID 自动附加 PID 确保唯一）
- **REST API**：JWT 登录后拉取传感器遥测数据
- **Python 模拟器 / 外部设备**：通过 HTTP POST 写入数据（不占 MQTT 连接，零冲突）

#### 步骤 1：创建网关设备

在 ThingsBoard Cloud 中创建 **网关** 类型设备 `GateWay`，拿到访问令牌。

#### 步骤 2：配置 C 程序

**MQTT 配置面板**：

| 字段 | 值 |
|------|-----|
| 服务器 | `mqtt.thingsboard.cloud` |
| 端口 | `1883` |
| Token | `GateWay` 的访问令牌 |

**REST API 配置面板**（切换到 REST Tab）：

| 字段 | 值 |
|------|-----|
| 服务器 | `https://thingsboard.cloud` |
| 用户名 | TB Cloud 登录邮箱 |
| 密码 | 对应密码 |
| 获取间隔 | `300` |

**Agent 配置面板**（切换到 Agent Tab）：

| 字段 | 值 |
|------|-----|
| 供应商 | DeepSeek / DouBao / ChatGPT / Moonshot / Zhipu / Qwen |
| API Key | 对应供应商的 API Key |

**功能开关面板**（切换到"功能" Tab）：

| 开关 | 作用 |
|------|------|
| 串口 | USB 串口传感器数据接收（CH340 / USB 转 TTL） |
| 蓝牙 | 蓝牙串口遥控器 |
| REST API | ThingsBoard 定时数据获取 |
| 远程控制 | MainPage 控制标签页 + 开关属性 MQTT 同步 |
| 数据上传 | MQTT 传感器数据上传（蓝牙/串口/调试页面来源的数据即时上传） |
| AI功能 | AI 分析标签页 |

点击底部"保存配置"按钮自动检测变更并保存，同时对变更的配置项执行连接测试，结果输出到右侧日志区域。

#### 步骤 3：启动传感器模拟器

```bash
python tools/simulate_sensors.py
```

模拟器使用裸 socket + SSL 发送 HTTP POST 请求到 `https://thingsboard.cloud/api/v1/{GATEWAY_TOKEN}/telemetry`，不走 MQTT，不影响 C 程序的 GateWay 连接。C 程序用 REST API 定期拉取这些数据写入本地数据库。按 `Ctrl+C` 停止。

脚本顶部包含完整的 **ESP8266/Arduino 参考代码**，用 `WiFiClientSecure` 实现同样的功能。

#### 步骤 4：配置远程开关 (RPC Dashboard)

在 ThingsBoard 仪表板中添加开关控件，远程控制 SBGateway 的 8 个虚拟开关。

**RPC 方法**：`setSwitch`
**参数格式**：`{"switch":"<key>","value":<bool>}`

**仪表板配置步骤**：
1. ThingsBoard → 仪表板 → 编辑模式 → 添加 Widget → Control widgets → Switch
2. Widget 配置：Target device 选 `GateWay`，Method 填 `setSwitch`
3. Params 填对应开关的 key，例如：
   - `{"switch":"motor_power","value":${value}}` — 电机电源
   - `{"switch":"temp_sensor_power","value":${value}}` — 温度传感器
   - `{"switch":"humidity_sensor_power","value":${value}}` — 湿度传感器
   - `{"switch":"light_sensor_power","value":${value}}` — 光照传感器
   - `{"switch":"do_sensor_power","value":${value}}` — 溶解氧传感器
   - `{"switch":"ph_sensor_power","value":${value}}` — PH传感器
   - `{"switch":"turbidity_sensor_power","value":${value}}` — 浊度传感器
   - `{"switch":"camera_power","value":${value}}` — 摄像头电源

`${value}` 是 ThingsBoard 内置变量，自动替换为开关布尔值。每个开关单独添加一个 Widget。

更多细节见 [CLAUDE.md#thingsboard-rpc-远程开关配置](./CLAUDE.md#thingsboard-rpc-远程开关配置)。

### 蓝牙遥控器

通过 JDY 系列 BLE 串口模块接收手机指令，控制视频播放。**仅支持 JSON 格式**（不再兼容纯文本）：

| 功能 | JSON 指令 |
|------|-----------|
| 播放/暂停 | `{"type":"ctrl","target":"video","cmd":"play"}` |
| 暂停 | `{"type":"ctrl","target":"video","cmd":"pause"}` |
| 停止 | `{"type":"ctrl","target":"video","cmd":"stop"}` |
| 下一个视频 | `{"type":"ctrl","target":"video","cmd":"next"}` |
| 上一个视频 | `{"type":"ctrl","target":"video","cmd":"prev"}` |
| 升速一档 | `{"type":"ctrl","target":"video","cmd":"forward"}` |
| 降速一档 | `{"type":"ctrl","target":"video","cmd":"backward"}` |
| 快进 5s | `{"type":"ctrl","target":"video","cmd":"seek_fwd"}` |
| 快退 5s | `{"type":"ctrl","target":"video","cmd":"seek_back"}` |
| 音量 +/- | `{"type":"ctrl","target":"video","cmd":"vol_up"}` |
| 设置音量 | `{"type":"ctrl","target":"video","cmd":"vol","value":80}` |

模块名称 `AC-Ciallo`，配对码 `0721`。速度档位：-1x / 0.5x / 1x / 2x / 4x。默认波特率 9600，AT 配置成功时自动切换到 115200（`AT+BAUD8`，保存 Flash）。

消息分割通过 JSON `{}` 深度追踪自动完成（不依赖 `\r`/`\n`），深度异常时自动重置恢复。支持运行时启停，`/dev/ttySAC1` 不存在也不影响主程序运行。

### 串口直读传感器

通过 USB 转串口（CH340 模块，`/dev/ttyUSB0`，115200 8N1）从外部 MCU 接收传感器 JSON 数据：

```json
{
  "type": "data",
  "ts": 1751571234,
  "values": {
    "temperature": 25.5,
    "humidity": 68.0,
    "light_intensity": 850.0,
    "dissolved_oxygen": 7.2,
    "ph": 7.0,
    "turbidity": 12.5
  }
}
```

**工作原理**：
- 后台接收线程通过 JSON `{}` 深度追踪自动分割消息，**自动过滤非 JSON 垃圾**（如 MCU 调试输出）
- 仅处理 `type: "data"` 消息（控制/状态消息仅打日志忽略）
- 解析后调用 `update_sensor_data()` 写入 SQLite → `safe_refresh_panels()` 刷新面板 → `safe_update_charts()` 刷新图表
- 10 秒未收到数据视为断开，接收线程异常退出后自动恢复（重新打开串口 + 重建线程）
- 受"功能开关"面板的"串口"开关控制（`feat_uart`），支持运行时启停

`ts` 字段可选（Unix 秒级时间戳），省略则使用数据到达时间。`values` 中只需包含有效的传感器字段。数据格式与蓝牙传感器数据完全相同（共用 `serial_protocol.h` 协议）。

## 已知问题
- 视频播放器有各种小bug，但是因为不是核心功能所以没理，还有到底有没有声音我也不清楚，因为没有能让它播放声音的设备
- 因为没有电机、摄像头之类的外部设备(穷逼粤嵌只给了温湿度和光照传感器)，所以UI中关于那个部分的内容是纯摆设
- 如果你也是用的thingsboard，其它的设备在数据上传时用mqtt协议会打断程序中的mqtt连接，因为各种数据都放一个设备里了，如果不想导致mqtt连接总是断开，请用REST API上传传感器数据
- AI功能因为没有输入用的聊天框（没想明白怎么打中文），所以AI返回的选项可能不是很令人满意，可能得考虑预制一批选项之类的
- 蓝牙串口的数据接收似乎总是因为奇怪的原因导致json被截断，因为不是很重要的功能加上没什么心思特意优化，所以可能得发送多次才能接收成功一次

## 附言
- 这段时间的“粤嵌实习”真是水爆了，基本没教任何有用的东西，所幸是时间比较多，可以继续做这个项目，这半个月时间把原本做得还有所欠缺的功能都完善了一下，感觉勉强达到了能展示出来的程度了
- 项目里没有附带UI文件，有人要的话可能会发出来吧，感觉这次的UI也是我做得比较满意的一次了
- 另一个开发板的代码因为没有时间细细打磨，所以就不放出来了
- 粤嵌的祖传板子说实话用着还是有点折磨
