#!/usr/bin/env bash
# 卸载保护：卸载后文件恢复可删
set -eu
if [ "$(id -u)" -ne 0 ]; then
  echo "请用 sudo 运行：sudo ./卸载.sh" >&2
  exit 1
fi
if lsmod | grep -q '^anchorlinux'; then
  rmmod anchorlinux
  echo "已卸载 anchorlinux，保护解除。"
else
  echo "anchorlinux 未加载。"
fi
