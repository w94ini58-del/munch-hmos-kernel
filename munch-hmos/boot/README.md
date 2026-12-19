# boot/ 源码版本谱系

`init` 是自研的 PID 1，跑在 ramdisk 里（不在 erofs 中），用 `aarch64-linux-gnu-gcc`
静态链接，与 `drm-paint9.c` / `touch-read.c` / `binder-test.c` / `erofs-test.c` /
`ohos-boot.c` 一起编成单二进制。构建入口见 `../toolchain/build.sh`。

## 关键版本与实机结论

| 版本 | 关键改动 | 实机结论 |
|---|---|---|
| v10 / v11 | 早期骨架 | 串口可通 |
| v12–v16 | 显示链路调研（DRM / fbdev 交替试） | 屏不亮，定位到必须走 modeset |
| **v17** | DRM setCRTC 点 DSI-1 + 六色横带 | **✅ 屏亮**（用户实拍确认） |
| v18–v20 | 触控 `fts_ts` → `/dev/input/event2` | **✅ 触控可用** |
| **v21** | `binder_nodes_setup()`：binderfs 挂载 + `/dev/binder` 链接 + mknod 兜底 | binder 节点就绪，但 samgr 仍 `set context fail` |
| **v22** | v21 + binder mmap 实测探针（12 行） | 待上机（v55/v56） |

## v21 → v22 的确切差异

只在 `binder_nodes_setup()` 末尾的「打开 `/dev/binder` 成功」分支里，多做一次：

```c
long ps = sysconf(_SC_PAGESIZE);
size_t msz = (size_t)(1024 * 1024) - (size_t)ps * 2;   /* = 1040384，对齐 4K */
void *m = mmap(0, msz, PROT_READ, MAP_PRIVATE | MAP_NORESERVE, fd, 0);
```

原因：samgr 的 `BinderInvoker::OpenDriver()` 是三个硬条件串联，任一步失败都会让
`IPCSkeleton::SetContextObject` 返回 false，日志只打一句 `SAMGR: set context fail!`，
看不出是哪一步。三个条件是：

1. `open("/dev/binder")` 成功
2. `ioctl(BINDER_VERSION)` 且 `protocol_version == 8`
3. `mmap(0, 1040384, PROT_READ, MAP_PRIVATE|MAP_NORESERVE, fd, 0)` 成功

同时修正了启动行版本标识（`v21` → `v22`），否则读日志会把两版搞混。

## 已排除的假设（别再重复走）

- **ashem 不是瓶颈**：`/proc/misc` 里 minor=60，`SET_NAME/SET_SIZE/GET_SIZE` 全 rc=0。
- **`libfaultloggerd.z.so` 缺失不是阻塞**：实测把它从 stage2 拿掉，samgr 在 qemu 里照样
  跑满 25785 行到 SIGSEGV（qemu 限制），musl 对缺失的 NEEDED 是容忍的。
- **参数权限链已打通**（v51）：`Invalid setParamCheck` / `Forbidden` 全归零，
  `SAMGR: set samgr ready ret : succeed` 已出现。真因是缺 donor 真的
  `libparaperm_checker.z.so` + `parameter_contexts`，不是 dac 规则也不是 uid。
- **内核侧 binder 是编进去的**：Image 里有 `binderfs`、`binder-control`、
  `binder_mmap`、`binder_alloc_mmap_handler` 字符串。

## 判读入口

一轮上机后不要手抄日志，直接跑 `../windows/judge.ps1`，它把结论归到六个分支之一。
