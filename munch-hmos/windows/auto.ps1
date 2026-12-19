param(
  [string]$Img = 'boot-v25.img',
  [string]$Fallback = '',
  [int]$WatchSeconds = 420,
  [int]$MaxRuns = 2
)

# 无人值守上机状态机
# 设计原则：本脚本只做"读状态 + 推镜像 + 抓日志"，绝不向设备发送任何复位/关机指令。
# 设备侧自愈：镜像内 900s 硬超时看门狗 + ohos_boot 返回后 60s 自愈重启。

$base = 'C:\Users\Admin\munch-flash'
$b    = Join-Path $base 'bin'
$adb  = Join-Path $b 'adb.exe'
$fb   = Join-Path $b 'fastboot.exe'
$log  = Join-Path $base 'autopilot.log'

# 只认这一台：K40S(munch) 序列号。桌上可能插着别的设备（例如 OpenDuet 的 UEFI000001），
# 不加过滤就会把 adb reboot bootloader 打到别人身上。
$Serial = '21181a0d'
$script:PwshExe = 'C:\Users\Admin\AppData\Local\Doubao\User Data\sandbox_runtime\bases\443d029cf52a32ab98529bf54f395ce1\pwsh\pwsh.exe'
$script:ForeignSeen = ''

# ---- 单实例锁：绝不允许两个 autopilot 同时抢 COM 口/抢 fastboot ----
$script:Mtx = New-Object System.Threading.Mutex($false, 'Global\MunchAutoPilot_SingleInstance')
if (-not $script:Mtx.WaitOne(0)) {
  Add-Content -LiteralPath $log -Value ("{0}  !! 已有 autopilot 在跑，本实例退出（防双开抢口）" -f (Get-Date).ToString('MM-dd HH:mm:ss')) -Encoding UTF8
  exit 0
}

function Log($m) {
  $t = (Get-Date).ToString('MM-dd HH:mm:ss')
  Add-Content -LiteralPath $log -Value ("$t  $m") -Encoding UTF8
}

function Get-ComPort {
  $p = @([System.IO.Ports.SerialPort]::GetPortNames() | Where-Object { $_ -ne 'COM1' } | Select-Object -First 1)
  if ($p.Count -gt 0) { return $p[0] }
  return $null
}

function Get-DeviceState {
  $fAll = @(& $fb devices 2>$null)
  $f = $fAll | Where-Object { $_ -match ('^' + $Serial + '\s+fastboot') }
  if ($f) { return 'fastboot' }
  $aAll = @(& $adb devices 2>$null) | Where-Object { $_ -and $_ -notmatch '^List of devices' }
  $a = $aAll | Where-Object { $_ -match ('^' + $Serial + '\s+') }
  if ($a) {
    if ($a -match "`t(recovery|rescue|sideload)") { return 'android' }
    if ($a -match "`tdevice") { return 'android' }
    if ($a -match "`tunauthorized") { return 'unauthorized' }
  }
  # 记一次"桌上有别的 adb 设备"，方便排查，但绝不碰它
  $others = @($aAll | Where-Object { $_ -notmatch ('^' + $Serial + '\s+') } | ForEach-Object { ($_ -split "`t")[0] })
  if ($others.Count -gt 0) {
    $sig = ($others -join ',')
    if ($sig -ne $script:ForeignSeen) {
      $script:ForeignSeen = $sig
      Log "  注意: 检测到非目标 adb 设备 [$sig]，已忽略（只操作 $Serial）"
    }
  } else { $script:ForeignSeen = '' }
  if (Get-ComPort) { return 'ourkernel' }
  return 'none'
}

function Capture-Log([string]$port, [int]$seconds, [string]$outFile) {
  $sp = New-Object System.IO.Ports.SerialPort($port, 115200, 'None', 8, 'One')
  $sp.Encoding = [System.Text.Encoding]::UTF8
  $sp.ReadTimeout = 500
  $sw = New-Object System.IO.StreamWriter($outFile, $false, (New-Object System.Text.UTF8Encoding($false)))
  $sw.AutoFlush = $true
  try { $sp.Open() } catch {
    $sw.WriteLine('[autopilot] 串口打不开: ' + $_.Exception.Message)
    $sw.Close(); $sp.Dispose(); return
  }
  $deadline = (Get-Date).AddSeconds($seconds)
  while ((Get-Date) -lt $deadline) {
    try { $s = $sp.ReadExisting(); if ($s) { $sw.Write($s) } } catch { }
    Start-Sleep -Milliseconds 120
  }
  if ($sp.IsOpen) { $sp.Close() }
  $sp.Dispose(); $sw.Close()
}

