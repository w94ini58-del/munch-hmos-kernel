# 开工指南：五分钟恢复环境

拿到 `munch-hmos-STAGE1-20261219.tar.gz` 后，不用回忆上下文即可接着干。

---

## 一、包里有什么

```
00-START-HERE.md        本文件
docs/README-ARCHIVE.md  核心：证明了什么 / 卡在哪 / 已排除假设
src/                    全部源码（boot/ tools/ windows/ device/ kernel/ ir*/ reference/）
userland/stage2/        35MB 完整用户态树（改完直接 mkfs.erofs）
userland/erofs/         ohos17..22 六个里程碑镜像
toolchain/              build.sh setup-env.sh selfcheck.sh qemu-smoke.sh + debs/（40MB 离线缓存）
kernel/                 kernel.patch(.b64) resume.sh ensure-toolchain.sh port-ohos-binder.py
logs/                   各阶段编译日志
fetch-references.sh     一条命令拉回 oh-port 三个仓（已钉 commit）
MANIFEST.sha256         1039 个文件的校验
```

---

## 二、包里没有的（都能重建）

| 缺的东西 | 怎么回来 |
|---|---|
| `boot-v50..v56.img`（各128MB） | Windows `C:\Users\Admin\munch-flash\`；CDN：v56 `https://aka.doubaocdn.com/s/f26qlfsGaf` |
| 其余 erofs | `mkfs.erofs -zlz4hc -T 0 --all-root <out> userland/stage2` |
| donor 全量树（33GB） | 华为 Pura 70 Pro+ HBN-AL10 **7.0.0.107 base OTA** 重解 |
| oh-port 三个参考仓 | `./fetch-references.sh` |
| 交叉编译器本体 | `bash toolchain/setup-env.sh` 从 `toolchain/debs/` 离线恢复 |

---

## 三、五分钟恢复环境（云主机 vm）

```bash
tar xzf munch-hmos-STAGE1-20261219.tar.gz -C ~/
mv ~/munch-hmos-STAGE1-20261219 ~/harmony-munch-stage1

bash ~/harmony-munch-stage1/toolchain/setup-env.sh
bash ~/harmony-munch-stage1/toolchain/selfcheck.sh     # 14 项自检

mkdir -p ~/harmony-munch/ohos-min
cp -r ~/harmony-munch-stage1/userland/stage2 ~/harmony-munch/ohos-min/
cp ~/harmony-munch-stage1/userland/erofs/*.erofs ~/harmony-munch/ohos-min/

cd ~/harmony-munch-stage1
./toolchain/build.sh v57 src/boot/init-v22.c ~/harmony-munch/ohos-min/ohos22.erofs
# 产物 out_image/boot-v57.img，末尾打印 sha256
```

**铁律**：工具链、内核头、产物必须落持久卷（`/home/user/harmony-munch/{toolchain,hdr,build}`），**不许用 `/tmp`、不许依赖 `/usr` 里 apt 装的包**。

---

## 四、调试入口速查

| 要做的事 | 命令/文件 |
|---|---|
| 看无人值守进度 | `Get-Content C:\Users\Admin\munch-flash\autopilot.log -Tail 20` |
| 判读一轮结果 | `cd C:\Users\Admin\munch-flash; .\judge.ps1` |
| 设备此刻在哪 | `adb devices` / `fastboot devices` / 串口（COM4=自编内核） |
| 改用户态服务 | `userland/stage2/system/etc/init.cfg` |
| 改 init | `src/boot/init-v22.c`（`binder_nodes_setup()` 在 1042 行） |
| 打 erofs | `mkfs.erofs -zlz4hc -T 0 --all-root <out> stage2` |
| 核对镜像内文件 | `fsck.erofs --extract=`（**不能加 `--quiet`**） |
| 查镜像内有无某文件 | `find -printf '%y %p -> %l'`（`-e` 会漏断链） |

小陷阱：中文串比对用 `grep -ac`，**不能用 `strings`**（UTF-8 会被当二进制打散）。

---

## 五、接到下一阶段

路线 B：OpenHarmony 6.x + Linux 5.10/6.6（sm8250 主线）+ Mesa freedreno（Adreno 650）+ 官方 display HDI。
参考仓一加 6T（SDM845）已跟到 OH 6.0，`soc_qualcomm/sdm845/hardware/display` 的 display HDI 可直接改名复用。
第一件事：手机上线量 `super` 空闲空间（`lpdump`）。
