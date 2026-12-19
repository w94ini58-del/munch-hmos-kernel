# 第一阶段结项：K40S 跑鸿蒙（4.19 + donor 逆向）

结项时间：2026-12-19
定性：**技术验证成功，产品目标未达成。** 路线到不了桌面，工程上封存，不是失败。

---

## 一、证明了什么（全部有实机证据）

| 能力 | 结论 |
|---|---|
| 自编内核在 K40S 启动 | ✅ 六色横带点屏（实拍确认） |
| 显示通路 | ✅ DRM/KMS modeset，面板 `1080x2400x60x183357cmd` |
| 触控通路 | ✅ `fts_ts` → `/dev/input/event2` 可读坐标 |
| 串口 | ✅ USB gadget `0483:5740` → COM4 |
| 最小用户态 | ✅ PID1 自研 init + donor erofs，心跳连跑 216 秒 |
| loop + erofs | ✅ initramfs 内 loop 挂 erofs 成功 |
| 华为 init 起得来 | ✅ `Start init first stage.` / `ServiceStart ueventd` / 用户态 pid=3 |
| hilogd | ✅ 真机 `hilog -x` 读回，生产日志 2869B→6070B |
| 参数权限链 | ✅ 补 `libparaperm_checker.z.so` + `parameter_contexts` 后四类报错归零 |
| samgr 走到初始化 | ✅ `main called` → `Enter init` → `set samgr ready ret : succeed` |
| **samgr 常驻** | ❌ `set context fail!` + `JoinWorkThread error` → exit 255 |
| **进桌面** | ❌ 结构上不可达 |

关键参数：序列号 `21181a0d`；背光 max 2047；ashmem minor=60；binder `BINDER_VERSION=0xC0046209` 要求版本 8；`IPC_MMAP_SIZE=1040384`。

---

## 二、卡点（重启从这里接）

```
IPCSkeleton::SetContextObject() 返回 false  → "set context fail!"
IPCSkeleton::JoinWorkThread 拿不到 invoker → "JoinWorkThread error"
      ↳ 同一根因：BinderInvoker::OpenDriver() 失败
```

`OpenDriver()` 三条件：`open("/dev/binder")` → `ioctl(BINDER_VERSION)==8` → `mmap(1040384)`。
v52 起已在 init 里挂 binderfs 并建节点，v55/v56 加了 mmap 与 samgr 存活探针，**未上机验证**。

判读：`windows/judge.ps1` 六分支（全通 / mmap 失败 / mmap 齐但退出 / 节点就绪仍退出 / 节点不存在 / 节点未就绪）。

---

## 三、为什么到不了桌面（结构性，别再试）

1. OpenHarmony 标准系统是**四分区模型**：`boot.img` + `system.img`(→`/usr`) + `vendor.img`(→`/vendor`) + `userdata.img`(→`/data`)，init 按 `required.fstab`/cmdline 挂载。单镜像 128MB 没有 `/system` 的位置。
2. **4.19 低于 OH 基线（5.10/6.6）**，HDF 补丁只为后者出；`CONFIG_DRIVERS_HDF` 是标准系统驱动底座。
3. **donor 逆向路线天花板就在 samgr 这类点上**：华为用户态按自家构建环境编的，每处都要手工填洞。社区路线自己编源码，这些洞天然不存在。

合理终点 = 「内核就绪 + 最小用户态验证」。已达成。

---

## 四、已排除的假设（重走要浪费几天）

1. `libfaultloggerd.z.so` 缺失**不是**阻塞 —— musl 容忍缺失 NEEDED，qemu 跑满 25785 行
2. ashmem 不是瓶颈 —— `SET_NAME/SET_SIZE/GET_SIZE` 全 rc=0
3. 内核侧 binder 已编入 —— Image 里 `binderfs`/`binder_mmap` 符号齐全
4. `/dev/access_token_id` 不需要建 —— 4.19 无 `BINDER_FEATURE_SET`
5. uid/gid 链完整 —— samgr=5555，四个 gid 全在 `system/etc/group`
6. 华为 init 必须是 PID 1 —— 非 PID1 时 1 秒 exit(0)
7. mount namespace 没问题 —— `binder_nodes_setup()` 在 `unshare(CLONE_NEWPID)` 之前，全程无 `CLONE_NEWNS`
8. `/data` f2fs 挂不上属正常 —— userdata 被 metadata 加密，退化 tmpfs 不影响 boot
9. 历史弯路：本地编内核、`mount -t erofs -o loop`、fbdev 单独点屏、拷华为 bionic 库（127）、自研 ffrt shim（SIGBUS）

---

## 五、仓库里有什么、缺什么

已在本仓：`boot/init-v22.c`（1143 行）及 README 版本谱系、`boot/{hello-svc.c,paramtest.c,paraperm-shim.c}`、`munch-hmos/toolchain/*`（build/setup-env/selfcheck/qemu-smoke）、`munch-hmos/tools/closure-audit.py`、`munch-hmos/windows/{auto.ps1,judge.ps1,tests}`。

未入库（体积原因，见交付的开工包 `munch-hmos-STAGE1-20261219.tar.gz`）：
- `boot/init-v5..v21.c`（17 个历史版本，约 370KB）
- 各版 erofs（ohos1..22，共 207MB）、`boot-v50..v56.img`（各 128MB）
- donor 全量用户态树（33GB，可由华为 HBN-AL10 7.0.0.107 base OTA 重解）

---

## 六、下一阶段（路线 B，通往桌面）

```
OpenHarmony 6.x + Linux 5.10/6.6 (sm8250 主线) + Mesa freedreno (Adreno 650) + 官方 display HDI
```

参考仓（已钉 commit，`oh-port/fetch-references.sh`）：
- `openharmony-dg/device_board_qualcomm` @ `b04d7167` — 一加 6T / SDM845，跟到 OH 6.0
- `openharmony-dg/device_soc_qualcomm` @ `39c71fb9` — `sdm845/hardware/{display,gpu}` 现成 display HDI
- `openharmony-dg/vendor_qualcomm` @ `839c2f70`

关键口子：OH 挂哪个块设备由 **kernel cmdline 的 `ohos.required_mount.*`** 决定（一加 6T 的 `bootimg.cfg` 可证），不是编译期焊死的 —— 这是能否保住「不动分区表」约束的关键。

体量真值：system 1.6GB + vendor 512MB，boot.img 仅 20MB。

**下一步第一件事**：手机上线后量 `super` 空闲空间（`lpdump`）。≥2.5GB 则「往死区写 + loop 挂载」方案成立。
