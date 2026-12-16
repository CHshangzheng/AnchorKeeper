#!/usr/bin/env bash
# 安装保护：编译并加载 anchorlinux.ko
# 用法：sudo ./安装.sh [要保护的绝对路径]
#       不传参数时默认保护 当前目录/锚点.dat
set -eu
cd "$(dirname "$0")"

if [ "$(id -u)" -ne 0 ]; then
  echo "请用 sudo 运行：sudo ./安装.sh [绝对路径]" >&2
  exit 1
fi

TARGET="${1:-$PWD/锚点.dat}"
case "$TARGET" in
  /*) ;;
  *) echo "必须是绝对路径：$TARGET" >&2; exit 1 ;;
esac

make
# 若已加载先卸载，避免重复
if lsmod | grep -q '^anchorlinux'; then
  rmmod anchorlinux
fi
insmod anchorlinux.ko protected_path="$TARGET"
echo "已加载，保护路径：$TARGET"
cat /proc/anchor_stat
