#!/usr/bin/env python3
"""
SBGateway 传感器数据模拟器 — HTTP REST API 版（裸 socket 实现）

用 HTTP POST 直接把遥测数据写入 GateWay 设备，不需要 MQTT 连接，
不会和 C 程序的 MQTT 连接冲突。

用法:
    uv run python tools/simulate_sensors.py

=== ESP8266 / Arduino 参考 ===

本脚本的 HTTP 上传用裸 socket + SSL 实现，和 ESP8266 的写法一一对应：

    import socket, ssl

    # 1. TCP 连接                      →  WiFiClientSecure.connect(host, port)
    sock = socket.create_connection((host, 443))
    ctx = ssl.create_default_context()
    ssl_sock = ctx.wrap_socket(sock, server_hostname=host)

    # 2. 发送 HTTP 请求               →  WiFiClientSecure.print(...)
    body = '{"temperature":25.5,"humidity":65}'
    request = (
        f"POST /api/v1/{token}/telemetry HTTP/1.1\\r\\n"
        f"Host: {host}\\r\\n"
        f"Content-Type: application/json\\r\\n"
        f"Content-Length: {len(body)}\\r\\n"
        f"Connection: close\\r\\n"
        f"\\r\\n"
        f"{body}"
    )
    ssl_sock.sendall(request.encode())

    # 3. 读取响应                     →  WiFiClientSecure.readString()
    response = ssl_sock.recv(4096)
    # 检查 "200 OK"

    # 4. 断开                         →  WiFiClientSecure.stop()
    ssl_sock.close()

ESP8266 完整示例（Arduino IDE，需要 WiFiClientSecure + 指纹/证书校验）：

    #include <ESP8266WiFi.h>
    #include <WiFiClientSecure.h>

    const char* host = "thingsboard.cloud";
    const char* token = "yang125890abc";
    const char* fingerprint = "xx:xx:xx:...";  // SHA1 of thingsboard.cloud cert

    void upload(float temp, float hum) {
        WiFiClientSecure client;
        client.setFingerprint(fingerprint);     // 或用 client.setInsecure();
        if (!client.connect(host, 443)) return;

        String body = "{\\"temperature\\":" + String(temp, 1)
                    + ",\\"humidity\\":" + String(hum, 1) + "}";
        String req = "POST /api/v1/" + String(token) + "/telemetry HTTP/1.1\\r\\n"
                     "Host: " + String(host) + "\\r\\n"
                     "Content-Type: application/json\\r\\n"
                     "Content-Length: " + String(body.length()) + "\\r\\n"
                     "Connection: close\\r\\n"
                     "\\r\\n" + body;
        client.print(req);

        while (client.connected()) {
            String line = client.readStringUntil('\\n');
            if (line.startsWith("HTTP/")) {
                // line 包含 "200 OK" 则成功
            }
        }
        client.stop();
    }

注意:
    - ThingsBoard Cloud 强制 HTTPS，ESP8266 必须用 WiFiClientSecure
    - 可以用 setInsecure() 跳过证书验证（开发用），生产环境建议用指纹校验
    - 如果用的是自部署 ThingsBoard 且开了 HTTP，把端口改成 80、去掉 TLS 即可
"""

import json
import math
import random
import time
import sys
import socket
import ssl

# ======================== 配置 ========================
THINGSBOARD_HOST = "thingsboard.cloud"
THINGSBOARD_PORT = 443          # HTTPS

# GateWay 设备 token — 用于 HTTP API 认证
GATEWAY_TOKEN = "yang125890abc"

# HTTP 遥测端点: POST /api/v1/{token}/telemetry
TELEMETRY_PATH = f"/api/v1/{GATEWAY_TOKEN}/telemetry"

# 上报间隔（秒）
PUBLISH_INTERVAL = 10

# 各传感器值范围 (min, max)
RANGES = {
    "temperature":       (0,   50),
    "humidity":          (20,  90),
    "light_intensity":   (0,  100),
    "dissolved_oxygen":  (0,   50),
    "ph":                (0,   14),
    "turbidity":         (0, 1000),
}

# ======================== 仿真模型 ========================

def _base_sine(hour: float, phase_hours: float, lo: float, hi: float) -> float:
    mid = (lo + hi) / 2.0
    amp = (hi - lo) / 2.0
    return mid + amp * math.sin(2 * math.pi * (hour - phase_hours + 6) / 24.0)


def _clamp(v: float, lo: float, hi: float) -> float:
    return max(lo, min(hi, v))


class DriftingSensor:
    def __init__(self, name: str, default_value: float, drift_rate: float,
                 noise_std: float, key: str):
        self.name = name
        self.value = default_value
        self.drift_rate = drift_rate
        self.noise_std = noise_std
        self.key = key
        self.day_offset = 0.0

    def _target(self, hour: float) -> float:
        raise NotImplementedError

    def _maybe_update_day_offset(self, hour: float):
        pass

    def tick(self, hour: float, **deps) -> float:
        target = self._target(hour, **deps)
        self.value += (target - self.value) * self.drift_rate
        self.value += random.gauss(0, self.noise_std)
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
            self.day_offset = random.gauss(0, 1.5)


