#!/bin/bash
# qemu-smoke.sh —— 只验一件事：stage2 里的库能不能让 samgr / hilogd 装载起来
#
# 判据：loader 不能报 "Error loading shared library" 或 "undefined symbol"。
#
# 【重要边界】qemu 用户态下 samgr 走到底必然 SIGSEGV 或 SIGBUS：
#   - jemalloc 的 MADV_DONTNEED 在 qemu 下不工作
#   - 没有真 binder、没有 /dev/kmsg、TLS/线程模型受限
# 所以「退出码 139」不是失败信号，只有 loader 的报错才是。
# 实机上的正确答案是跑到 `SAMGR: main called` 后 return -1（退出码 255）。
#
# 用法：toolchain/qemu-smoke.sh [samgr|hilogd|both]
set -u
B=/home/user/harmony-munch
S=$B/ohos-min/stage2
Q=$B/toolchain/qemu/x/usr/bin/qemu-aarch64-static
WHAT=${1:-both}
fail=0

check() {
	local bin=$1
	[ -x "$S/system/bin/$bin" ] || { echo "  SKIP $bin 不存在"; return; }
	local out
	out=$(cd "$S" && timeout 30 "$Q" -L system "system/bin/$bin" 2>&1)
	local bad
	bad=$(echo "$out" | grep -E "Error loading shared library|undefined symbol|error while loading|Cannot load library" | head -3)
	if [ -n "$bad" ]; then
		echo "  FAIL $bin 装载失败："
		echo "$bad" | sed 's/^/        /'
		fail=$((fail+1))
	else
		# 反向证据：至少要走到用户代码里（这些串由 libhilog/jemalloc 打出）
		if echo "$out" | grep -qE "HiLogBase|jemalloc|sam_log|SAMGR"; then
			echo "  OK   $bin 装载成功并进入用户代码（后续崩溃属 qemu 限制，忽略）"
		else
			echo "  WARN $bin 没报错但也没进用户代码，输出前几行："
			echo "$out" | head -3 | sed 's/^/        /'
		fi
	fi
}

echo "[qemu-smoke] $S"
case "$WHAT" in
	samgr)  check samgr ;;
	hilogd) check hilogd ;;
	*)      check samgr; check hilogd ;;
esac
[ "$fail" -eq 0 ] && echo "[qemu-smoke] 通过" || echo "[qemu-smoke] $fail 项失败"
exit "$fail"
