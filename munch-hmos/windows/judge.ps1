param([string]$Log = '')
# judge.ps1 —— 一轮串口日志的自动判读
# 用法: .\judge.ps1                      判最新的 auto-run-*.log
#       .\judge.ps1 auto-run-1-1219-194840.log
Set-Location 'C:\Users\Admin\munch-flash'
if ([string]::IsNullOrWhiteSpace($Log)) {
    $Log = (Get-ChildItem auto-run-*.log | Sort-Object LastWriteTime -Descending | Select-Object -First 1).Name
}
if (-not (Test-Path $Log)) { "找不到日志: $Log"; exit 1 }

function C([string]$pat) {
    (Select-String -Path $Log -Pattern ([regex]::Escape($pat)) -AllMatches -ErrorAction SilentlyContinue | Measure-Object).Count
}
function Mark([int]$n) { if ($n -eq 0) { 'OK ' } else { '!! ' } }

$lines = Get-Content $Log
$size = (Get-Item $Log).Length

""
"========== $Log =========="
"大小: {0:N0} 字节 / {1} 行" -f $size, $lines.Count

""
"[内核与用户态]"
"  ServiceStart 次数 : " + (C 'ServiceStart starting:')
$heal = C '[heal] ohos_boot 返回'
if ($heal -gt 0) { "  ohos_boot         : 已返回（异常，用户态没撑住）" } else { "  ohos_boot         : 未返回（正常，用户态在跑）" }

""
"[参数权限链 —— 全部应为 0]"
foreach ($p in 'Invalid setParamCheck','Failed to get workspace size','Invalid workSpace','Forbid to set parameter') {
    $n = C $p
    "  {0}{1,-34} {2}" -f (Mark $n), $p, $n
}

""
"[binder —— v52+ 验证点]"
foreach ($p in '[binder] binderfs 已挂载','[binder] /dev/binder 可用','[binder] 打开 /dev/binder 失败','[binder] 已建链接','[binder] 已 mknod','[binder] /proc/misc 里没有') {
    "  {0,-38} {1}" -f $p, (C $p)
}
# mmap 必须按「成功/失败」分开数，否则成功行也会被算成失败
$initMmapOk  = (Select-String -Path $Log -Pattern '\[binder\] mmap \d+ ok' -ErrorAction SilentlyContinue | Measure-Object).Count
$initMmapBad = (Select-String -Path $Log -Pattern '\[binder\] mmap \d+ 失败' -ErrorAction SilentlyContinue | Measure-Object).Count
$predLines   = Select-String -Path $Log -Pattern 'binder 探针：' -ErrorAction SilentlyContinue
$predMmapOk  = ($predLines | Where-Object { $_.Line -match '探针：mmap \d+ ok' } | Measure-Object).Count
$predMmapBad = ($predLines | Where-Object { $_.Line -match '探针：mmap \d+ 失败' } | Measure-Object).Count
"  {0,-38} {1}" -f 'init  mmap ok',  $initMmapOk
"  {0,-38} {1}" -f 'init  mmap 失败', $initMmapBad
"  {0,-38} {1}" -f 'hello2 mmap ok',  $predMmapOk
"  {0,-38} {1}" -f 'hello2 mmap 失败', $predMmapBad
"  {0,-38} {1}" -f 'binder 探针总行数', ($predLines | Measure-Object).Count
foreach ($p in 'binder 探针：/dev/binder 不存在','binder 探针：/dev/binder 打不开') {
    $n = C $p; if ($n -gt 0) { "     ! {0} x{1}" -f $p, $n }
}
foreach ($l in ($predLines | Where-Object { $_.Line -match '探针：' } | Select-Object -Last 2)) {
    "     原文: " + ($l.Line -replace '\s+$','')
}