class HumiditySensor(DriftingSensor):
    def __init__(self):
        super().__init__("湿度", 70.0, drift_rate=0.2, noise_std=0.8,
                         key="humidity")

    def _target(self, hour: float, **deps) -> float:
        base = _base_sine(hour, phase_hours=4, lo=58.0, hi=84.0)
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
            return val + self.day_offset
        else:
            return random.gauss(0, 0.3)

    def _maybe_update_day_offset(self, hour: float):
        if hour < 0.2:
            self.day_offset = random.gauss(0, 5.0)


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
        return 30.0

    def tick(self, hour: float, **deps) -> float:
        self.value += (self._target(hour) - self.value) * self.drift_rate
        self.value += random.gauss(0, self.noise_std)

        if self._spike_timer > 0:
            self.value += random.uniform(8, 20)
            self._spike_timer -= 1
        elif random.random() < 0.03:
            self._spike_timer = random.randint(1, 4)

        lo, hi = RANGES[self.key]
        self.value = _clamp(self.value, lo, hi)
        return self.value


# ======================== HTTP 上传（裸 socket + SSL）========================
# 用最底层的方式写 HTTP，和 ESP8266 WiFiClientSecure 的写法一一对应，
# 方便作为写嵌入式代码时的参考。

def post_telemetry(values: dict) -> bool:
    """
    对应的 ESP8266 伪代码:
        client.connect(host, 443)
        client.print(build_request(json_body))
        response = client.readString()
        client.stop()
    """
    body = json.dumps(values)

    # ── 构造 HTTP/1.1 请求 ──
    # 注意: 每行以 \\r\\n 结尾，头部结束用空行 \\r\\n\\r\\n
    request = (
        f"POST {TELEMETRY_PATH} HTTP/1.1\r\n"
        f"Host: {THINGSBOARD_HOST}\r\n"
        f"Content-Type: application/json\r\n"
        f"Content-Length: {len(body)}\r\n"
        f"Connection: close\r\n"
        f"\r\n"
        f"{body}"
    )

    sock = None
    ssl_sock = None
    try:
        # ── 1. TCP 三次握手 ──
        sock = socket.create_connection((THINGSBOARD_HOST, THINGSBOARD_PORT), timeout=10)

        # ── 2. TLS 握手（ESP8266: WiFiClientSecure 自动完成）──
        ctx = ssl.create_default_context()
        ssl_sock = ctx.wrap_socket(sock, server_hostname=THINGSBOARD_HOST)

        # ── 3. 发送 HTTP 请求 ──
        ssl_sock.sendall(request.encode("utf-8"))

        # ── 4. 读取响应 ──
        response = b""
        while True:
            chunk = ssl_sock.recv(4096)
            if not chunk:
                break
            response += chunk

        # 检查 HTTP 状态行 "HTTP/1.1 200 OK"
        return response.startswith(b"HTTP/1.1 200")

    except socket.timeout:
        print("[HTTP] 上传失败: 连接超时")
        return False
    except (socket.error, ssl.SSLError, OSError) as e:
        print(f"[HTTP] 上传失败: {e}")
        return False
    finally:
        if ssl_sock:
            ssl_sock.close()
        elif sock:
            sock.close()


# ======================== 主流程 ========================

def main():
    print(f"=== SBGateway 传感器模拟器 (裸 socket HTTP) ===")
    print(f"ThingsBoard: {THINGSBOARD_HOST}:{THINGSBOARD_PORT} (HTTPS)")
    print(f"目标设备: GateWay")
    print(f"上报间隔: {PUBLISH_INTERVAL}s")
    print(f"方式: socket + SSL → POST {TELEMETRY_PATH}")
    print(f"注意: 不走 MQTT，不占用 GateWay 连接，C 程序可正常接收 RPC")
    print(f"按 Ctrl+C 停止\n")

    # 初始化传感器模型
    sensors = [
        TemperatureSensor(),
        HumiditySensor(),
        LightSensor(),
        DOSensor(),
        PHSensor(),
        TurbiditySensor(),
    ]

    last_day = -1
    first_payload = True

    try:
        while True:
            now_ts = int(time.time() * 1000)
            now_struct = time.localtime()
            hour = now_struct.tm_hour + now_struct.tm_min / 60.0

            if now_struct.tm_mday != last_day:
                last_day = now_struct.tm_mday
                for s in sensors:
                    s._maybe_update_day_offset(hour)

            temp = sensors[0].tick(hour)
            hum = sensors[1].tick(hour, temperature=temp)
            light = sensors[2].tick(hour)
            doxygen = sensors[3].tick(hour, temperature=temp)
            ph = sensors[4].tick(hour)
            turb = sensors[5].tick(hour)

            temp_d = round(temp, 1)
            hum_d = round(hum, 1)
            light_d = int(round(light))
            doxygen_d = round(doxygen, 2)
            ph_d = round(ph, 2)
            turb_d = round(turb, 1)

            # 带时间戳的遥测数据
            values = {
                "ts": now_ts,
                "values": {
                    "temperature": temp_d,
                    "humidity": hum_d,
                    "light_intensity": light_d,
                    "dissolved_oxygen": doxygen_d,
                    "ph": ph_d,
                    "turbidity": turb_d,
                }
            }

            ok = post_telemetry(values)

            if first_payload:
                print(f"[DEBUG] 遥测 JSON (首次):\n{json.dumps(values)[:500]}")
                print(f"[DEBUG] HTTP 状态: {'OK' if ok else 'FAIL'}")
                first_payload = False

            ts_str = time.strftime("%H:%M:%S", now_struct)
            status = "✓" if ok else "✗"
            print(f"[{ts_str}] {status} 温度={temp_d}°C  湿度={hum_d}%  光照={light_d}lx  "
                  f"溶氧={doxygen_d}mg/L  pH={ph_d}  浊度={turb_d}NTU")

            time.sleep(PUBLISH_INTERVAL)

    except KeyboardInterrupt:
        print("\n[INFO] 停止模拟...")


if __name__ == "__main__":
    main()
