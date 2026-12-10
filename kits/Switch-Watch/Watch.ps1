# Watch.ps1 - SwitchWOA test watcher (Claude, 2026-12-08). ASCII only (PowerShell 5.1).
#
# Started at logon by the scheduled task "SwitchWOA-Watch" (elevated, in the
# user's own desktop session, so test windows appear on the Switch screen).
# Every few seconds it looks for <share>\ctl\job.txt written by the PC and runs
# the steps in it, one per line. Only these steps are accepted:
#   getkit               copy <share>\kit -> C:\SwitchWOA-Gpu-current and
#                        <share>\render -> C:\SwitchWOA-Render-current
#   gpu-install-if-new   install switchgpu only if the kit's switchgpu.sys differs
#                        from the loaded one; then a restart is needed
#   display-install-if-new  (1.4.0) copy <share>\display and install switchdisplay
#                        if its switchdisplay.sys differs from the loaded one;
#                        then a restart is needed
#   gpu <Mode>           Gpu.ps1 modes: Status ResidentStatus
#   render <Mode> [-Diag] Render.ps1 modes: Install Status Panel PanelQuick PanelApps Perf Idd Fault
#                        Probe Kmt D3D App SendLogs
#   wait <seconds>       sleep (1..600)
#   archive [tag]        (1.1.0) copy the files in <share>\logs written since the
#                        job started (or since the last archive) to
#                        <share>\runs\<job id>\<NN>[-tag]
#   gpu-param <Name> <n|clear>  (1.2.0) set a switchgpu registry parameter
#                        (H3PteAperture 0..3, IdlePowerOffMs 0..600000) or delete
#                        it; then a restart is needed
#   update-watcher       (1.1.0) copy <share>\watch\Watch.ps1 over this one and
#                        restart the watcher; the rest of the job continues
# Anything else is refused. The first line may be "id <text>".
# When a step says Windows must restart, the rest of the job is kept in
# C:\SwitchWOA-Watch\pending.txt and continues after the next logon.
# Progress: <share>\ctl\status.txt (appended), <share>\ctl\alive.txt (heartbeat).
# 1.3.0: <share>\ctl\cancel.txt stops the running job before its next step;
# Windows is kept awake (no sleep, screen on) while a job runs.
param([string]$Share = '', [string]$HomeDir = 'C:\SwitchWOA-Watch')

$ErrorActionPreference = 'Continue'
$Home0 = $HomeDir
$Pending = Join-Path $Home0 'pending.txt'
$LocalLog = Join-Path $Home0 'watch.log'
$GpuDir = 'C:\SwitchWOA-Gpu-current'
$RenderDir = 'C:\SwitchWOA-Render-current'
$Ps = Join-Path $env:SystemRoot 'System32\WindowsPowerShell\v1.0\powershell.exe'
$Version = '1.4.2'
$DisplayDir = 'C:\SwitchWOA-Display-current'
$GpuKey = 'HKLM:\SYSTEM\CurrentControlSet\Services\switchgpu\Parameters'

New-Item -ItemType Directory -Force $Home0 | Out-Null
$mutexNew = $false
$mutex = New-Object System.Threading.Mutex($false, 'Global\SwitchWOA-Watch')
# 1.1.0: wait a little, so a watcher restarted by update-watcher can take over.
try { $mutexNew = $mutex.WaitOne(30000) } catch [System.Threading.AbandonedMutexException] { $mutexNew = $true }
if (-not $mutexNew) { Write-Host 'Another watcher is already running.'; exit 0 }
$script:LastArchive = Get-Date

if (-not $Share) {
  $saved = Join-Path $Home0 'share.txt'
  if (Test-Path $saved) { $Share = (Get-Content $saved -TotalCount 1).Trim() }
}
if (-not $Share) { $Share = '\\DESKTOP-9Q9MN0V\D\SwitchShare\gpu' }
$Ctl = Join-Path $Share 'ctl'
$Host.UI.RawUI.WindowTitle = "SwitchWOA-Watch $Version (do not close; it runs tests sent from the PC)"

if (-not ('SwoaWatch.Power' -as [type])) {
  Add-Type -Namespace SwoaWatch -Name Power -MemberDefinition '[DllImport("kernel32.dll")] public static extern uint SetThreadExecutionState(uint f);'
}
# ES_CONTINUOUS | ES_SYSTEM_REQUIRED | ES_DISPLAY_REQUIRED while a job runs; ES_CONTINUOUS alone clears it.
function Set-KeepAwake([bool]$On) {
  if ($On) { [void][SwoaWatch.Power]::SetThreadExecutionState([uint32]2147483651) } else { [void][SwoaWatch.Power]::SetThreadExecutionState([uint32]2147483648) }
}