""
"[samgr]"
foreach ($p in 'SAMGR: main called','SAMGR: set context fail','SAMGR: set samgr ready ret : succeed','SAMGR: set samgr ready ret : failed','JoinWorkThread error','Child process samgr') {
    "  {0,-46} {1}" -f $p, (C $p)
}
Select-String -Path $Log -Pattern 'Child process samgr\(pid (\d+)\) exit with code : (\d+)' -AllMatches |
    ForEach-Object { foreach ($m in $_.Matches) { "  退出: pid={0} code={1}" -f $m.Groups[1].Value, $m.Groups[2].Value } }

""
"[hilogd 的 samgr 依赖噪声 —— samgr 起来后应归零]"
"  samgr is not exist now : " + (C 'samgr is not exist now')

""
"[进程存活]"
$hb1 = 0; $hb2 = 0
Select-String -Path $Log -Pattern '\[hello\] 心跳 #(\d+)' -AllMatches | ForEach-Object { foreach ($m in $_.Matches) { if ([int]$m.Groups[1].Value -gt $hb1) { $hb1 = [int]$m.Groups[1].Value } } }
Select-String -Path $Log -Pattern '\[hello2\] 心跳 #(\d+)' -AllMatches | ForEach-Object { foreach ($m in $_.Matches) { if ([int]$m.Groups[1].Value -gt $hb2) { $hb2 = [int]$m.Groups[1].Value } } }
"  hello 最高心跳  : $hb1"
"  hello2 最高心跳 : $hb2"
$probe = Select-String -Path $Log -Pattern '用户态进程' | Select-Object -Last 1
if ($probe) { "  最后进程表: " + $probe.Line }

""
"[结论]"
$ctxFail = C 'SAMGR: set context fail'
$joinErr = C 'JoinWorkThread error'
$mainCalled = C 'SAMGR: main called'
$paramBad = (C 'Invalid setParamCheck') + (C 'Forbid to set parameter')
$binderOk = (C '[binder] /dev/binder 可用') + (C '[binder] 已建链接') + (C '[binder] 已 mknod')
$mmapOk = $initMmapOk + $predMmapOk
$mmapBad = $initMmapBad + $predMmapBad
$probeNoDev = C 'binder 探针：/dev/binder 不存在'

$samgrExit = (Select-String -Path $Log -Pattern 'Child process samgr\(pid \d+\) exit with code' -ErrorAction SilentlyContinue | Measure-Object).Count

if (($mainCalled -gt 0) -and ($ctxFail -eq 0) -and ($joinErr -eq 0) -and ($samgrExit -eq 0)) {
    "  samgr     : [OK] 越过 set context / JoinWorkThread，已常驻"
} elseif ($mmapBad -gt 0) {
    "  samgr     : [!!] binder mmap 失败 -> 内核 mmap/地址空间，不是库问题（见上 init/hello2 mmap 失败行）"
} elseif ($mmapOk -gt 0) {
    "  samgr     : [!!] mmap 三条件齐但 samgr 仍退出 -> 不是 /dev/binder 问题，查 AsObject/进程骨架/退出码"
} elseif (($ctxFail -eq 0) -and ($joinErr -eq 0) -and ($samgrExit -gt 0)) {
    "  samgr     : [!!] 没报 context/Join 错但进程仍退出 x$samgrExit -> 新根因，看退出码与 hilog"
} elseif ($binderOk -gt 0) {
    "  samgr     : [!!] binder 节点已就绪但 samgr 仍退出 -> 查 BINDER_VERSION 与 mmap"
} elseif ($probeNoDev -gt 0) {
    "  samgr     : [!!] 服务进程里 /dev/binder 根本不存在 -> init 建的节点没活到服务阶段"
} else {
    "  samgr     : [!!] binder 节点未就绪 -> 看上面 binder 段"
}
if ($paramBad -eq 0) { "  参数权限  : [OK] 全链路放行" } else { "  参数权限  : [!!] 仍有拒绝" }
if ($hb1 -gt 5) { "  用户态    : [OK] hello 心跳 $hb1 次" } else { "  用户态    : [!!] hello 心跳异常 ($hb1)" }
""
