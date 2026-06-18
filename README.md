# 水产环境感知管理系统 (SBGateway)

运行在 GEC6818 ARM Linux 开发板上的嵌入式 C 程序，集成 MQTT 物联网通信、LVGL 触屏界面和 AI 智能分析对话功能。

## 开发环境配置

### 交叉编译器

交叉编译器位于 `/usr/local/arm/5.4.0/`（Buildroot 2016.11, GCC 5.4.0）。

需确保 `~/.zshrc` 中配置了：

```bash
export PATH=/usr/local/arm/5.4.0/usr/bin:$PATH
export LD_LIBRARY_PATH=/usr/local/arm/5.4.0/usr/lib:$LD_LIBRARY_PATH
```

### SSH 免密连接（一键配置）

首次克隆项目后，运行一键配置脚本：

```bash
./tools/setup_arm_ssh.sh
```

### mbedTLS 编译（HTTPS 支持）

AI 功能需要 HTTPS，首次克隆后需交叉编译 mbedTLS：

```bash
# 下载 mbedTLS 2.28.8 源码
wget https://github.com/Mbed-TLS/mbedtls/archive/refs/tags/v2.28.8.tar.gz
tar xzf v2.28.8.tar.gz

# 交叉编译
cmake -S mbedtls-2.28.8 -B mbedtls-2.28.8/build \
  -DCMAKE_C_COMPILER=/usr/local/arm/5.4.0/usr/bin/arm-linux-gcc \
  -DCMAKE_INSTALL_PREFIX=$(pwd)/mbedtls \
  -DCMAKE_C_FLAGS="-O2" \
  -DENABLE_TESTING=OFF -DENABLE_PROGRAMS=OFF
cmake --build mbedtls-2.28.8/build -j4
cmake --install mbedtls-2.28.8/build

# 清理
rm -rf mbedtls-2.28.8 mbedtls-2.28.8.tar.gz
```

`mbedtls/` 目录已加入 `.gitignore`，不需要提交。

### 开发板依赖

首次部署时需要将以下文件拷贝到开发板：

```bash
# Freetype 动态库
scp -O freetype_tmp/lib/libfreetype.so.6 freetype_tmp/lib/libfreetype.so.6.18.3 root@192.168.137.2:/lib/

# 字体文件
scp -O zhunyuan.ttf root@192.168.137.2:/root/
```

## 使用说明

### 程序编译

```bash
make          # 编译程序
make send     # 编译并发送至开发板 root@192.168.137.2
make run      # 编译、发送、杀掉旧进程并在开发板上启动程序
make clean    # 删除编译产物
```

### 界面概览

主界面包含 4 个标签页：

| 标签 | 功能 |
|------|------|
| 监测 | 温度/湿度/光照/溶解氧/PH/浊度 传感器面板 |
| 数据 | 6 类传感器历史数据折线图 |
| 分析 | AI 智能对话（聊天气泡 + 动态选项按钮） |
| 控制 | 摄像头预览 + History/Power/Capture 按钮 |

### 配置说明

- **MQTT**：服务器端需部署 ThingsBoard，创建网关设备，认证方式为 **MQTT Basic + 访问令牌（Token）**
- **AI**：设置页面中配置 Agent 供应商和 API Key，保存后自动连接生成操作选项。支持供应商：
  - DeepSeek (deepseek-chat)
  - DouBao (DouBao-lite)
  - ChatGPT (gpt-3.5-turbo)
  - Moonshot / Zhipu (GLM) / Qwen (通义千问)
- **调试**：主界面长按顶栏进入调试页面，可模拟传感器数据

### ThingsBoard Cloud 配置

SBGateway 通过两个独立 MQTT 连接与 ThingsBoard 通信：

| 连接 | 用途 | token |
|------|------|-------|
| MQTT (网关设备) | Python 模拟器上传传感器遥测 | 网关 token |
| MQTT (控制器设备) | C 程序上报开关状态 / 接收 RPC | 控制器设备 token |
| REST API | C 程序拉取传感器数据 | 租户账号密码 |

> 传感器数据全部存在网关设备自身（不建子设备，节省免费额度）。控制器设备用独立 token，避免和模拟器互相踢线。

#### 步骤 1：创建网关设备

在 ThingsBoard Cloud 中创建 **网关** 类型设备 `GateWay`，拿到访问令牌。

> 不需要创建 Sensor1~Sensor6 子设备。遥测数据直接发到 GateWay 设备上，字段动态创建。

#### 步骤 2：创建开关控制设备

另外创建一个设备 `SBController`，拿到访问令牌。开关 RPC 指令：方法名 `setSwitchState`，参数 `{"id": <1-7>, "state": <bool>}`。

#### 步骤 3：配置 C 程序

**MQTT 配置面板**：

| 字段 | 值 |
|------|-----|
| 服务器 | `mqtt.thingsboard.cloud` |
| 端口 | `1883` |
| Token | `SBController` 的访问令牌 |

**REST API 配置面板**（点"换页"切换）：

| 字段 | 值 |
|------|-----|
| 服务器 | `https://thingsboard.cloud` |
| 用户名 | TB Cloud 登录邮箱 |
| 密码 | 对应密码 |
| 获取间隔 | `300` |

保存后点"连接"。

#### 步骤 4：启动传感器模拟器

```bash
uv add paho-mqtt
uv run python tools/simulate_sensors.py
```

每 10 秒通过 `v1/devices/me/telemetry` 推送一批带真实时间戳的传感器数据到 GateWay 设备。C 程序的 REST API 定期拉取并写入本地数据库。按 `Ctrl+C` 停止。
