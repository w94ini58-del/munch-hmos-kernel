# munch-hmos-kernel

Redmi K40S（munch / SM8250-AC）跑鸿蒙（HarmonyOS NEXT）的内核构建流水线。目标降级为「能开机、屏亮、触控可用」。

## 这条链是什么

- 基座：LineageOS `android_kernel_xiaomi_sm8250`，分支 `lineage-23.2`，钉死在 commit `71b13e62f`（Linux 4.19.325）
- 改动：OpenHarmony 的 binder 扩展（`access_tokenid` 驱动 + `binder_sender_info`）+ 缺失的 `scripts/min-tool-version.sh`，全部压进 `kernel.patch.gz.b64`
- 配置：`kona-perf_defconfig` + `debugfs.config` + `xiaomi/sm8250-common.config` + `xiaomi/munch.config` 四段合成，再打开 `ACCESS_TOKENID`、`BINDER_SENDER_INFO`，关掉 `IKHEADERS` 与 `LOCALVERSION_AUTO`
- 产物：`Image`，作为 Release 资产发布，可直接下载

## 为什么要放到 Actions 上编

本地环境只有 2 核 3G，且宿主机 `/home/user` 是网络型文件系统（遍历 2.9 万个 `.c` 要 93 秒），加上环境会周期性重启把本地盘清空。Actions 的磁盘和会话稳定性都更好。

## 选屏注意

内核只认 cmdline：`msm_drm.dsi_display0=qcom,mdss_dsi_<面板名>:config0`。不传就走 `qcom,dsi-default-panel`，而 stock dtb 里那指向 `qcom,mdss_dsi_sim_video`（仿真面板），屏不会亮。