function Write-Local([string]$Text) {
  $line = (Get-Date -Format 'yyyy-MM-dd HH:mm:ss') + '  ' + $Text
  Write-Host $line
  try { Add-Content -Path $LocalLog -Value $line -Encoding ascii } catch { }
}

function Write-Status([string]$Text) {
  Write-Local $Text
  $line = (Get-Date -Format 'yyyy-MM-dd HH:mm:ss') + '  ' + $Text
  for ($i = 0; $i -lt 5; $i++) {
    try { Add-Content -Path (Join-Path $Ctl 'status.txt') -Value $line -Encoding ascii -ErrorAction Stop; return } catch { Start-Sleep -Milliseconds 500 }
  }
}

function Get-LoadedDriverPath([string]$Service) {
  $p = (Get-ItemProperty -LiteralPath "HKLM:\SYSTEM\CurrentControlSet\Services\$Service" -ErrorAction SilentlyContinue).ImagePath
  if (-not $p) { return $null }
  $p = $p -replace '^\\SystemRoot\\', ($env:SystemRoot + '\') -replace '^\\\?\?\\', '' -replace '^System32\\', ($env:SystemRoot + '\System32\')
  return $p
}

function Get-Hash([string]$Path) {
  if (-not $Path -or -not (Test-Path -LiteralPath $Path)) { return '' }
  return (Get-FileHash -LiteralPath $Path -Algorithm SHA256).Hash
}

function Write-Alive([int]$PendingCount) {
  $g = Get-ItemProperty -LiteralPath 'HKLM:\SYSTEM\CurrentControlSet\Services\switchgpu\Parameters' -ErrorAction SilentlyContinue
  $gv = if ($g -and $null -ne $g.Version) { '0x{0:X}' -f [uint32]$g.Version } else { '-' }
  $text = @(
    ('watcher {0} pid {1} on {2}' -f $Version, $PID, $env:COMPUTERNAME),
    ('time {0}' -f (Get-Date -Format 'yyyy-MM-dd HH:mm:ss')),
    ('boot {0}' -f ((Get-CimInstance Win32_OperatingSystem -ErrorAction SilentlyContinue).LastBootUpTime)),
    ('switchgpu version {0}' -f $gv),
    ('switchgpu H3PteAperture {0}; IdlePowerOffMs {1}' -f $(if ($g -and $null -ne $g.H3PteAperture) { $g.H3PteAperture } else { 'default' }), $(if ($g -and $null -ne $g.IdlePowerOffMs) { $g.IdlePowerOffMs } else { 'default' })),
    ('pending steps {0}' -f $PendingCount)
  )
  try { Set-Content -Path (Join-Path $Ctl 'alive.txt') -Value $text -Encoding ascii -ErrorAction Stop } catch { }
}

function Copy-Kit([string]$From, [string]$To) {
  if (-not (Test-Path $From)) { throw "missing on the share: $From" }
  if (Test-Path $To) { Remove-Item $To -Recurse -Force }
  New-Item -ItemType Directory -Force $To | Out-Null
  Copy-Item (Join-Path $From '*') $To -Recurse -Force
  Set-Content -Path (Join-Path $To 'share.txt') -Value $Share -Encoding ascii
}

# Runs a kit script in a child PowerShell; returns its output text.
function Invoke-Kit([string]$Script, [string[]]$KitArgs) {
  if (-not (Test-Path -LiteralPath $Script)) { throw "missing: $Script (run getkit first)" }
  $all = @('-NoProfile', '-ExecutionPolicy', 'Bypass', '-File', $Script) + $KitArgs
  Write-Local ('run: {0} {1}' -f $Script, ($KitArgs -join ' '))
  $out = & $Ps @all 2>&1 | ForEach-Object { $s = [string]$_; Write-Host $s; $s }
  $text = ($out -join "`n")
  Write-Local ('exit {0}' -f $LASTEXITCODE)
  return $text
}

# Returns 'ok', 'reboot' (stop the job here; keep the remaining steps) or 'fail'.
# $Again is set when the same step must run again after the restart.
function Invoke-Step([string]$Step, [ref]$Again) {
  $Again.Value = $false
  $w = @($Step.Trim() -split '\s+')
  switch ($w[0]) {
    'getkit' {
      Copy-Kit (Join-Path $Share 'kit') $GpuDir
      $want = Join-Path $GpuDir 'SHA256.txt'
      $hash = Get-Hash (Join-Path $GpuDir 'switchgpu.sys')
      if ((Test-Path $want) -and ((Get-Content $want -TotalCount 1).Trim() -ne $hash)) { Write-Status 'getkit: switchgpu.sys SHA256 does not match SHA256.txt'; return 'fail' }
      Copy-Kit (Join-Path $Share 'render') $RenderDir
      $gv = (Select-String -Path (Join-Path $GpuDir 'switchgpu.inf') -Pattern 'DriverVer').Line
      $rv = (Select-String -Path (Join-Path $RenderDir 'switchrender.inf') -Pattern 'DriverVer').Line
      Write-Status ('getkit: gpu kit {0}; render kit {1}' -f ($gv -replace '\s+', ' '), ($rv -replace '\s+', ' '))
      return 'ok'
    }
    'gpu-install-if-new' {
      $kitHash = Get-Hash (Join-Path $GpuDir 'switchgpu.sys')
      if (-not $kitHash) { Write-Status 'gpu-install-if-new: no gpu kit (run getkit first)'; return 'fail' }
      $loaded = Get-LoadedDriverPath 'switchgpu'
      $nowHash = Get-Hash $loaded
      if ($kitHash -eq $nowHash) { Write-Status ('gpu-install-if-new: switchgpu is already this build ({0}); skipped' -f $kitHash.Substring(0, 12)); return 'ok' }
      Write-Status ('gpu-install-if-new: installing switchgpu (kit {0}, now {1})' -f $kitHash.Substring(0, 12), $(if ($nowHash) { $nowHash.Substring(0, 12) } else { 'none' }))
      $t = Invoke-Kit (Join-Path $GpuDir 'Gpu.ps1') @('-Mode', 'Install')
      foreach ($l in ($t -split "`n")) { if ($l -match 'pnputil exit') { Write-Status ('  ' + $l.Trim()) } }
      return 'reboot'
    }
    'display-install-if-new' {
      Copy-Kit (Join-Path $Share 'display') $DisplayDir
      $kitHash = Get-Hash (Join-Path $DisplayDir 'switchdisplay.sys')
      if (-not $kitHash) { Write-Status 'display-install-if-new: no switchdisplay.sys in the display kit'; return 'fail' }
      $nowHash = Get-Hash (Get-LoadedDriverPath 'switchdisplay')
      $dv = (Select-String -Path (Join-Path $DisplayDir 'switchdisplay.inf') -Pattern 'DriverVer').Line -replace '\s+', ' '
      if ($kitHash -eq $nowHash) { Write-Status ('display-install-if-new: switchdisplay is already this build ({0}); skipped' -f $dv); return 'ok' }
      Write-Status ('display-install-if-new: installing switchdisplay ({0})' -f $dv)
      $t = Invoke-Kit (Join-Path $DisplayDir 'Display.ps1') @('-Mode', 'Install')
      foreach ($l in ($t -split "`n")) { if ($l -match 'pnputil exit') { Write-Status ('  ' + $l.Trim()) } }
      return 'reboot'
    }
    'gpu' {
      $ok = @('Status', 'ResidentStatus')
      if ($w.Count -ne 2 -or $ok -notcontains $w[1]) { Write-Status "refused: $Step"; return 'fail' }
      [void](Invoke-Kit (Join-Path $GpuDir 'Gpu.ps1') @('-Mode', $w[1]))
      Write-Status "gpu $($w[1]): done"
      return 'ok'
    }
    'render' {
      $ok = @('Install', 'Status', 'Panel', 'PanelQuick', 'PanelApps', 'Perf', 'Idd', 'Fault', 'Probe', 'Kmt', 'D3D', 'App', 'SendLogs')
      if ($w.Count -lt 2 -or $w.Count -gt 3 -or $ok -notcontains $w[1] -or ($w.Count -eq 3 -and $w[2] -ne '-Diag')) { Write-Status "refused: $Step"; return 'fail' }
      $a = @('-Mode', $w[1]); if ($w.Count -eq 3) { $a += '-Diag' }
      $t = Invoke-Kit (Join-Path $RenderDir 'Render.ps1') $a
      # Short result lines for the PC (the full log goes through SendLogs).
      foreach ($l in ($t -split "`n")) {
        if ($l -match 'W8B3 |switchdisplay version|GPU FAULTED|RESULT|install driver:|create device:|GuardBlocked|Restart Windows|switchgpu version|GPU RECOVERIES|IDLE POWER-OFF|DWM RESTARTED|AVERAGE over|H2LastRecoverUs|H2LastFaultInfo') { Write-Status ('  ' + $l.Trim()) }
      }
      if ($t -match 'Restart Windows') { $Again.Value = $true; return 'reboot' }
      Write-Status "render $($w[1]): done"
      return 'ok'
    }
    'archive' {
      if ($w.Count -gt 2 -or ($w.Count -eq 2 -and $w[1] -notmatch '^[A-Za-z0-9_.-]{1,32}$')) { Write-Status "refused: $Step"; return 'fail' }
      $jobDir = Join-Path (Join-Path $Share 'runs') $script:JobId
      $seq = @(Get-ChildItem $jobDir -Directory -ErrorAction SilentlyContinue).Count + 1
      $name = '{0:D2}' -f $seq
      if ($w.Count -eq 2) { $name += '-' + $w[1] }
      $dst = Join-Path $jobDir $name
      New-Item -ItemType Directory -Force $dst | Out-Null
      $since = $script:LastArchive.AddSeconds(-2)
      $files = @(Get-ChildItem (Join-Path $Share 'logs') -File -ErrorAction SilentlyContinue | Where-Object { $_.LastWriteTime -ge $since })
      foreach ($f in $files) { Copy-Item $f.FullName $dst -Force }
      Copy-Item (Join-Path $Ctl 'status.txt') $dst -Force -ErrorAction SilentlyContinue
      $script:LastArchive = Get-Date
      Write-Status ('archive: {0} file(s) -> runs\{1}\{2}' -f $files.Count, $script:JobId, $name)
      return 'ok'
    }
    'gpu-param' {
      $limits = @{ 'H3PteAperture' = 3; 'IdlePowerOffMs' = 600000 }
      $n = 0
      if ($w.Count -ne 3 -or -not $limits.ContainsKey($w[1]) -or
          ($w[2] -ne 'clear' -and (-not [int]::TryParse($w[2], [ref]$n) -or $n -lt 0 -or $n -gt $limits[$w[1]]))) { Write-Status "refused: $Step"; return 'fail' }
      $name = $w[1]
      $old = (Get-ItemProperty -LiteralPath $GpuKey -ErrorAction SilentlyContinue).$name
      if ($w[2] -eq 'clear') { Remove-ItemProperty -LiteralPath $GpuKey -Name $name -ErrorAction SilentlyContinue }
      else { Set-ItemProperty -LiteralPath $GpuKey -Name $name -Value $n -Type DWord }
      $new = (Get-ItemProperty -LiteralPath $GpuKey -ErrorAction SilentlyContinue).$name
      Write-Status ('gpu-param: {0} {1} -> {2}' -f $name, $(if ($null -eq $old) { 'default' } else { $old }), $(if ($null -eq $new) { 'default' } else { $new }))
      if ("$old" -eq "$new") { Write-Status 'gpu-param: unchanged, no restart needed'; return 'ok' }
      return 'reboot'
    }
    'update-watcher' {
      $src = Join-Path (Join-Path $Share 'watch') 'Watch.ps1'
      if (-not (Test-Path $src)) { Write-Status "update-watcher: missing $src"; return 'fail' }
      Copy-Item $src (Join-Path $Home0 'Watch.ps1') -Force
      return 'restart'
    }
    'wait' {
      $n = 0
      if ($w.Count -ne 2 -or -not [int]::TryParse($w[1], [ref]$n) -or $n -lt 1 -or $n -gt 600) { Write-Status "refused: $Step"; return 'fail' }
      Start-Sleep -Seconds $n
      return 'ok'
    }
    default { Write-Status "refused: $Step"; return 'fail' }
  }
}

function Invoke-Job([string]$Id, [string[]]$Steps) {
  $script:JobId = $Id
  $left = [System.Collections.Generic.List[string]]::new()
  foreach ($s in $Steps) { $left.Add($s) }
  Set-KeepAwake $true
  while ($left.Count -gt 0) {
    $step = $left[0]
    $cancel = Join-Path $Ctl 'cancel.txt'
    if (Test-Path $cancel) {
      try { Move-Item $cancel (Join-Path $Ctl ("cancelled-{0}.txt" -f $Id)) -Force -ErrorAction Stop } catch { Remove-Item $cancel -Force -ErrorAction SilentlyContinue }
      Remove-Item $Pending -Force -ErrorAction SilentlyContinue
      Write-Status ("job {0}: CANCELLED from the PC before '{1}' ({2} step(s) not run)" -f $Id, $step, $left.Count)
      Set-KeepAwake $false
      return
    }
    Write-Alive $left.Count
    Set-Content -Path $Pending -Value (@("id $Id") + $left) -Encoding ascii
    Write-Status ("job {0}: step '{1}' ({2} left)" -f $Id, $step, $left.Count)
    $again = $false
    $r = 'fail'
    try { $r = Invoke-Step $step ([ref]$again) } catch { Write-Status ("job {0}: step '{1}' failed: {2}" -f $Id, $step, $_.Exception.Message); $r = 'fail' }
    if ($r -eq 'fail') {
      Write-Status ("job {0}: STOPPED at '{1}' (later steps not run)" -f $Id, $step)
      Set-KeepAwake $false
      Remove-Item $Pending -Force -ErrorAction SilentlyContinue
      return
    }
    if (-not $again) { $left.RemoveAt(0) }
    if ($r -eq 'restart') {
      if ($left.Count -gt 0) { Set-Content -Path $Pending -Value (@("id $Id") + $left) -Encoding ascii }
      else { Remove-Item $Pending -Force -ErrorAction SilentlyContinue }
      Write-Status ("job {0}: watcher updated; restarting it ({1} step(s) continue)" -f $Id, $left.Count)
      $me = Join-Path $Home0 'Watch.ps1'
      Start-Process -FilePath $Ps -ArgumentList @('-NoProfile', '-ExecutionPolicy', 'Bypass', '-WindowStyle', 'Minimized', '-File', ('"{0}"' -f $me), '-Share', ('"{0}"' -f $Share), '-HomeDir', ('"{0}"' -f $Home0))
      $mutex.ReleaseMutex()
      exit 0
    }
    if ($r -eq 'reboot') {
      if ($left.Count -gt 0) { Set-Content -Path $Pending -Value (@("id $Id") + $left) -Encoding ascii }
      else { Remove-Item $Pending -Force -ErrorAction SilentlyContinue }
      Write-Status ("job {0}: RESTART NEEDED. Restart Windows and sign in; {1} step(s) continue after that." -f $Id, $left.Count)
      return 'reboot'
    }
  }
  Remove-Item $Pending -Force -ErrorAction SilentlyContinue
  Set-KeepAwake $false
  Write-Status ("job {0}: DONE" -f $Id)
}

function Read-Job([string]$Path) {
  $id = Get-Date -Format 'yyyyMMdd-HHmmss'
  $steps = @()
  foreach ($l in (Get-Content $Path)) {
    $t = $l.Trim()
    if (-not $t -or $t.StartsWith('#')) { continue }
    if ($t -match '^id\s+(\S+)') { $id = $Matches[1]; continue }
    $steps += $t
  }
  return @{ Id = $id; Steps = $steps }
}

Write-Local "watcher $Version started; share $Share"
$waitReboot = $false
# After a restart: continue a job that was waiting for it.
if (Test-Path $Pending) {
  $j = Read-Job $Pending
  Write-Status ("watcher started after sign-in; continuing job {0} ({1} step(s))" -f $j.Id, $j.Steps.Count)
  Start-Sleep -Seconds 20       # let the desktop, the network and the drivers settle
  if ((Invoke-Job $j.Id $j.Steps) -eq 'reboot') { $waitReboot = $true }
} else {
  Write-Status "watcher $Version started (pid $PID); waiting for $Ctl\job.txt"
}

$beat = 0
while ($true) {
  $n = 0; if (Test-Path $Pending) { $n = @(Get-Content $Pending).Count - 1 }
  if ($beat % 6 -eq 0) { Write-Alive $n }
  $beat++
  $job = Join-Path $Ctl 'job.txt'
  if (Test-Path $job) {
    $j = Read-Job $job
    try { Move-Item $job (Join-Path $Ctl ("taken-{0}.txt" -f $j.Id)) -Force -ErrorAction Stop } catch { Remove-Item $job -Force -ErrorAction SilentlyContinue }
    if ($waitReboot) {
      Write-Status ("job {0}: refused, Windows must restart first (an earlier step asked for it)" -f $j.Id)
    } else {
      Write-Status ("job {0} received: {1}" -f $j.Id, ($j.Steps -join ' | '))
      if ((Invoke-Job $j.Id $j.Steps) -eq 'reboot') { $waitReboot = $true }
      Write-Alive 0
    }
  }
  Start-Sleep -Seconds 5
}
