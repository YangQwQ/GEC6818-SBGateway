#!/usr/bin/env python3
"""
SBGateway 传感器数据模拟器
通过 MQTT 网关协议向 ThingsBoard Cloud 周期性上传模拟的传感器数据。

用法:
    uv run --with paho-mqtt tools/simulate_sensors.py

    或安装依赖后直接运行:
    uv add paho-mqtt && uv run python tools/simulate_sensors.py

数据特征:
    - 温度/湿度/光照/溶解氧/pH 均以 24 小时正弦波为基础（模拟昼夜周期）
    - 温度与湿度/溶解氧负相关（自然规律）
    - 浊度相对稳定，偶有随机尖峰
    - 加小幅高斯噪声，模拟真实传感器波动
"""

import json
import math
import random
import time
import sys

# ======================== 配置 ========================
THINGSBOARD_HOST = "mqtt.thingsboard.cloud"
THINGSBOARD_PORT = 1883
GATEWAY_TOKEN   = "yang125890abc"   # 网关访问令牌
GATEWAY_NAME    = "GateWay"

# 遥测上报间隔（秒）
PUBLISH_INTERVAL = 10

# ThingsBoard MQTT 主题（直接发到网关设备自身，不建子设备）
TOPIC_TELEMETRY  = "v1/devices/me/telemetry"

# 各传感器值范围 (min, max)
RANGES = {
    "temperature":       (0,   50),   # °C
    "humidity":          (20,  90),   # %
    "light_intensity":   (0,  100),   # lux
    "dissolved_oxygen":  (0,   50),   # mg/L
    "ph":                (0,   14),   # pH
    "turbidity":         (0, 1000),   # NTU
}

# 6 个子设备 → 各自上报的遥测键
DEVICE_TELEMETRY = {
    "Sensor1":  ["temperature"],
    "Sensor2":  ["humidity"],
    "Sensor3":  ["light_intensity"],
    "Sensor4":  ["dissolved_oxygen"],
    "Sensor5":  ["ph"],
    "Sensor6":  ["turbidity"],
}

# ======================== 仿真模型 ========================

def _base_sine(hour: float, phase_hours: float, lo: float, hi: float) -> float:
    """以 24 小时为周期的正弦波基值：phase_hours 为峰值时刻，lo/hi 为谷/峰值"""
    mid = (lo + hi) / 2.0
    amp = (hi - lo) / 2.0
    return mid + amp * math.sin(2 * math.pi * (hour - phase_hours + 6) / 24.0)


def _clamp(v: float, lo: float, hi: float) -> float:
    return max(lo, min(hi, v))


class DriftingSensor:
    """带惯性的传感器模拟器：当前值以一定速率向目标基线漂移，叠加随机噪声。
       这样每次采样值都在前值基础上小幅变化，不会跳变，也不会每天相同。"""

    def __init__(self, name: str, default_value: float, drift_rate: float,
                 noise_std: float, key: str):
        self.name = name
        self.value = default_value      # 当前值（跨调用保持）
        self.drift_rate = drift_rate    # 每步向目标靠拢的比例 (0~1, 越小越平滑)
        self.noise_std = noise_std      # 随机噪声标准差
        self.key = key                  # RANGES 中的键
        self.day_offset = 0.0           # 每日基线偏移（模拟天气变化），每天更新

    def _target(self, hour: float) -> float:
        """子类重写：返回当前时刻的目标基线值"""
        raise NotImplementedError

    def _maybe_update_day_offset(self, hour: float):
        """每天凌晨重置当日基线偏移"""
        pass  # 子类可选实现

    def tick(self, hour: float, **deps) -> float:
        """推进一步，返回新值。deps 为依赖的其他传感器当前值。"""
        target = self._target(hour, **deps)
        # 向目标漂移
        self.value += (target - self.value) * self.drift_rate
        # 随机噪声
        self.value += random.gauss(0, self.noise_std)
        # 钳位
        lo, hi = RANGES[self.key]
        self.value = _clamp(self.value, lo, hi)
        return self.value


