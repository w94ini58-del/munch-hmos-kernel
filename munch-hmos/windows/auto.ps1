param(
  [string]$Img = 'boot-v25.img',
  [int]$WatchSeconds = 420,
  [int]$MaxRuns = 2
)

# 无人值守上机状态机
# 设计原则：本脚本只做"读状态 + 推镜像 + 抓日志"，绝不向设备发送任何复位/关机指令。
# 设备侧自愈：v25 起 OHOS init 与宿主同 PID 命名空间，它要重启就真能重启；另有 420s 兜底看门狗。

$base = 'C:\Users\Admin\munch-flash'
$b    = Join-Path $base 'bin'
$adb  = Join-Path $b 'adb.exe'
$fb   = Join-Path $b 'fastboot.exe'
$log  = Join-Path $base 'autopilot.log'

# 只认这一台：K40S(munch) 序列号。桌上可能插着别的设备（例如 OpenDuet 的 UEFI000001），
# 不加过滤就会把 adb reboot bootloader 打到别人身上。
$Serial = '21181a0d'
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
  $txt = ''
  if (Test-Path -LiteralPath $out) { $txt = Get-Content -LiteralPath $out -Raw -Encoding UTF8 }
  if ($txt -match 'erofs 已挂到 /hos') { Log '  判定: erofs 挂载 OK' }
  if ($txt -match 'init 已 fork') { Log '  判定: 原生 init 已被拉起' }
  if ($txt -match '\[hello-svc\]') { Log '  判定: 达标 —— init 成功拉起了我们的服务（用户态跑通）' }
  if ($txt -match '\[probe') { Log '  判定: 探针有输出' }
  if ($txt -match 'init 退出|被信号') { Log '  判定: 原生 init 死掉（见日志退出码/信号）' }
  $ms = [regex]::Matches($txt, 'init 存活 (\d+)s')
  if ($ms.Count -gt 0) {
    $mx = 0
    foreach ($m in $ms) { $v = [int]$m.Groups[1].Value; if ($v -gt $mx) { $mx = $v } }
    Log "  判定: init 存活至 ${mx}s"
  }
}

Log "=== autopilot 启动 img=$Img watch=${WatchSeconds}s maxRuns=$MaxRuns ==="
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
      Log "→ fastboot boot $Img（第 $run 轮）"
      $fbOut = & $fb -s $Serial boot (Join-Path $base $Img) 2>&1
      $tail = $fbOut | Where-Object { $_ -match 'OKAY|FAILED|Finished|Booting|Sending' }
      foreach ($l in $tail) { Log ("  fb: " + $l) }
      $port = $null
      for ($i = 0; $i -lt 90; $i++) { $port = Get-ComPort; if ($port) { break }; Start-Sleep -Seconds 1 }
      if ($port) {
        Log "→ 串口 $port 已枚举，抓 ${WatchSeconds}s → $out"
        Capture-Log $port $WatchSeconds $out
        Judge-Log $out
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
        Log '→ 设备不在任何模式（无 fastboot/adb/串口），需人工长按电源键一次'
        $lastKernelPing = Get-Date
      }
      Start-Sleep -Seconds 10
    }
  }
}


