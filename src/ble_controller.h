// ble_controller.h - 蓝牙遥控器模块
// 通过蓝牙串口模块接收手机指令，控制视频播放
#ifndef BLE_CONTROLLER_H
#define BLE_CONTROLLER_H

#include <stdbool.h>

/*********************************** 常量 ***********************************/

#define BLE_SERIAL_DEVICE   "/dev/ttySAC1"  // 蓝牙串口设备路径 (JDY 模块)
#define BLE_BAUD_RATE       B9600           // 波特率
#define BLE_DEVICE_NAME     "AC-Ciallo"     // 蓝牙广播名称
#define BLE_PIN_CODE        "0721"          // 蓝牙配对码
#define BLE_CMD_MAX_LEN     512             // 单条指令最大长度（需容纳完整 JSON 传感器数据）
#define BLE_CMD_QUEUE_SIZE  16              // 命令队列容量
#define BLE_RECV_BUF_SIZE   1024            // 串口接收缓冲区大小
#define BLE_LINE_MAX_LEN    512             // 单行最大长度（需容纳完整 JSON 传感器数据）

/*********************************** 公开 API ***********************************/

/**
 * 初始化蓝牙控制器
 * 打开串口、发送 AT 指令配置模块、启动后台接收线程和 LVGL 命令处理定时器
 * @return true 成功，false 失败（不影响主程序运行）
 */
bool ble_controller_init(void);

/**
 * 关闭蓝牙控制器
 * 停止接收线程、关闭串口、释放资源
 */
void ble_controller_deinit(void);

/**
 * 获取蓝牙连接状态
 * @return true 已连接（最近收到过数据），false 未连接/未初始化
 */
bool ble_controller_is_connected(void);

#endif // BLE_CONTROLLER_H
