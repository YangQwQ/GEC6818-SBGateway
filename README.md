# 智慧农业网关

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
1. 使用`make`编译
2. 使用`make send`发送至 root@192.168.137.2 （开发板IP）
3. 开发板处运行程序
### 配置说明
* 服务器端需要部署thingsboard，并且创建一个网关设备，认证方式使用MQTT Basic，并配置登录用的帐户密码
* 在开发板运行的程序内输入服务器的配置，然后点击保存配置和连接MQTT即可
* 在主界面长按顶栏区域进入测试页面，可以测试传感器数据的设置与上报
### ThingsBoard
* 除网关外，其它设备会在程序启动后自己生成，仅需配置一个仪表盘并关联设备及其属性上去
* 七个开关设备会在Thingsboard上表现为七个设备，开关的状态由switch_state属性控制
* 开关的rpc调用指令为`setSwitchState`发送时的附加params里通过`{'id': 1, 'state': value};`中的id来标识属于哪个开关的控制指令