function Judge-Log([string]$out) {
  # 老版本的判定串（[hello-svc]/init 已 fork/erofs 已挂到 /hos）对 v50+ 镜像已全部失效，
  # 改为直接调用 judge.ps1 —— 它的判据经过合成日志三分支实测。
  $jp = Join-Path $base 'judge.ps1'
  if (-not (Test-Path -LiteralPath $jp)) { Log '  (judge.ps1 缺失，跳过判读)'; return $false }
  $verdict = & $script:PwshExe -NoProfile -ExecutionPolicy Bypass -File $jp $out 2>&1
  $sum = $verdict | Where-Object { $_ -match '^\s+(samgr|参数权限|用户态)\s+:' }
  foreach ($l in $sum) { Log ('  ' + ($l -replace '\s+$','')) }
  return (($verdict | Where-Object { $_ -match 'samgr\s+:\s+\[OK\]' } | Measure-Object).Count -gt 0)
}
Log "=== autopilot 启动 img=$Img fallback=$Fallback watch=${WatchSeconds}s maxRuns=$MaxRuns ==="
$curImg = $Img          # 当前在用镜像。缺这一行 fastboot 会拿到目录路径，整轮必然 FAILED
$script:failStreak = 0
$run = 0
$lastKernelPing = (Get-Date).AddMinutes(-10)

while ($true) {
  $state = Get-DeviceState
  switch ($state) {
    'ourkernel' {
      if (((Get-Date) - $lastKernelPing).TotalSeconds -ge 300) {
        Log "→ 自编内核在跑($(Get-ComPort))，等设备侧自愈，不发送任何复位指令"
        $lastKernelPing = Get-Date
      }
      Start-Sleep -Seconds 10
    }
    'android' {
      & $adb -s $Serial reboot bootloader 2>$null | Out-Null
      Log '→ Android 在线，已 adb reboot bootloader'
      Start-Sleep -Seconds 15
    }
    'fastboot' {
      $run++
      $stamp = (Get-Date).ToString('MMdd-HHmmss')
      $out = Join-Path $base ("auto-run-$run-$stamp.log")
      Log "→ fastboot boot $curImg（第 $run 轮）"
      $fbOut = & $fb -s $Serial boot (Join-Path $base $curImg) 2>&1
      $tail = $fbOut | Where-Object { $_ -match 'OKAY|FAILED|Finished|Booting|Sending' }
      foreach ($l in $tail) { Log ("  fb: " + $l) }
      $port = $null
      for ($i = 0; $i -lt 90; $i++) { $port = Get-ComPort; if ($port) { break }; Start-Sleep -Seconds 1 }
      if ($port) {
        Log "→ 串口 $port 已枚举，抓 ${WatchSeconds}s → $out"
        Capture-Log $port $WatchSeconds $out
        $passed = Judge-Log $out
        if ($passed) {
          Log '  ✅ 本轮达标（samgr 已常驻）'
          $script:failStreak = 0
        } else {
          $script:failStreak++
          Log "  ✗ 本轮未达标（连续 $($script:failStreak) 轮）"
          if ($Fallback -and $script:failStreak -ge 2 -and $curImg -ne $Fallback) {
            $curImg = $Fallback
            $script:failStreak = 0
            Log "  → 连续 2 轮未达标，自动切换镜像到 $curImg"
          }
        }
      } else {
        Log '→ 90s 内串口未枚举，设备可能已回落原系统'
      }
      if ($MaxRuns -gt 0 -and $run -ge $MaxRuns) { Log '达到 MaxRuns，退出'; break }
      Start-Sleep -Seconds 5
    }
    'unauthorized' {
      Log '→ adb 未授权（无法自动点授权），等 60s'
      Start-Sleep -Seconds 60
    }
    default {
      if (((Get-Date) - $lastKernelPing).TotalSeconds -ge 300) {
        Log '→ 设备不在线（无 fastboot/adb/串口），继续等待上线'
        $lastKernelPing = Get-Date
      }
      Start-Sleep -Seconds 10
    }
  }
}
