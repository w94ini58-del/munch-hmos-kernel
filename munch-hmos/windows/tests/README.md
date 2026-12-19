# judge.ps1 回归用例

三份合成日志，覆盖 `judge.ps1` 的结论分支。改动判读逻辑后必须重跑：

| 文件 | 模拟场景 | 期望结论 |
|---|---|---|
| `t-ok.log` | binderfs 挂载 + 链接 + 版本 + init/hello2 mmap 全通，samgr 无退出 | `samgr [OK] 已常驻` |
| `t-mmapbad.log` | binder 能开、版本对，但 mmap 失败（ENOMEM），samgr exit 255 | `samgr [!!] binder mmap 失败` |
| `t-newroot.log` | init mmap 三条件齐，samgr 仍 exit 1 | `samgr [!!] 三条件齐但仍退出` |

验证命令（Windows）：

```powershell
.\judge.ps1 tests\t-ok.log
.\judge.ps1 tests\t-mmapbad.log
.\judge.ps1 tests\t-newroot.log
```
