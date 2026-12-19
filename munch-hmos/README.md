# munch-hmos — Redmi K40S (munch) 跑鸿蒙

Redmi K40S / SM8250-AC / 22021211RC（adb+fastboot 序列号 `21181a0d`）上跑 OpenHarmony 用户态的实验工程。
**全程只 `fastboot boot`，不写任何分区，失败自动回原系统。**

## 路线

1. **内核**：LineageOS sm8250 的 Linux `4.19.325` + 鸿蒙 binder 补丁，GitHub Actions 云端编 `Image`
   （仓库 [`w94ini58-del/munch-hmos-kernel`](https://github.com/w94ini58-del/munch-hmos-kernel)，
   基线 `71b13e62f057a649b77fe4062feb73ee72ad609c` + `kernel.patch`，merge_config 出 Image）
2. **ramdisk**：自写 static init（本目录 `boot/init-v11.c`）+ `test.erofs`（erofs 冒烟）+ `ohos.erofs`（裁剪的鸿蒙 system）
3. **打包**：`tools/pack-boot.py` 把内核与 ramdisk 塞回 stock `boot.img` 头（AOSP v3，128MB），
   并用 `--cmdline` 传参（`fastboot boot` 唯一能带参数的通道）
4. **上机**：`fastboot boot boot-vNN.img`，靠 USB CDC-ACM（`VID_0483:PID_5740`，Windows 上枚举成 COM4）抓串口

## 已完成（有实机证据）

| 阶段 | 版本 | 证据 |
| --- | --- | --- |
| 点屏 | v17 | 六色横带（DRM `SETCRTC`，非 fbdev） |
| 触控 | v18–v20 | `fts_ts` → `/dev/input/event2` |
| binder | v21 | `BINDER_VERSION rc=0 protocol=8`、`SET_CONTEXT_MGR rc=0` |
| erofs | v22 | loop 文件 → erofs 只读挂载 |
| 鸿蒙 init 当 PID 1 | v27 | `Start init first stage.`、拉起自制 hello，心跳 252s |
| 多服务 | v28 | `用户态进程 3 个: 1:init 2:hello 3:hello2` |
| 日志通道 | v32/v33 | 见下 |

## 三条踩坑教训（务必先读）

1. **华为 init 硬性要求自己是 PID 1**。同一 PID 命名空间里起它（pid=568）会立刻 `exit(0)`、零日志；
   必须 `unshare(CLONE_NEWPID)` + 子进程内重新 mount proc/sysfs 后 `execve("/system/bin/init")`。
2. **不能原样搬华为的 bionic 编译库**。`libffrt.so` 是按 bionic 编的，`DT_NEEDED` 里有
   `libcutils.so`/`libc_secshared.so`/`libutilscallstack.so`，UND 里有 104 个 `std::__1` 符号、
   `__android_log_vprint`、`atrace_*`，在 musl 下必然 `exit 127`。解法见 `userland/ffrt-shim.c`
   （自写 musl 版替身，只实现被引用的 `ffrt_*` 入口）。
3. **没有串口就没有可观测性**。ramdisk 里一定同时放 `/init`、`/test.erofs`、`/ohos.erofs`
   （漏掉 init 会直接 panic 且一个字符都不出），并且 init 要把日志同时写 `/data/media/0/munch-boot.log`。

## 构建

```sh
# 1. 内核 Image：Actions 产出（或本地交叉编，见 kernel 仓库 workflow）
# 2. init（aarch64 static）
aarch64-linux-gnu-gcc -static -O2 -idirafter /tmp/hdr/include \
  -o /tmp/init-vNN boot/init-v11.c boot/drm-paint9.c boot/touch-read.c \
     boot/binder-test.c boot/erofs-test.c boot/ohos-boot.c
# 3. userland 树 → erofs（只带 lz4）
mkfs.erofs -zlz4hc -T 0 --all-root ohos.erofs stage/
# 4. initramfs：/init + /test.erofs + /ohos.erofs
(cd /tmp/rd && find . -depth -print | cpio -o -H newc | gzip -9) > initramfs.cpio.gz
# 5. 打包
python3 tools/pack-boot.py stock-boot.img Image boot-vNN.img --ramdisk initramfs.cpio.gz \
  --cmdline "console=tty0 console=ttyGS0,115200n8 loglevel=8 ignore_loglevel panic=300 munch_hdr=1 ohos.boot.hardware=munch ohos.boot.slot=_a default_boot_device=/dev/block/by-name/super"
# 6. 独立核查
python3 userland/check-boot.py boot-vNN.img
```

## donor

华为 Pura 70 Pro+（HBN-AL10）`7.0.0.107` 全量 base OTA：
`http://update.dbankcdn.com/download/data/pub_13/HWHOTA_hota_900_9/6e/v3/v8JuxUb2TBejup8P2vgrrQ/full/update_full_base.zip`
解出 54 个分区，四个主分区是未压缩 erofs。`userland/collect.py` 算 ELF 闭包，`stage.py` 铺树。

## 离线验证（无需真机）

`evidence/` 里是用 qemu-user 直接跑 donor `hilogd` 的结果：musl 装载器 + `libffrt.so` 替身下
**无未解析符号、无 exit 127**，`Begin to hilogd !` → `Server started to listen !`，
还写出了 `/data/log/hilog/hilog_diag.log` 与字典 zip。这条离线路子比刷机快一个量级，改库之后先跑它。

```sh
qemu-aarch64-static -L <root> <root>/system/bin/hilogd     # 配 /dev/unix/socket/hilog* 更能看清
```

## 目录

- `boot/` — 自写 PID 1 init（v11 = v33 镜像在用的版本）与各阶段器件代码
- `tools/` — boot.img 打包
- `userland/` — ffrt 替身、裁剪树脚本、erofs/boot 核查脚本、`init.cfg`
- `evidence/` — 离线验证输出
- `windows/` — 上机无人值守脚本（`auto.ps1`，只对序列号 `21181a0d` 动作）