class TemperatureSensor(DriftingSensor):
    def __init__(self):
        super().__init__("温度", 25.0, drift_rate=0.15, noise_std=0.12,
                         key="temperature")

    def _target(self, hour: float, **deps) -> float:
        return _base_sine(hour, phase_hours=14, lo=18.5, hi=33.0) + self.day_offset

    def _maybe_update_day_offset(self, hour: float):
        if hour < 0.2:
            self.day_offset = random.gauss(0, 1.5)  # 每天温差 ±3°C


class HumiditySensor(DriftingSensor):
    def __init__(self):
        super().__init__("湿度", 70.0, drift_rate=0.2, noise_std=0.8,
                         key="humidity")

    def _target(self, hour: float, **deps) -> float:
        base = _base_sine(hour, phase_hours=4, lo=58.0, hi=84.0)
        # 与温度负相关
        temp = deps.get("temperature", 25.0)
        base -= (temp - 25.0) * 1.3
        return base + self.day_offset

    def _maybe_update_day_offset(self, hour: float):
        if hour < 0.2:
            self.day_offset = random.gauss(0, 4.0)


class LightSensor(DriftingSensor):
    def __init__(self):
        super().__init__("光照", 0.0, drift_rate=0.8, noise_std=2.5,
                         key="light_intensity")

    def _target(self, hour: float, **deps) -> float:
        if 6 <= hour <= 18:
            val = _base_sine(hour, phase_hours=12, lo=3.0, hi=90.0)
            return val + self.day_offset    # day_offset 模拟云量（阴晴变化）
        else:
            return random.gauss(0, 0.3)

    def _maybe_update_day_offset(self, hour: float):
        if hour < 0.2:
            self.day_offset = random.gauss(0, 5.0)  # 正=晴天偏亮, 负=阴天偏暗


class DOSensor(DriftingSensor):
    def __init__(self):
        super().__init__("溶解氧", 7.0, drift_rate=0.18, noise_std=0.08,
                         key="dissolved_oxygen")

    def _target(self, hour: float, **deps) -> float:
        base = _base_sine(hour, phase_hours=14, lo=5.2, hi=8.8)
        temp = deps.get("temperature", 25.0)
        base -= (temp - 25.0) * 0.18
        return base + self.day_offset

    def _maybe_update_day_offset(self, hour: float):
        if hour < 0.2:
            self.day_offset = random.gauss(0, 0.6)


class PHSensor(DriftingSensor):
    def __init__(self):
        super().__init__("pH", 7.4, drift_rate=0.12, noise_std=0.015,
                         key="ph")

    def _target(self, hour: float, **deps) -> float:
        base = _base_sine(hour, phase_hours=14, lo=7.15, hi=7.65)
        return base + self.day_offset

    def _maybe_update_day_offset(self, hour: float):
        if hour < 0.2:
            self.day_offset = random.gauss(0, 0.1)


class TurbiditySensor(DriftingSensor):
    def __init__(self):
        super().__init__("浊度", 30.0, drift_rate=0.08, noise_std=1.2,
                         key="turbidity")
        self._spike_timer = 0

    def _target(self, hour: float, **deps) -> float:
        return 30.0  # 长期均值

    def tick(self, hour: float, **deps) -> float:
        # 先调用基类漂移
        self.value += (self._target(hour) - self.value) * self.drift_rate
        self.value += random.gauss(0, self.noise_std)

        # 偶尔的浊度尖峰（~3% 概率，持续 1-4 步）
        if self._spike_timer > 0:
            self.value += random.uniform(8, 20)
            self._spike_timer -= 1
        elif random.random() < 0.03:
            self._spike_timer = random.randint(1, 4)

        lo, hi = RANGES[self.key]
        self.value = _clamp(self.value, lo, hi)
        return self.value


# ======================== MQTT ========================
try:
    import paho.mqtt.client as mqtt
