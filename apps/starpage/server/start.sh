#!/bin/sh
# 星页服务端 —— Linux 启动脚本
#   ./start.sh          使用系统 Node（>=18）或本目录便携版，前台运行
#   PORT=9000 ./start.sh 指定端口
set -eu
cd "$(dirname "$0")"

NODE=""
if command -v node >/dev/null 2>&1; then
  major=$(node -p 'process.versions.node.split(".")[0]' 2>/dev/null || echo 0)
  if [ "$major" -ge 18 ] 2>/dev/null; then
    NODE="node"
  fi
fi

if [ -z "$NODE" ]; then
  if [ -x ./node/bin/node ] && ./node/bin/node -e '0' >/dev/null 2>&1; then
    NODE="./node/bin/node"
  else
    echo "[INFO] Node.js 18+ not found. Installing portable Node.js ..."
    sh ./install-node.sh
    NODE="./node/bin/node"
  fi
fi

PORT="${PORT:-8787}"

echo "=========================================="
echo " StarPage server - port $PORT"
echo " Keep this session open while using the app."
echo " Press Ctrl+C to stop the server."
echo "=========================================="
echo ""

exec "$NODE" server.js "$PORT"
