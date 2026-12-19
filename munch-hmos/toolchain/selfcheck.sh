#!/bin/bash
# 一键自检：任何"环境被清"的场景先跑这个，5 秒给出还缺什么。
B=/home/user/harmony-munch; E=$B/tools/erofs/bin
ok=0; bad=0
chk(){ if eval "$2" >/dev/null 2>&1; then echo "  OK   $1"; ok=$((ok+1)); else echo "  MISS $1  -> $3"; bad=$((bad+1)); fi; }
echo "[selfcheck] $B"
chk "交叉 gcc"        "command -v aarch64-linux-gnu-gcc" "toolchain/setup-env.sh"
chk "cpio"            "command -v cpio"                 "deb 缓存应有 cpio_*.deb"
chk "内核头"          "test -d $B/hdr/include/linux"    "hdr/ 缺失，需重生成"
chk "mkfs.erofs"      "test -x $E/mkfs.erofs"           "tools/erofs/bin 缺失"
chk "fsck.erofs"      "test -x $E/fsck.erofs"           "tools/erofs/bin 缺失"
chk "qemu-aarch64"    "test -x $B/toolchain/qemu/x/usr/bin/qemu-aarch64-static" "dpkg -x qemu deb 到 toolchain/qemu"
chk "用户态树 stage2" "test -d $B/ohos-min/stage2/system/bin" "stage2 缺失"
chk "deb 缓存自洽"    "sudo dpkg --dry-run -i $B/toolchain/deb/*.deb" "缺包：apt-get download 后放进 toolchain/deb"
chk "samgr 闭包"      "python3 $B/ohos-min/closure-audit.py $B/ohos-min/stage2/system/bin/samgr" "见 closure-audit.py 输出（缺库/缺符号）"
chk "hilogd 闭包"     "python3 $B/ohos-min/closure-audit.py $B/ohos-min/stage2/system/bin/hilogd" "见 closure-audit.py 输出（缺库/缺符号）"
chk "param 权限库"    "test -f $B/ohos-min/stage2/system/lib64/libparaperm_checker.z.so" "从 donor 拷 libparaperm_checker.z.so"
chk "parameter_contexts" "test -f $B/ohos-min/stage2/system/etc/selinux/targeted/contexts/parameter_contexts" "从 donor 拷 parameter_contexts"
chk "musl 搜索路径"   "test -f $B/ohos-min/stage2/system/etc/ld-musl-aarch64.path" "缺 ld-musl-aarch64.path，platformsdk 里的库会加载不到"
chk "qemu 装载烟测(samgr+hilogd)" "bash $B/toolchain/qemu-smoke.sh" "跑 toolchain/qemu-smoke.sh 看是哪个库/符号缺"

echo "[selfcheck] $ok 项通过，$bad 项缺失"
[ $bad -eq 0 ]
