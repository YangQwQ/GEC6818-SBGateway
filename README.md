# 水产环境感知管理系统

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

脚本会自动安装 SSH 密钥、配置 `~/.ssh/config`，并测试与开发板的连接。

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

### 配置说明

- 服务器端需要部署 ThingsBoard，创建一个网关设备，认证方式使用 **MQTT Basic + 访问令牌（Token）**
- 在开发板运行的程序内输入 MQTT 服务器地址、端口、网关 ID 和网关令牌，点击保存配置后连接 MQTT
- 在主界面长按顶栏区域进入测试页面，可以测试传感器数据的设置与上报
- 设置页面中可配置 Agent（LLM）的供应商和 API Key

### ThingsBoard

- 除网关外，其它设备会在程序启动后自动生成，仅需配置一个仪表盘并关联设备及其属性
- 七个开关设备会在 ThingsBoard 上表现为七个设备（Switch_01 ~ Switch_07），开关的状态由 `switch_state` 属性控制
- 开关的 RPC 调用指令为 `setSwitchState`，附加 params：`{'id': <1-7>, 'state': <bool>}`，id 标识对应的开关设备
