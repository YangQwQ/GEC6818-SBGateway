#!/bin/bash
# ============================================================
# ARM 设备 (GEC6818) SSH 免密连接一键配置脚本
# 用法: ./setup_arm_ssh.sh
# ============================================================
set -e

DEVICE_IP="192.168.137.2"
SCRIPT_DIR="$(cd "$(dirname "$0")" && pwd)"
KEY_NAME="arm_device"
SSH_DIR="$HOME/.ssh"

echo "=== ARM 设备 SSH 免密配置 ==="

# 1. 安装私钥
echo "[1/3] 安装 SSH 密钥..."
mkdir -p "$SSH_DIR"
chmod 700 "$SSH_DIR"

cp "$SCRIPT_DIR/$KEY_NAME"     "$SSH_DIR/$KEY_NAME"
cp "$SCRIPT_DIR/$KEY_NAME.pub" "$SSH_DIR/$KEY_NAME.pub"
chmod 600 "$SSH_DIR/$KEY_NAME"
chmod 644 "$SSH_DIR/$KEY_NAME.pub"
echo "  ✓ 密钥已安装到 $SSH_DIR/"

# 2. 配置 SSH config (幂等)
echo "[2/3] 配置 SSH config..."
SSH_CONFIG="$SSH_DIR/config"
MARKER="# ARM_GEC6818_BEGIN"
MARKER_END="# ARM_GEC6818_END"

# 删除旧配置(如果存在)
if [ -f "$SSH_CONFIG" ]; then
    sed -i "/$MARKER/,/$MARKER_END/d" "$SSH_CONFIG"
fi

cat >> "$SSH_CONFIG" << SSH_EOF
$MARKER
Host $DEVICE_IP
    IdentityFile ~/.ssh/$KEY_NAME
    StrictHostKeyChecking no
    UserKnownHostsFile /dev/null
$MARKER_END
SSH_EOF
chmod 600 "$SSH_CONFIG"
echo "  ✓ SSH config 已更新"

# 3. 测试连接
echo "[3/3] 测试连接..."
if ssh -o ConnectTimeout=5 -o BatchMode=yes root@$DEVICE_IP "echo ok" 2>/dev/null | grep -q ok; then
    echo "  ✓ 连接成功！ssh root@$DEVICE_IP"
else
    echo "  ✗ 连接失败，请检查设备是否在线 (ping $DEVICE_IP)"
    exit 1
fi

echo ""
echo "=== 配置完成 ==="
echo "现在可以直接使用:"
echo "  ssh root@$DEVICE_IP"
echo "  scp -O file root@$DEVICE_IP:"
