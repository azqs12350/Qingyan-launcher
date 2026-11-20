#!/bin/sh
# 星页服务端 —— 自动下载合适的 Node.js（免安装版，解压到本目录 node/）
#   glibc >= 2.28 → 最新 LTS
#   glibc 2.17~2.27 → Node 16（官方包仍支持这批老发行版）
#   用法：sh install-node.sh [--force]
set -eu
cd "$(dirname "$0")"

FORCE=0
[ "${1:-}" = "--force" ] && FORCE=1

if [ -x ./node/bin/node ] && [ "$FORCE" -eq 0 ]; then
  echo "[INFO] Node.js already present: ./node/bin/node"
  ./node/bin/node -v
  exit 0
fi

arch=$(uname -m)
case "$arch" in
  x86_64|amd64) arch=x64 ;;
  aarch64|arm64) arch=arm64 ;;
  *) echo "[ERROR] Unsupported CPU: $arch"; exit 1 ;;
esac

if command -v ldd >/dev/null 2>&1 && ldd --version 2>&1 | grep -qi musl; then
  echo "[ERROR] musl libc detected (Alpine?). Install Node.js with your package manager:"
  echo "        apk add nodejs"
  exit 1
fi

# 取 glibc 版本：优先 getconf（输出干净），退回 ldd 首行末尾的版本号
glibc=$(getconf GNU_LIBC_VERSION 2>/dev/null | awk '{print $2}')
if [ -z "$glibc" ] && command -v ldd >/dev/null 2>&1; then
  glibc=$(ldd --version 2>/dev/null | head -n 1 | awk '{print $NF}' | grep -E '^[0-9]+\.[0-9]+' || true)
fi

ver_ge() {
  [ "$(printf '%s\n%s\n' "$2" "$1" | sort -V | head -n 1)" = "$2" ]
}

echo "[INFO] CPU: $arch   glibc: ${glibc:-unknown}"

if command -v curl >/dev/null 2>&1; then
  fetch() { curl -fsSL "$1" -o "$2"; }
elif command -v wget >/dev/null 2>&1; then
  fetch() { wget -q "$1" -O "$2"; }
else
  echo "[ERROR] Neither curl nor wget found. Install one of them first."
  exit 1
fi

if [ -z "$glibc" ] || ver_ge "$glibc" "2.28"; then
  echo "[INFO] Resolving latest Node.js LTS ..."
  version=$(curl -fsSL https://nodejs.org/dist/index.json 2>/dev/null \
    | grep -o '"version":"v[^"]*"[^}]*"lts":"[^f][^"]*"' \
    | head -n 1 \
    | sed 's/.*"version":"\(v[^"]*\)".*/\1/')
  if [ -z "$version" ]; then
    echo "[ERROR] Cannot resolve Node.js LTS version (network?)."
    exit 1
  fi
elif ver_ge "$glibc" "2.17"; then
  version="v16.20.2"
else
  echo "[ERROR] glibc $glibc is too old. Use a newer Linux distribution."
  exit 1
fi

name="node-$version-linux-$arch"
url="https://nodejs.org/dist/$version/$name.tar.gz"
tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT

echo "[INFO] Downloading $url"
fetch "$url" "$tmp/node.tar.gz"

echo "[INFO] Extracting ..."
tar -xzf "$tmp/node.tar.gz" -C "$tmp"
rm -rf ./node
mv "$tmp/$name" ./node

echo "[OK] Node.js installed: ./node/bin/node"
./node/bin/node -v