except ImportError:
    print("错误: 需要 paho-mqtt 库。请运行:")
    print("  uv add paho-mqtt")
    print("  uv run python tools/simulate_sensors.py")
    sys.exit(1)


def on_connect(client, userdata, flags, rc):
    if rc == 0:
        print(f"[MQTT] 已连接到 {THINGSBOARD_HOST}:{THINGSBOARD_PORT}")
    else:
        print(f"[MQTT] 连接失败, rc={rc}")


def on_publish(client, userdata, mid):
    pass  # 静默


def main():
    print(f"=== SBGateway 传感器模拟器 ===")
    print(f"ThingsBoard: {THINGSBOARD_HOST}:{THINGSBOARD_PORT}")
    print(f"网关: {GATEWAY_NAME}  |  上报间隔: {PUBLISH_INTERVAL}s")
    print(f"按 Ctrl+C 停止\n")

    client = mqtt.Client(client_id=f"sim_{GATEWAY_NAME}_{random.randint(1000,9999)}")
    client.username_pw_set(GATEWAY_TOKEN, password="")
    client.on_connect = on_connect
    client.on_publish = on_publish

    client.connect(THINGSBOARD_HOST, THINGSBOARD_PORT, keepalive=60)
    client.loop_start()

    # ---- 初始化传感器模型 ----
    sensors = [
        TemperatureSensor(),
        HumiditySensor(),
        LightSensor(),
        DOSensor(),
        PHSensor(),
        TurbiditySensor(),
    ]

    last_day = -1

    # 发送网关上线通知
    print(f"[INFO] 使用设备 token 直接上报遥测到 {GATEWAY_NAME}")

    first_payload = True
    try:
        while True:
            now_ts = int(time.time() * 1000)
            now_struct = time.localtime()
            hour = now_struct.tm_hour + now_struct.tm_min / 60.0

            # 每天更新一次基线偏移
            if now_struct.tm_mday != last_day:
                last_day = now_struct.tm_mday
                for s in sensors:
                    s._maybe_update_day_offset(hour)

            # 逐个推进（温度先算，后续传感器可用温度值）
            temp = sensors[0].tick(hour)
            hum  = sensors[1].tick(hour, temperature=temp)
            light = sensors[2].tick(hour)
            doxygen = sensors[3].tick(hour, temperature=temp)
            ph = sensors[4].tick(hour)
            turb = sensors[5].tick(hour)

            # 按各自精度取整
            temp_d    = round(temp, 1)
            hum_d     = round(hum, 1)
            light_d   = int(round(light))
            doxygen_d = round(doxygen, 2)
            ph_d      = round(ph, 2)
            turb_d    = round(turb, 1)

            # 所有传感器数据直接存在网关设备自身（不建子设备，节省免费额度）
            payload = {
                "ts": now_ts,
                "values": {
                    "temperature":       temp_d,
                    "humidity":          hum_d,
                    "light_intensity":   light_d,
                    "dissolved_oxygen":  doxygen_d,
                    "ph":                ph_d,
                    "turbidity":         turb_d,
                }
            }

            payload_str = json.dumps(payload)
            client.publish(TOPIC_TELEMETRY, payload_str, qos=1)

            # 首次发送时打印原始 JSON 以便排查格式问题
            if first_payload:
                print(f"[DEBUG] 遥测 JSON (首次):\n{payload_str[:500]}")
                first_payload = False

            ts_str = time.strftime("%H:%M:%S", now_struct)
            print(f"[{ts_str}] 温度={temp_d}°C  湿度={hum_d}%  光照={light_d}lx  "
                  f"溶氧={doxygen_d}mg/L  pH={ph_d}  浊度={turb_d}NTU")

            time.sleep(PUBLISH_INTERVAL)

    except KeyboardInterrupt:
        print("\n[INFO] 停止模拟...")
        client.loop_stop()
        client.disconnect()
        print("[INFO] 已断开连接")


if __name__ == "__main__":
    main()
