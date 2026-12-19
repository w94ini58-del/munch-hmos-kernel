# 版本台账（2026-12-19）

boot.img 统一 134,217,728 字节（128MiB，stock 分区大小），全部只走 `fastboot boot`。

| 镜像 | sha256（前 32） | 说明 | 结果 |
| --- | --- | --- | --- |
| v17 | `…` | DRM SETCRTC 点屏 | 六色横带成功（实拍确认） |
| v18–v20 | `…` | 触控 `fts_ts`→event2 | 通过 |
| v21 | `…` | binder IPC 自测 | `protocol=8`，`ASHMEM_SET_SIZE ENOTTY`（不影响） |
| v22 | `…` | loop+erofs 只读挂载 | 通过 |
| v23 | `…` | 非 pidns 起华为 init | init 存活但日志进不了串口 |
| v24 | `7cbe359555dbee75` | 加 kmsg 泵 | init 判 bootfail → reboot 死循环，锁死设备 |
| v25 | `2115bad580027539` | 去 unshare + 最小 cfg | init `exit(0)` 零日志 → 证明必须 PID 1 |
| v27 | `2b53d39b0d2818ef` | unshare(CLONE_NEWPID) 恢复 | `Start init first stage.` + hello 心跳 252s |
| v28 | `d0bee9fc1bc76a00…` | 摘掉 ueventd | 3 进程，双心跳 210s |
| v29 | `4a9809e744c53568` | 拉入真 hilogd | `exit with code : 127` → 定位到 bionic libffrt |
| v30 | `2a73114905ea1f76…` | 换 ffrt 替身 | **ramdisk 漏了 /init，panic，有缺陷勿用** |
| v31 | `4a36b6322c19c69c…` | 补 `ffrt_get_current_coroutine_stack` | 被 v32 取代 |
| v32 | `c47eb093130fa00507a84533c809cec63b3ab38c833a187dfd5b443cdba77412` | 看门狗前移 + `/data` 文件日志 | **未取得实机证据**（13:19–13:29 四次 `fastboot boot` 后串口均未枚举，手机随即没电） |
| v33 | `2c39365c390ea1a0f39d9a5d90828e35762c719d1c3f23e55104c1b2bc71b907` | v32 + userdata 挂到 `/data` + 90s 后背光降到 15% + `init.cfg` 补 `/data/log/dict` 等目录 | 待上机 |

## 核验方法（每次打完全跑一遍）

```sh
python3 userland/check-boot.py boot-vNN.img     # 头/内核/ramdisk/erofs/init ELF 自洽
fsck.erofs --extract=/tmp/ex ohos.erofs         # 不能加 --quiet
```

## 待办

- v32/v33 实机验收（hilogd 在真机上能否产出 hilog 文件）
- `etc/selinux`（11MB policy）未装，`restorecon` 只能靠 init 容错
- `device.conf` 三个待实测值：`ro.vndk.version`、remoteproc 名、挖孔几何
- 振动：stock `awinic,aw8697_haptic` vs 驱动 `awinic,awinic_haptic`（实际 AW86927）不匹配
- 整机鸿蒙与 128MB `boot.img` 的矛盾未解（donor 四分区合计 ~7.4GB）
