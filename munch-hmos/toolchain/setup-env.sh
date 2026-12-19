#!/bin/bash
# 云主机环境自愈：/usr 与 /tmp 会被周期性清空。
# 规则（血泪版）：
#   1. 所有工具链 deb 必须自包含在 $B/toolchain/deb，dpkg -i 必须一次全绿；
#   2. 本脚本禁止把日志写 /tmp（会被清且污染判断），日志写 $B/logs；
#   3. 依赖不全时不许"装一半就跑"，直接报缺失包名退出。
B=/home/user/harmony-munch
export MUNCH_B=$B
export MUNCH_HDR=$B/hdr/include
LOGD=$B/logs; mkdir -p "$LOGD"
LOG=$LOGD/setup-env.log

need=0
command -v aarch64-linux-gnu-gcc >/dev/null 2>&1 || need=1
command -v cpio >/dev/null 2>&1 || need=1

if [ "$need" = 1 ]; then
  echo "[env] 工具链缺失，从持久卷离线重装（不联网）..."
  if ! ls "$B"/toolchain/deb/*.deb >/dev/null 2>&1; then
    echo "[env] 致命：$B/toolchain/deb 里没有 deb 缓存"; exit 1
  fi
  # 先 dry-run 检查依赖闭合，避免装一半
  if ! sudo dpkg --dry-run -i "$B"/toolchain/deb/*.deb >"$LOG" 2>&1; then
    echo "[env] 致命：deb 缓存依赖不闭合，缺失清单："
    grep -iE "depends|error" "$LOG" | head -20
    echo "[env] 修复：在能联网时 sudo apt-get download <缺失包> 放进 $B/toolchain/deb 后重试"
    exit 1
  fi
  sudo dpkg -i "$B"/toolchain/deb/*.deb >>"$LOG" 2>&1
  if ! command -v aarch64-linux-gnu-gcc >/dev/null 2>&1; then
    echo "[env] 致命：dpkg 安装后仍无 aarch64-linux-gnu-gcc，日志 $LOG"
    tail -20 "$LOG"; exit 1
  fi
  echo "[env] 工具链恢复完成"
fi

if [ ! -d "$MUNCH_HDR/linux" ]; then
  echo "[env] 致命：内核头 $MUNCH_HDR/linux 不存在"; exit 1
fi
if ! command -v cpio >/dev/null 2>&1; then
  echo "[env] 致命：cpio 缺失（deb 缓存里应有 cpio_*.deb）"; exit 1
fi
echo "[env] gcc $(aarch64-linux-gnu-gcc -dumpversion) | 头 $MUNCH_HDR | cpio ok | deb 缓存 $(ls $B/toolchain/deb/*.deb | wc -l) 个"
