#!/usr/bin/env bash
# 验收测试：逐项验证 rm / mv / dd / echo 全部被拒，且不误伤、可卸载。
# 用法：sudo ./测试.sh    （脚本自己加载/卸载模块，跑完恢复原状）
set -u
cd "$(dirname "$0")"

if [ "$(id -u)" -ne 0 ]; then
  echo "请用 sudo 运行：sudo ./测试.sh" >&2
  exit 1
fi

PASS=0; FAIL=0
ok()   { echo "  [PASS] $1"; PASS=$((PASS+1)); }
bad()  { echo "  [FAIL] $1"; FAIL=$((FAIL+1)); }

# 期望命令失败（被拦截）
expect_deny() {
  local desc="$1"; shift
  if "$@" >/dev/null 2>&1; then bad "$desc（竟然成功了）"; else ok "$desc"; fi
}
# 期望命令成功（不应误伤）
expect_ok() {
  local desc="$1"; shift
  if "$@" >/dev/null 2>&1; then ok "$desc"; else bad "$desc（竟然失败了）"; fi
}

TESTDIR="$(mktemp -d /tmp/anchor_test.XXXXXX)"
P="$TESTDIR/锚点.dat"
DECOYDIR="$(mktemp -d /tmp/anchor_decoy.XXXXXX)"
DECOY="$DECOYDIR/锚点.dat"          # 同名但不同路径，应可删
NORMAL="$TESTDIR/普通文件.txt"       # 普通文件，应可删

cleanup() {
  rmmod anchorlinux 2>/dev/null || true
  rm -rf "$TESTDIR" "$DECOYDIR" 2>/dev/null || true
}
trap cleanup EXIT

echo "== 准备 =="
make >/dev/null
if lsmod | grep -q '^anchorlinux'; then rmmod anchorlinux; fi
printf 'ORIGINAL-CONTENT' > "$P"
printf 'decoy' > "$DECOY"
printf 'normal' > "$NORMAL"
insmod anchorlinux.ko protected_path="$P"
echo "保护路径：$P"
echo

echo "== 1. 拦截删除 / 改名 / 清空 / 写入 =="
expect_deny "rm  受保护文件被拒"        rm -f "$P"
[ -f "$P" ] && ok "rm 后文件仍在" || bad "rm 后文件消失"
expect_deny "mv  受保护文件被拒"        mv "$P" /tmp/anchor_moved.dat
expect_deny "dd  截断受保护文件被拒"    dd if=/dev/zero of="$P" bs=1 count=1
expect_deny "dd  直接写入被拒(notrunc)" dd if=/dev/zero of="$P" bs=1 count=1 conv=notrunc
if echo hi > "$P" 2>/dev/null; then bad "echo 重定向写入被拒"; else ok "echo 重定向写入被拒"; fi
if [ "$(cat "$P")" = "ORIGINAL-CONTENT" ]; then ok "内容未被篡改"; else bad "内容被篡改"; fi
echo

echo "== 2. 不误伤（同路径名 elsewhere / 普通文件） =="
expect_ok "rm  同名但不同路径的文件可删" rm -f "$DECOY"
expect_ok "rm  普通文件可删"             rm -f "$NORMAL"
echo

echo "== 3. 统计与日志 =="
echo "--- /proc/anchor_stat ---"
cat /proc/anchor_stat
DENY=$(awk '/^deny_total:/{print $2}' /proc/anchor_stat)
if [ "${DENY:-0}" -ge 4 ]; then ok "拒绝计数 >= 4（实际 $DENY）"; else bad "拒绝计数异常（$DENY）"; fi
if dmesg | tail -40 | grep -q "anchorlinux: DENY"; then ok "dmesg 有拒绝日志"; else bad "dmesg 无拒绝日志"; fi
echo "--- dmesg 最近拒绝 ---"
dmesg | grep "anchorlinux: DENY" | tail -6
echo

echo "== 4. 卸载后恢复可删 =="
rmmod anchorlinux
expect_ok "rmmod 后受保护文件可删" rm -f "$P"
echo

echo "========================================"
echo "结果：PASS=$PASS  FAIL=$FAIL"
if [ "$FAIL" -eq 0 ]; then echo "全部通过"; exit 0; else echo "存在失败"; exit 1; fi
