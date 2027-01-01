#!/bin/bash
#
# Xray 打包脚本
# 作者：xingleixu@gmail.com
#
# 用法：./scripts/package.sh
#

set -e

SCRIPT_DIR="$(cd "$(dirname "$0")" && pwd)"
PROJECT_DIR="$(dirname "$SCRIPT_DIR")"
BUILD_DIR="${PROJECT_DIR}/build"

# 获取版本号
VERSION=$(grep "VERSION 0" "${PROJECT_DIR}/CMakeLists.txt" | grep -oE '[0-9]+\.[0-9]+\.[0-9]+' | head -1)
if [ -z "$VERSION" ]; then
    VERSION="0.5.0"
fi

# 检测平台
OS=$(uname -s | tr '[:upper:]' '[:lower:]')
ARCH=$(uname -m)

case "$OS" in
    darwin) OS="macos" ;;
    linux)  OS="linux" ;;
esac

case "$ARCH" in
    x86_64|amd64) ARCH="x86_64" ;;
    arm64|aarch64) ARCH="arm64" ;;
esac

PLATFORM="${OS}-${ARCH}"
PACKAGE_NAME="xray-${VERSION}-${PLATFORM}"
PACKAGE_DIR="/tmp/${PACKAGE_NAME}"
OUTPUT_FILE="${BUILD_DIR}/${PACKAGE_NAME}.tar.gz"

echo "============================================"
echo "Xray 打包脚本"
echo "============================================"
echo "版本: ${VERSION}"
echo "平台: ${PLATFORM}"
echo "输出: ${OUTPUT_FILE}"
echo ""

# 确保已编译
if [ ! -f "${BUILD_DIR}/xray" ]; then
    echo "错误: 请先编译 xray"
    echo "  cmake -B build -G Ninja -DCMAKE_BUILD_TYPE=Release -DXRAY_SOURCE_TREE_STDLIB=OFF && cmake --build build"
    exit 1
fi

# 安装包不得携带本机源码树的 stdlib 路径
if ! grep -q '^XRAY_SOURCE_TREE_STDLIB:BOOL=OFF$' "${BUILD_DIR}/CMakeCache.txt" 2>/dev/null; then
    echo "错误: 打包构建必须以 -DXRAY_SOURCE_TREE_STDLIB=OFF 配置"
    exit 1
fi

# 清理旧目录
rm -rf "${PACKAGE_DIR}"
mkdir -p "${PACKAGE_DIR}"

# 安装到临时目录
echo "安装到临时目录..."
cmake --install "${BUILD_DIR}" --prefix "${PACKAGE_DIR}" > /dev/null

# 打包
echo "创建安装包..."
cd /tmp
tar -czf "${OUTPUT_FILE}" "${PACKAGE_NAME}"

# 清理
rm -rf "${PACKAGE_DIR}"

# 输出结果
echo ""
echo "============================================"
echo "打包完成！"
echo "============================================"
echo "文件: ${OUTPUT_FILE}"
echo "大小: $(du -h "${OUTPUT_FILE}" | cut -f1)"
echo ""
echo "测试安装:"
echo "  mkdir -p /tmp/xray-test"
echo "  tar -xzf ${OUTPUT_FILE} -C /tmp/xray-test --strip-components=1"
echo "  /tmp/xray-test/bin/xray --version"
echo "  /tmp/xray-test/bin/xray toolchain probe"
