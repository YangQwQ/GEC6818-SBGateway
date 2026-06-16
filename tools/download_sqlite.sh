#!/bin/bash
# 下载 SQLite 合并源码到项目中
# 用法: ./tools/download_sqlite.sh [代理地址]

set -e

PROXY="${1:-}"
CURL_OPTS="--connect-timeout 10 --max-time 600 -L"
if [ -n "$PROXY" ]; then
    CURL_OPTS="$CURL_OPTS -x $PROXY"
fi

SQLITE_URL="https://www.sqlite.org/2024/sqlite-amalgamation-3450200.zip"
DEST_DIR="$(dirname "$0")/../sqlite3"

mkdir -p "$DEST_DIR"

echo "正在下载 SQLite 合并源码..."
echo "URL: $SQLITE_URL"
echo "目标: $DEST_DIR"
echo ""

TMP_ZIP="/tmp/sqlite_$$.zip"
TMP_DIR="/tmp/sqlite_extract_$$"

curl $CURL_OPTS -o "$TMP_ZIP" "$SQLITE_URL"
echo ""

echo "解压中..."
mkdir -p "$TMP_DIR"
unzip -o "$TMP_ZIP" -d "$TMP_DIR"

# 找到解压后的目录并复制文件
SQLITE_DIR=$(ls -d "$TMP_DIR"/sqlite-amalgamation-*/ 2>/dev/null | head -1)
if [ -z "$SQLITE_DIR" ]; then
    echo "错误: 未找到 sqlite-amalgamation 目录"
    rm -rf "$TMP_ZIP" "$TMP_DIR"
    exit 1
fi

cp "$SQLITE_DIR/sqlite3.c" "$DEST_DIR/"
cp "$SQLITE_DIR/sqlite3.h" "$DEST_DIR/"

echo ""
echo "完成! 文件已复制到 $DEST_DIR/"
echo "  sqlite3.c: $(wc -c < "$DEST_DIR/sqlite3.c") bytes"
echo "  sqlite3.h: $(wc -c < "$DEST_DIR/sqlite3.h") bytes"

rm -rf "$TMP_ZIP" "$TMP_DIR"
