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
#   render <Mode> [-Diag] Render.ps1 modes: Install Status Panel PanelQuick PanelApps PanelAppsND PanelAppsDS PanelAppsRC PanelAppsFL PanelAppsMS PanelAppsSB PanelAppsNC PanelAppsCL PanelAppsAuto Perf Idd Fault
#                        Probe Kmt D3D App SendLogs
#   wait <seconds>       sleep (1..600)
#   watchinfo            (1.5.2) task state, local log, start-up events -> <share>\ctl
#   archive [tag]        (1.1.0) copy the files in <share>\logs written since the
#                        job started (or since the last archive) to
#                        <share>\runs\<job id>\<NN>[-tag]
#   gpu-usage <s>        (1.9.32) print the GPU usage once a second (read only, does not wake the GPU)
#   gpu-regs             (1.9.33) print switchgpu's recovery / copy / power traces (read only)
#   gpu-param <Name> <n|clear>  (1.2.0) set a switchgpu registry parameter
#                        (H3PteAperture 0..3, IdlePowerOffMs 0..600000) or delete
#                        it; then a restart is needed
#   smb-multichannel <off|on>  (1.5.5) SMB client multichannel (Set-SmbClientConfiguration)
#   display-param <Name> <0|1|clear>  (1.6.0) switchdisplay GPU-mode values
#                        (FullWanted, FullTry, TestCrashFull); no restart by itself
#   linked-connections <on|off|status>  (1.7.0) EnableLinkedConnections policy; restart needed
#   merged-prep            (1.8.0) step 2a: swrumd.dll from the display kit -> System32, DWM may open it 8 times
#   merged-collect <name>  (1.8.0) step 2a: switchdisplay values, devices, swrumd.log tail -> logs\merged-<name>.txt
#   merged-cleanup         (1.8.0) step 2a: removes swrumd-dwm.txt
#   display-status       (1.6.0) switchdisplay mode values -> status.txt
#   reboot               (1.6.0) restart Windows in 15 s; the rest of the job
#                        continues after the next sign-in. A step that needs a
#                        restart, followed by 'reboot', restarts at once.
#   update-watcher       (1.1.0) copy <share>\watch\Watch.ps1 over this one and
#                        restart the watcher; the rest of the job continues
# Anything else is refused. The first line may be "id <text>".
# When a step says Windows must restart, the rest of the job is kept in
# C:\SwitchWOA-Watch\pending.txt and continues after the next logon.
# Progress: <share>\ctl\status.txt (appended), <share>\ctl\alive.txt (heartbeat).
# 1.5.4: net use the share root at start / when it fails. 1.5.3: no idle beat while the share fails. 1.5.2: QuickEdit off; C:\SwitchWOA-Watch\beat.txt says what it is doing; WatchDog.ps1 restarts a stuck watcher.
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
$Version = '1.9.54'
$DisplayDir = 'C:\SwitchWOA-Display-current'
$JoyDir = 'C:\SwitchWOA-Joy-current'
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
# 1.6.2: the share by the PC name, not by its IP address: the credentials saved on the Switch
# work for the name; by IP (192.168.11.27) the elevated watcher got 0x8007052E (logon failure).
if ($Share -match '^\\\\\d+\.\d+\.\d+\.\d+\\(.*)$') { $Share = '\\DESKTOP-9Q9MN0V\' + $Matches[1] }
$Ctl = Join-Path $Share 'ctl'
$Host.UI.RawUI.WindowTitle = "SwitchWOA-Watch $Version (do not close; it runs tests sent from the PC)"

if (-not ('SwoaWatch.Power' -as [type])) {
  Add-Type -Namespace SwoaWatch -Name Power -MemberDefinition '[DllImport("kernel32.dll")] public static extern uint SetThreadExecutionState(uint f);'
}
# 1.5.2: a click in this console window (QuickEdit) stops the script at its next Write-Host; turn it off.
try {
  Add-Type -Namespace SwoaWatch -Name Con -MemberDefinition @'
[DllImport("kernel32.dll")] public static extern System.IntPtr GetStdHandle(int n);
[DllImport("kernel32.dll")] public static extern bool GetConsoleMode(System.IntPtr h, out uint m);
[DllImport("kernel32.dll")] public static extern bool SetConsoleMode(System.IntPtr h, uint m);
'@
  $hIn = [SwoaWatch.Con]::GetStdHandle(-10); $cm = [uint32]0
  if ([SwoaWatch.Con]::GetConsoleMode($hIn, [ref]$cm)) { [void][SwoaWatch.Con]::SetConsoleMode($hIn, (($cm -band (-bnot [uint32]0x40)) -bor [uint32]0x80)) }
} catch { }
# 1.5.2: what the watcher is doing right now, in a local file (no share): WatchDog.ps1 (task
# SwitchWOA-WatchDog, every 2 minutes) restarts the watcher when this file stops changing.
# 1.5.6: was $Beat, the same variable as the loop counter $beat (PowerShell ignores case): after
# the first idle loop the beats went to files named 0, 1, 2, ... in the current folder, so the
# watchdog restarted a working watcher (eye-0411 ran twice at the same time).
$BeatFile = Join-Path $Home0 'beat.txt'
function Set-Where([string]$What) {
  # 1.5.3: while the share cannot be written, idle beats stop, so the watchdog restarts the
  # watcher (after a restart the watcher started at sign-in could never reach the share, while
  # the same task started again by WatchSetup could).
  if ($script:AliveFail -and $What -like 'idle*') { return }
  try { Set-Content -Path $BeatFile -Value ('{0} pid {1} {2}' -f (Get-Date -Format 'yyyy-MM-dd HH:mm:ss'), $PID, $What) -Encoding ascii -ErrorAction Stop } catch { }
}
$BootTime = (Get-CimInstance Win32_OperatingSystem -ErrorAction SilentlyContinue).LastBootUpTime
# ES_CONTINUOUS | ES_SYSTEM_REQUIRED | ES_DISPLAY_REQUIRED while a job runs; ES_CONTINUOUS alone clears it.
function Set-KeepAwake([bool]$On) {
  if ($On) { [void][SwoaWatch.Power]::SetThreadExecutionState([uint32]2147483651) } else { [void][SwoaWatch.Power]::SetThreadExecutionState([uint32]2147483648) }
}

# 1.5.8 (sdcheck): opens the disk with read access only.
Add-Type -TypeDefinition @'
using System; using System.IO; using System.Collections.Generic; using System.Diagnostics; using System.Runtime.InteropServices;
namespace SwoaWatch { public static class DiskRead {
  [DllImport("kernel32.dll", CharSet = CharSet.Unicode, SetLastError = true)]
  static extern Microsoft.Win32.SafeHandles.SafeFileHandle CreateFileW(string n, uint access, uint share, IntPtr sa, uint disp, uint flags, IntPtr t);
  [DllImport("kernel32.dll", SetLastError = true)]
  static extern bool ReadFile(Microsoft.Win32.SafeHandles.SafeFileHandle h, IntPtr b, int n, out int got, IntPtr ov);
  [DllImport("kernel32.dll", SetLastError = true)]
  static extern bool SetFilePointerEx(Microsoft.Win32.SafeHandles.SafeFileHandle h, long d, IntPtr np, uint m);
  [DllImport("kernel32.dll")] static extern IntPtr VirtualAlloc(IntPtr a, UIntPtr n, uint t, uint p);
  [DllImport("msvcrt.dll", CallingConvention = CallingConvention.Cdecl)] static extern int memcmp(IntPtr a, IntPtr b, UIntPtr n);
  public static string[] Run(string path, long size, int maxSeconds) {
    var o = new List<string>(); const int B = 4 << 20;
    // GENERIC_READ, share read/write/delete, OPEN_EXISTING, FILE_FLAG_NO_BUFFERING
    var h = CreateFileW(path, 0x80000000, 7, IntPtr.Zero, 3, 0x20000000, IntPtr.Zero);
    if (h.IsInvalid) { o.Add("open " + path + " failed: " + Marshal.GetLastWin32Error()); return o.ToArray(); }
    IntPtr p = VirtualAlloc(IntPtr.Zero, (UIntPtr)B, 0x3000, 4), q = VirtualAlloc(IntPtr.Zero, (UIntPtr)B, 0x3000, 4);
    long errs = 0, slow = 0, diff = 0, pairs = 0, done = 0; double maxMs = 0; var all = Stopwatch.StartNew(); long i = 0;
    for (long pos = 0; pos < size; pos += B, ++i) {
      if (all.Elapsed.TotalSeconds > maxSeconds) { o.Add("stopped by the time limit"); break; }
      int n = (int)Math.Min((long)B, size - pos) & ~4095, got; if (n == 0) break;
      var sw = Stopwatch.StartNew();
      SetFilePointerEx(h, pos, IntPtr.Zero, 0);
      bool ok = ReadFile(h, p, n, out got, IntPtr.Zero); int e = Marshal.GetLastWin32Error();
      double ms = sw.Elapsed.TotalMilliseconds; if (ms > maxMs) maxMs = ms;
      if (!ok || got != n) { if (++errs <= 40) o.Add(string.Format("READ ERROR at {0:N0} MB: error {1}, got {2}, {3:N0} ms", pos >> 20, e, got, ms)); continue; }
      if (ms > 1000 && ++slow <= 40) o.Add(string.Format("slow read at {0:N0} MB: {1:N0} ms", pos >> 20, ms));
      done += n;
      if (i % 8 == 0) {
        SetFilePointerEx(h, pos, IntPtr.Zero, 0); ++pairs;
        if (ReadFile(h, q, n, out got, IntPtr.Zero) && memcmp(p, q, (UIntPtr)n) != 0 && ++diff <= 40) o.Add(string.Format("two reads differ at {0:N0} MB (normal if Windows wrote there)", pos >> 20));
      }
    }
    o.Add(string.Format("read {0:N0} of {1:N0} MB in {2:N0} s: errors {3}, slow (>1 s) {4}, max {5:N0} ms, differing pairs {6} of {7}", done >> 20, size >> 20, all.Elapsed.TotalSeconds, errs, slow, maxMs, diff, pairs));
    h.Close(); return o.ToArray();
  } } }
'@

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

# 1.5.4: after a restart the share is not reachable from the watcher until somebody opens it in
# Explorer (seen 12/13-12/14: calls block ~110 s, then fail; at once fine after WatchSetup was
# started from the share). Do what Explorer does: connect the share root with the saved
# credentials (net use without a password uses Credential Manager), at most once a minute.
$script:LastConnect = [datetime]::MinValue
function Connect-Share {
  if (((Get-Date) - $script:LastConnect).TotalSeconds -lt 60) { return }
  $script:LastConnect = Get-Date
  $root = $Share
  if ($Share -match '^(\\\\[^\\]+\\[^\\]+)') { $root = $Matches[1] }
  # 1.6.1: right after sign-in (Wi-Fi not up yet, the PC name not found) net use could hang for
  # minutes and the watcher stayed 'starting'. It runs with a 20 s limit now.
  $o1 = Join-Path $Home0 'netuse-out.txt'; $o2 = Join-Path $Home0 'netuse-err.txt'
  # 1.6.7: stdin from an empty file: when the saved credentials do not work, net use asks for a
  # user name on stdin and waited forever (12/17 22:30: 'no answer' for 6 minutes); now it fails with its message.
  $o0 = Join-Path $Home0 'netuse-in.txt'; Set-Content -Path $o0 -Value '' -Encoding ascii
  $p = Start-Process -FilePath (Join-Path $env:SystemRoot 'System32\net.exe') -ArgumentList @('use', $root, '/persistent:no') -NoNewWindow -PassThru -RedirectStandardInput $o0 -RedirectStandardOutput $o1 -RedirectStandardError $o2
  $null = $p.Handle   # 1.6.6: PS 5.1 Start-Process -PassThru: ExitCode stays empty unless the handle is taken at once
  if (-not $p.WaitForExit(20000)) {
    try { $p.Kill() } catch { }
    $part = ((@(Get-Content $o1 -ErrorAction SilentlyContinue) + @(Get-Content $o2 -ErrorAction SilentlyContinue)) -join ' ')
    Write-Local ('net use {0}: no answer in 20 s (stopped) {1}' -f $root, (($part -replace '[^\x20-\x7E]', '?') -replace '\?{3,}', '?..'))
    return $false
  }
  $out = ((@(Get-Content $o1 -ErrorAction SilentlyContinue) + @(Get-Content $o2 -ErrorAction SilentlyContinue)) -join ' ')
  Write-Local ('net use {0}: exit {1} {2}' -f $root, $p.ExitCode, (($out -replace '[^\x20-\x7E]', '?') -replace '\?{3,}', '?..'))
  if ($p.ExitCode -eq 0) { return $true }
  # 1.6.5: net use fails when the share is already connected; then look at the folder itself
  # (with a 20 s limit, so a hanging share cannot block the watcher).
  $c = Start-Process -FilePath (Join-Path $env:SystemRoot 'System32\cmd.exe') -ArgumentList @('/c', ('if exist "{0}\" (exit 0) else (exit 1)' -f $Ctl)) -NoNewWindow -PassThru
  $null = $c.Handle
  if (-not $c.WaitForExit(20000)) { try { $c.Kill() } catch { }; Write-Local ('{0}: no answer in 20 s' -f $Ctl); return $false }
  Write-Local ('{0}: reachable = {1}' -f $Ctl, ($c.ExitCode -eq 0))
  return ($c.ExitCode -eq 0)
}

function Write-Alive([int]$PendingCount) {
  $g = Get-ItemProperty -LiteralPath 'HKLM:\SYSTEM\CurrentControlSet\Services\switchgpu\Parameters' -ErrorAction SilentlyContinue
  $gv = if ($g -and $null -ne $g.Version) { '0x{0:X}' -f [uint32]$g.Version } else { '-' }
  $text = @(
    ('watcher {0} pid {1} on {2}' -f $Version, $PID, $env:COMPUTERNAME),
    ('time {0}' -f (Get-Date -Format 'yyyy-MM-dd HH:mm:ss')),
    ('boot {0}' -f $BootTime),
    ('switchgpu version {0}' -f $gv),
    ('switchgpu H3PteAperture {0}; IdlePowerOffMs {1}' -f $(if ($g -and $null -ne $g.H3PteAperture) { $g.H3PteAperture } else { 'default' }), $(if ($g -and $null -ne $g.IdlePowerOffMs) { $g.IdlePowerOffMs } else { 'default' })),
    ('pending steps {0}' -f $PendingCount)
  )
  Set-Where 'idle: writing alive.txt to the share'
  try { Set-Content -Path (Join-Path $Ctl 'alive.txt') -Value $text -Encoding ascii -ErrorAction Stop; $script:AliveFail = $false }
  catch {
    if (-not $script:AliveFail) { Write-Local ('alive.txt not written: 0x{0:X8} {1}' -f $_.Exception.HResult, $_.Exception.GetType().Name) }
    $script:AliveFail = $true
    [void](Connect-Share)
  }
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
      $ok = @('Install', 'Status', 'Panel', 'PanelQuick', 'PanelApps', 'PanelAppsND', 'PanelAppsDS', 'PanelAppsRC', 'PanelAppsFL', 'PanelAppsMS', 'PanelAppsSB', 'PanelAppsNC', 'PanelAppsCL', 'PanelAppsAuto', 'Perf', 'Idd', 'Fault', 'Probe', 'Kmt', 'D3D', 'App', 'SendLogs')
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
    'linked-connections' {
      # 1.7.0: EnableLinkedConnections (user OK 2026-12-18): the elevated watcher shares the network
      # connections of the normal session, which can reach the PC share right after a restart.
      if ($w.Count -ne 2 -or @('on', 'off', 'status') -notcontains $w[1]) { Write-Status "refused: $Step"; return 'fail' }
      $pk = 'HKLM:\SOFTWARE\Microsoft\Windows\CurrentVersion\Policies\System'
      $old = (Get-ItemProperty -LiteralPath $pk -ErrorAction SilentlyContinue).EnableLinkedConnections
      if ($w[1] -eq 'on') { Set-ItemProperty -LiteralPath $pk -Name 'EnableLinkedConnections' -Value 1 -Type DWord }
      elseif ($w[1] -eq 'off') { Remove-ItemProperty -LiteralPath $pk -Name 'EnableLinkedConnections' -ErrorAction SilentlyContinue }
      $new = (Get-ItemProperty -LiteralPath $pk -ErrorAction SilentlyContinue).EnableLinkedConnections
      Write-Status ('linked-connections: EnableLinkedConnections {0} -> {1} (takes effect after a restart)' -f $(if ($null -eq $old) { 'none' } else { $old }), $(if ($null -eq $new) { 'none' } else { $new }))
      return 'ok'
    }
    'merged-prep' {
      # 1.8.0 (step 2a): the merged switchdisplay loads swrumd.dll from System32 in GPU mode.
      # 1.9.41: take the kit from the share first (the local copy was still the old one)
      Copy-Kit (Join-Path $Share 'display') $DisplayDir
      $src = Join-Path $DisplayDir 'swrumd.dll'
      if (-not (Test-Path $src)) { Write-Status 'merged-prep: no swrumd.dll in the display kit (run display-install-if-new first)'; return 'fail' }
      $dst = Join-Path $env:windir 'System32\swrumd.dll'
      $old = Get-Hash $dst
      $new = Get-Hash $src
      if ($old -ne $new) {
        if (Test-Path $dst) {
          $bak = Join-Path $env:windir ('System32\swrumd-old-{0:yyyyMMddHHmmss}.dll' -f (Get-Date))
          try { Move-Item -LiteralPath $dst -Destination $bak -Force -ErrorAction Stop } catch {
            # 1.8.1: the render kit's INF copy left swrumd.dll owned by TrustedInstaller: take this one file
            $to = (& takeown.exe /f $dst /a 2>&1) -join ' '
            $ic = (& icacls.exe $dst /grant '*S-1-5-32-544:F' 2>&1) -join ' '
            Write-Status ('merged-prep: took ownership of swrumd.dll: ' + $to + ' | ' + $ic)
            try { Move-Item -LiteralPath $dst -Destination $bak -Force -ErrorAction Stop } catch { Write-Status ('merged-prep: cannot move the old swrumd.dll: ' + $_.Exception.Message); return 'fail' }
          }
        }
        Copy-Item -LiteralPath $src -Destination $dst -Force
      }
      Set-Content -Path 'C:\Users\Public\swrumd-dwm.txt' -Value '8' -Encoding ascii
      $gd = Test-Path 'C:\ProgramData\SwitchWOA\GpuDesktop\enabled.txt'
      Write-Status ('merged-prep: swrumd.dll {0} -> {1}; swrumd-dwm.txt = 8; dxvk dir {2}; GPU desktop switch {3}' -f $(if ($old) { $old.Substring(0, 12) } else { 'none' }), $new.Substring(0, 12), (Test-Path (Join-Path $env:windir 'System32\swrdxvk')), $(if ($gd) { 'ON (turn it off for this test)' } else { 'off' }))
      return 'ok'
    }
    'merged-collect' {
      if ($w.Count -ne 2 -or $w[1] -notmatch '^[A-Za-z0-9_.-]{1,32}$') { Write-Status "refused: $Step"; return 'fail' }
      $o = @()
      $o += ('boot {0}' -f (Get-CimInstance Win32_OperatingSystem).LastBootUpTime)
      foreach ($k in 'Parameters', 'Parameters\Render') {
        $o += ('--- switchdisplay ' + $k)
        $p = Get-ItemProperty -LiteralPath ('HKLM:\SYSTEM\CurrentControlSet\Services\switchdisplay\' + $k) -ErrorAction SilentlyContinue
        if ($p) { foreach ($q in $p.PSObject.Properties) { if ($q.Name -notmatch '^PS' -and $q.Value -isnot [byte[]] -and $q.Value -isnot [string[]]) { $v = $q.Value; if ($v -is [int]) { $v = '{0} (0x{1:X})' -f $v, $v }; $o += ('{0}={1}' -f $q.Name, $v) } } }
      }
      $o += '--- display devices'
      $o += @(Get-PnpDevice -Class Display -ErrorAction SilentlyContinue | ForEach-Object { '{0} | {1} | {2} | {3}' -f $_.FriendlyName, $_.Status, $_.Problem, $_.InstanceId })
      $o += @(Get-CimInstance Win32_VideoController -ErrorAction SilentlyContinue | ForEach-Object { 'video: {0} {1}x{2} driver {3}' -f $_.Name, $_.CurrentHorizontalResolution, $_.CurrentVerticalResolution, $_.DriverVersion })
      $o += '--- driver key UMD names'
      $o += @(Get-ChildItem 'HKLM:\SYSTEM\CurrentControlSet\Control\Class\{4d36e968-e325-11ce-bfc1-08002be10318}' -ErrorAction SilentlyContinue | ForEach-Object { $pp = Get-ItemProperty $_.PSPath -ErrorAction SilentlyContinue; if ($pp.DriverDesc) { '{0}: {1} umd {2}' -f $_.PSChildName, $pp.DriverDesc, ($pp.UserModeDriverName -join ',') } })
      $o += '--- dwm / switchgpu'
      $o += @(Get-Process dwm -ErrorAction SilentlyContinue | ForEach-Object { 'dwm pid {0} start {1} ws {2} MB' -f $_.Id, $_.StartTime, [int]($_.WorkingSet64 / 1MB) })
      $o += ('swrumd-dwm.txt: {0}' -f $(if (Test-Path 'C:\Users\Public\swrumd-dwm.txt') { (Get-Content 'C:\Users\Public\swrumd-dwm.txt' -TotalCount 1) } else { 'none' }))
      $o += '--- display / dwm events (this boot)'
      $since = (Get-CimInstance Win32_OperatingSystem).LastBootUpTime
      try { $o += @(Get-WinEvent -FilterHashtable @{ LogName = 'System'; StartTime = $since } -ErrorAction Stop | Where-Object { $_.ProviderName -match 'Display|dxgkrnl|Dwm|WER|Kernel-PnP' -or $_.Id -eq 4101 } | Select-Object -First 40 | ForEach-Object { '{0} {1} {2} {3}' -f $_.TimeCreated, $_.ProviderName, $_.Id, ($_.Message -replace '\s+', ' ').Substring(0, [Math]::Min(160, ($_.Message -replace '\s+', ' ').Length)) }) } catch { $o += ('  ' + $_.Exception.Message) }
      try { $o += @(Get-WinEvent -FilterHashtable @{ LogName = 'Application'; StartTime = $since } -ErrorAction Stop | Where-Object { $_.Message -match 'dwm' } | Select-Object -First 20 | ForEach-Object { '{0} {1} {2} {3}' -f $_.TimeCreated, $_.ProviderName, $_.Id, ($_.Message -replace '\s+', ' ').Substring(0, [Math]::Min(200, ($_.Message -replace '\s+', ' ').Length)) }) } catch { $o += ('  ' + $_.Exception.Message) }
      $o += '--- swrumd.log (last 250 lines)'
      if (Test-Path 'C:\Users\Public\swrumd.log') { $o += @(Get-Content 'C:\Users\Public\swrumd.log' -Tail 250 -ErrorAction SilentlyContinue) }
      $dst = Join-Path (Join-Path $Share 'logs') ('merged-{0}.txt' -f $w[1])
      Set-Content -Path $dst -Value $o -Encoding ascii
      $p = Get-ItemProperty -LiteralPath 'HKLM:\SYSTEM\CurrentControlSet\Services\switchdisplay\Parameters' -ErrorAction SilentlyContinue
      $r = Get-ItemProperty -LiteralPath 'HKLM:\SYSTEM\CurrentControlSet\Services\switchdisplay\Parameters\Render' -ErrorAction SilentlyContinue
      $mp = @(Select-String -Path 'C:\Users\Public\swrumd.log' -Pattern 'merged panel: frame #' -ErrorAction SilentlyContinue)
      Write-Status ('merged-collect: logs\merged-{0}.txt; ModeNow={1} FullInitStatus=0x{2:X} RenderAddStatus={3} IddFrames={4} SrcAddr={5} SoftVsyncs={6} VsyncInts={7}; render CreateDevice={8} Submit={9} Render={10} Present={11}; last panel line: {12}' -f $w[1], $p.ModeNow, [uint32]$p.FullInitStatus, $p.RenderAddStatus, $p.IddFrames, $p.FullSrcAddrCalls, $p.FullSoftVsyncs, $p.FullVsyncInts, $r.CntCreateDevice, $r.CntSubmit, $r.CntRender, $r.CntPresent, $(if ($mp.Count) { $mp[-1].Line.Trim() } else { 'none' }))
      return 'ok'
    }
    'io-wiggle' {
      # 1.9.24: io-wiggle <12..30>: wiggle on the panel; after 6 s three big files are read at once for 10 s (read only),
      # like a program that starts: does the desktop go on while the SD card is busy?
      $n = 0
      if ($w.Count -ne 2 -or -not [int]::TryParse($w[1], [ref]$n) -or $n -lt 12 -or $n -gt 30) { Write-Status "refused: $Step"; return 'fail' }
      $list = Join-Path $env:TEMP 'bigfiles.txt'
      if (-not (Test-Path $list)) {
        Get-ChildItem (Join-Path $env:SystemRoot 'System32'), $env:ProgramFiles, (Join-Path $env:ProgramFiles 'WindowsApps') -File -Recurse -Depth 4 -ErrorAction SilentlyContinue |
          Where-Object { $_.Length -gt 25MB } | Sort-Object Length -Descending | Select-Object -First 40 | ForEach-Object { $_.FullName } | Set-Content $list -Encoding Unicode
      }
      # each file is read in one run only, so it does not come from memory
      $at = Join-Path $env:TEMP 'bigfiles-at.txt'; $used = 0
      if (Test-Path $at) { $used = [int](Get-Content $at -TotalCount 1) }
      $big = @(Get-Content $list -Encoding Unicode)
      if (-not ('SwPf' -as [type])) {
        Add-Type -TypeDefinition @'
using System; using System.IO; using System.IO.MemoryMappedFiles; using System.Collections.Generic; using System.Runtime.InteropServices;
public static class SwPf {
  [StructLayout(LayoutKind.Sequential)] struct R { public IntPtr A; public UIntPtr N; }
  [DllImport("kernel32.dll", SetLastError = true)] static extern bool PrefetchVirtualMemory(IntPtr p, UIntPtr n, ref R r, uint f);
  [DllImport("kernel32.dll")] static extern IntPtr GetCurrentProcess();
  static List<IDisposable> keep = new List<IDisposable>();
  public static long Go(string path) {
    FileStream f = new FileStream(path, FileMode.Open, FileAccess.Read, FileShare.ReadWrite | FileShare.Delete);
    long n = f.Length;
    MemoryMappedFile m = MemoryMappedFile.CreateFromFile(f, null, 0, MemoryMappedFileAccess.Read, null, HandleInheritability.None, false);
    MemoryMappedViewAccessor v = m.CreateViewAccessor(0, n, MemoryMappedFileAccess.Read);
    keep.Add(v); keep.Add(m);
    R r; r.A = v.SafeMemoryMappedViewHandle.DangerousGetHandle(); r.N = (UIntPtr)(ulong)n;
    if (!PrefetchVirtualMemory(GetCurrentProcess(), (UIntPtr)1, ref r, 0)) throw new Exception("prefetch error " + Marshal.GetLastWin32Error());
    return n;
  }
  public static void Free() { foreach (IDisposable d in keep) d.Dispose(); keep.Clear(); }
}
'@
      }
      $tmp = Join-Path $env:TEMP 'wiggle.txt'; Remove-Item $tmp -Force -ErrorAction SilentlyContinue
      $p = Start-Process powershell.exe -ArgumentList ('-NoProfile -ExecutionPolicy Bypass -File "{0}" -Screen primary -Seconds {1} -Out "{2}"' -f (Join-Path (Join-Path $Share 'watch') 'Wiggle.ps1'), $n, $tmp) -WindowStyle Hidden -PassThru
      Start-Sleep -Seconds 8
      # 1.9.25: all reads are queued at once with PrefetchVirtualMemory, as the Copilot app does with its 182 MB file
      $first = $used; $sum = 0L; $views = @(); $t0 = Get-Date
      while ($sum -lt 180MB -and $used -lt $big.Count) {
        $len = 0L
        try { $len = [SwPf]::Go($big[$used]) } catch { Write-Status ('io-wiggle: ' + $_.Exception.Message) }
        $sum += $len; $used++
      }
      $t1 = Get-Date
      # a small write like a log line: how long does it wait?
      $probe = Join-Path $env:TEMP 'io-probe.txt'; $worst = 0.0
      while (((Get-Date) - $t0).TotalSeconds -lt 12) {
        $c = [Diagnostics.Stopwatch]::StartNew(); [IO.File]::AppendAllText($probe, 'x' * 200); $ms = $c.Elapsed.TotalMilliseconds
        if ($ms -gt $worst) { $worst = $ms }
        Start-Sleep -Milliseconds 50
      }
      Remove-Item $probe -Force -ErrorAction SilentlyContinue
      Set-Content $at $used -Encoding ASCII
      Write-Status ('io-wiggle: queued {0} MB, files {1}..{2} of {3}, {4:HH:mm:ss.fff} .. {5:HH:mm:ss.fff}; longest small write {6:0} ms' -f [int]($sum / 1MB), $first, $used, $big.Count, $t0, $t1, $worst)
      [SwPf]::Free()
      if (-not $p.WaitForExit(($n + 60) * 1000)) { Write-Status 'io-wiggle: no end'; try { $p.Kill() } catch { } }
      if (Test-Path $tmp) { Write-Status ('io-wiggle: ' + (Get-Content $tmp -TotalCount 1)) } else { Write-Status 'io-wiggle: no output' }
      return 'ok'
    }
    'wpr-wiggle' {
      # 1.9.21: wpr-wiggle <4..20>: wiggle on the panel while wpr records CPU, disk and file activity; .etl to logs\
      $n = 0
      if ($w.Count -ne 2 -or -not [int]::TryParse($w[1], [ref]$n) -or $n -lt 4 -or $n -gt 20) { Write-Status "refused: $Step"; return 'fail' }
      $wpr = Join-Path $env:SystemRoot 'System32\wpr.exe'
      if (-not (Test-Path $wpr)) { Write-Status 'wpr-wiggle: no wpr.exe'; return 'fail' }
      $free = [int]((Get-PSDrive C).Free / 1MB)
      if ($free -lt 3000) { Write-Status "wpr-wiggle: only $free MB free"; return 'fail' }
      $os = Get-CimInstance Win32_OperatingSystem
      Write-Status ('wpr-wiggle: memory free {0} of {1} MB, commit free {2} MB' -f [int]($os.FreePhysicalMemory / 1KB), [int]($os.TotalVisibleMemorySize / 1KB), [int]($os.FreeVirtualMemory / 1KB))
      $prof = Join-Path $env:TEMP 'stall.wprp'
      Copy-Item (Join-Path (Join-Path $Share 'watch') 'stall.wprp') $prof -Force
      $o = & $wpr -start $prof 2>&1
      Write-Status ('wpr-wiggle: start exit {0} {1}' -f $LASTEXITCODE, ((($o | Out-String).Trim()) -replace '\s+', ' '))
      if ($LASTEXITCODE -ne 0) { return 'ok' }
      $q = [Diagnostics.Stopwatch]::GetTimestamp(); $now = Get-Date
      Write-Status ('wpr-wiggle: clock {0:HH:mm:ss.fff} = {1} ms' -f $now, [int64]($q * 1000.0 / [Diagnostics.Stopwatch]::Frequency))
      $tmp = Join-Path $env:TEMP 'wiggle.txt'; Remove-Item $tmp -Force -ErrorAction SilentlyContinue
      $p = Start-Process powershell.exe -ArgumentList ('-NoProfile -ExecutionPolicy Bypass -File "{0}" -Screen primary -Seconds {1} -Out "{2}"' -f (Join-Path (Join-Path $Share 'watch') 'Wiggle.ps1'), $n, $tmp) -WindowStyle Hidden -PassThru
      if (-not $p.WaitForExit(($n + 40) * 1000)) { try { $p.Kill() } catch { } }
      Write-Status 'wpr-wiggle: wiggle done'
      $etl = Join-Path $env:TEMP 'wpr-wiggle.etl'
      Remove-Item $etl -Force -ErrorAction SilentlyContinue
      $o = & $wpr -stop $etl -skipPdbGen 2>&1
      Write-Status ('wpr-wiggle: stop exit {0}' -f $LASTEXITCODE)
      if ($LASTEXITCODE -ne 0) { & $wpr -cancel 2>&1 | Out-Null }
      if (Test-Path $etl) {
        $dst = 'wpr-' + (Get-Date -Format 'yyyyMMdd-HHmmss') + '.etl'
        Copy-Item -LiteralPath $etl -Destination (Join-Path (Join-Path $Share 'logs') $dst) -Force
        Write-Status ('wpr-wiggle: {0} ({1} MB)' -f $dst, [int]((Get-Item $etl).Length / 1MB))
        Remove-Item $etl -Force
      }
      return 'ok'
    }
    'umd-traces' {
      # 1.9.20: umd-traces [1..6]: the newest dwm.exe NVK traces, zipped to logs\ (read only)
      $n = 2
      if ($w.Count -gt 2 -or ($w.Count -eq 2 -and (-not [int]::TryParse($w[1], [ref]$n) -or $n -lt 1 -or $n -gt 6))) { Write-Status "refused: $Step"; return 'fail' }
      $f = @(Get-ChildItem 'C:\Users\Public\swidd' -Filter 'swgpu-trace-dwm.exe-*.txt' -ErrorAction SilentlyContinue | Sort-Object LastWriteTime -Descending | Select-Object -First $n)
      if ($f.Count -eq 0) { Write-Status 'umd-traces: none'; return 'ok' }
      $tmp = Join-Path $env:TEMP 'umdtraces'
      if (Test-Path $tmp) { Remove-Item $tmp -Recurse -Force }
      New-Item -ItemType Directory -Path $tmp -Force | Out-Null
      foreach ($x in $f) {
        Write-Status ('umd-traces: {0} {1} KB, {2:HH:mm:ss} .. {3:HH:mm:ss}' -f $x.Name, [int]($x.Length / 1KB), $x.CreationTime, $x.LastWriteTime)
        Copy-Item -LiteralPath $x.FullName -Destination $tmp -Force
      }
      $zip = Join-Path $env:TEMP 'umdtraces.zip'
      Compress-Archive -Path (Join-Path $tmp '*') -DestinationPath $zip -Force
      $dst = 'umd-traces-' + (Get-Date -Format 'yyyyMMdd-HHmmss') + '.zip'
      Copy-Item -LiteralPath $zip -Destination (Join-Path (Join-Path $Share 'logs') $dst) -Force
      Remove-Item $tmp -Recurse -Force; Remove-Item $zip -Force
      $q = [Diagnostics.Stopwatch]::GetTimestamp(); $now = Get-Date
      Write-Status ('umd-traces: {0}; clock {1:HH:mm:ss.fff} = {2} ms' -f $dst, $now, [int64]($q * 1000.0 / [Diagnostics.Stopwatch]::Frequency))
      return 'ok'
    }
    'merged-log' {
      # 1.8.2: the whole swrumd.log (the GPU-mode boot's lines are older than the tail merged-collect keeps)
      $src = 'C:\Users\Public\swrumd.log'
      if (-not (Test-Path $src)) { Write-Status 'merged-log: no swrumd.log'; return 'ok' }
      $dst = Join-Path (Join-Path $Share 'logs') ('swrumd-{0:yyyyMMdd-HHmmss}.log' -f (Get-Date))
      Copy-Item -LiteralPath $src -Destination $dst -Force
      Write-Status ('merged-log: {0} ({1} KB)' -f (Split-Path $dst -Leaf), [int]((Get-Item $dst).Length / 1KB))
      return 'ok'
    }
    'gpu-desktop-off' {
      # 1.8.3: what SwitchCenter's GPU desktop switch does when turned off (the old IddCx desktop)
      $dir = 'C:\ProgramData\SwitchWOA\GpuDesktop'
      $o = (& schtasks.exe /Delete /TN 'SwitchWOA\GpuDesktop' /F 2>&1) -join ' '
      Remove-Item (Join-Path $dir 'enabled.txt') -Force -ErrorAction SilentlyContinue
      $r = ''
      if (Test-Path (Join-Path $dir 'Render.ps1')) { $r = (Invoke-Kit (Join-Path $dir 'Render.ps1') @('-Mode', 'DesktopStop')) -split "`n" | Select-Object -Last 3 | ForEach-Object { $_.Trim() } }
      Write-Status ('gpu-desktop-off: task: {0}; marker gone {1}; DesktopStop: {2}' -f $o, (-not (Test-Path (Join-Path $dir 'enabled.txt'))), ($r -join ' / '))
      return 'ok'
    }
    'merged-seq' {
      # 1.8.4: the render half's DDI call sequence (written through to disk, survives a hang)
      $n = 0
      foreach ($src in 'C:\switchdisplay-render-seq.bin', 'C:\switchrender-seq.bin') {
        if (Test-Path $src) { Copy-Item -LiteralPath $src -Destination (Join-Path (Join-Path $Share 'logs') (Split-Path $src -Leaf)) -Force; $n++ }
      }
      Write-Status ('merged-seq: {0} file(s)' -f $n)
      return 'ok'
    }
    'merged-regseq' {
      # 1.8.5: Parameters\Render Seq (REG_BINARY, flushed to the hive) as decimal bytes
      $p = Get-ItemProperty -LiteralPath 'HKLM:\SYSTEM\CurrentControlSet\Services\switchdisplay\Parameters\Render' -ErrorAction SilentlyContinue
      $b = $p.Seq
      $o = @('SeqCount=' + $p.SeqCount)
      if ($b) { $o += (($b | ForEach-Object { [string]$_ }) -join ' ') }
      Set-Content -Path (Join-Path (Join-Path $Share 'logs') 'merged-regseq.txt') -Value $o -Encoding ascii
      Write-Status ('merged-regseq: {0} bytes, SeqCount {1}' -f $(if ($b) { $b.Count } else { 0 }), $p.SeqCount)
      return 'ok'
    }
    'pull-dxgkrnl' {
      # 1.9.10: read-only copy of the installed dxgkrnl.sys to logs (which check refuses the flips)
      $src = Join-Path $env:SystemRoot 'System32\drivers\dxgkrnl.sys'
      Copy-Item -LiteralPath $src -Destination (Join-Path (Join-Path $Share 'logs') 'dxgkrnl-switch.sys') -Force
      Write-Status ('pull-dxgkrnl: {0} KB, version {1}' -f [int]((Get-Item $src).Length / 1KB), (Get-Item $src).VersionInfo.FileVersion)
      $m2 = Join-Path $env:SystemRoot 'System32\drivers\dxgmms2.sys'
      Copy-Item -LiteralPath $m2 -Destination (Join-Path (Join-Path $Share 'logs') 'dxgmms2-switch.sys') -Force
      foreach ($u in 'dxgi.dll', 'd3d11.dll', 'dwmcore.dll') { Copy-Item -LiteralPath (Join-Path $env:SystemRoot ('System32\' + $u)) -Destination (Join-Path (Join-Path $Share 'logs') ('switch-' + $u)) -Force }
      Write-Status 'pull-dxgkrnl: dxgi, d3d11, dwmcore copied'
      return 'ok'
    }
    'cur-mode' {
      # 1.9.11: read only: the display mode dxgkrnl keeps for each GDI display (KMTQAITYPE_CURRENTDISPLAYMODE)
      if (-not ('SwrCurMode' -as [type])) {
        Add-Type -TypeDefinition @'
using System; using System.Runtime.InteropServices;
public static class SwrCurMode {
  [DllImport("gdi32.dll")] static extern int D3DKMTOpenAdapterFromGdiDisplayName(byte[] p);
  [DllImport("gdi32.dll")] static extern int D3DKMTCloseAdapter(byte[] p);
  [StructLayout(LayoutKind.Sequential)] struct QAI { public uint hAdapter; public int Type; public IntPtr Data; public uint Size; }
  [DllImport("gdi32.dll")] static extern int D3DKMTQueryAdapterInfo(ref QAI p);
  public static string Get(string name) {
    byte[] o = new byte[80];
    byte[] n = System.Text.Encoding.Unicode.GetBytes(name);
    Array.Copy(n, o, Math.Min(n.Length, 62));
    int st = D3DKMTOpenAdapterFromGdiDisplayName(o);
    if (st != 0) return name + " open 0x" + st.ToString("X8");
    uint h = BitConverter.ToUInt32(o, 64); uint src = BitConverter.ToUInt32(o, 76);
    IntPtr b = Marshal.AllocHGlobal(64);
    for (int i = 0; i < 64; i += 4) Marshal.WriteInt32(b, i, 0);
    Marshal.WriteInt32(b, 0, (int)src);
    QAI q = new QAI(); q.hAdapter = h; q.Type = 9; q.Data = b; q.Size = 48;
    st = D3DKMTQueryAdapterInfo(ref q);
    string r = name + " source " + src + " status 0x" + st.ToString("X8") + " :";
    for (int i = 1; i < 11; i++) r += " " + Marshal.ReadInt32(b, i * 4);
    Marshal.FreeHGlobal(b);
    D3DKMTCloseAdapter(BitConverter.GetBytes(h));
    return r + " (w h fmt hz num den scan orient fixed flags)";
  }
}
'@
      }
      foreach ($d in '\\.\DISPLAY1', '\\.\DISPLAY2', '\\.\DISPLAY3') { Write-Status ('cur-mode: ' + [SwrCurMode]::Get($d)) }
      return 'ok'
    }
    'live-etw' {
      # 1.9.8: ETW of DxgKrnl/DXGI/D3D11/DWM for a few seconds, dwm.exe is left alone; only the .etl is copied
      $sec = 3
      if ($w.Count -eq 2) { if (-not [int]::TryParse($w[1], [ref]$sec) -or $sec -lt 1 -or $sec -gt 15) { Write-Status "refused: $Step"; return 'fail' } }
      $logs = Join-Path $Share 'logs'
      $dir = 'C:\Users\Public\swretw'
      if (-not (Test-Path $dir)) { New-Item -ItemType Directory -Path $dir -Force | Out-Null }
      $etl = Join-Path $dir ('live-' + (Get-Date -Format 'yyyyMMdd-HHmmss') + '.etl')
      $pf = Join-Path $dir 'providers.txt'
      $prov = @(
        '{802EC45A-1E99-4B83-9920-87C98277BA9D} 0xFFFFFFFFFFFFFFFF 5',
        '{CA11C036-0102-4A2D-A6AD-F03CFED5D3C9} 0xFFFFFFFFFFFFFFFF 5',
        '{DB6F6DDB-AC77-4E88-8253-819DF9BBF140} 0xFFFFFFFFFFFFFFFF 5',
        '{9E9BBA3C-2E38-40CB-99F4-9E8281425164} 0xFFFFFFFFFFFFFFFF 5',
        '{A2D1C713-093B-43A7-B445-D09370EC9F47} 0xFFFFFFFFFFFFFFFF 5'
      )
      Set-Content -Path $pf -Value $prov -Encoding ascii
      & logman.exe stop swretw -ets 2>&1 | Out-Null
      $o = & logman.exe start swretw -ets -pf $pf -o $etl -bs 1024 -nb 64 256 -max 256 -mode Sequential 2>&1
      Write-Status ('live-etw: start: ' + (($o | Out-String).Trim() -replace '\s+', ' '))
      Start-Sleep -Seconds $sec
      $o = & logman.exe stop swretw -ets 2>&1
      if (Test-Path $etl) { Copy-Item -LiteralPath $etl -Destination $logs -Force; Write-Status ('live-etw: {0} ({1} KB)' -f (Split-Path $etl -Leaf), [int]((Get-Item $etl).Length / 1KB)); Remove-Item -LiteralPath $etl -Force } else { Write-Status 'live-etw: no file' }
      return 'ok'
    }
    'topology-etw' {
      # 1.9.16: topology-etw internal|clone|extend|external: ETW of DxgKrnl + Win32k while Windows changes the topology
      if ($w.Count -ne 2 -or $w[1] -notmatch '^(internal|clone|extend|external)$') { Write-Status "refused: $Step"; return 'fail' }
      $logs = Join-Path $Share 'logs'
      $dir = 'C:\Users\Public\swretw'
      if (-not (Test-Path $dir)) { New-Item -ItemType Directory -Path $dir -Force | Out-Null }
      $etl = Join-Path $dir ('topo-' + (Get-Date -Format 'yyyyMMdd-HHmmss') + '.etl')
      $pf = Join-Path $dir 'providers.txt'
      $prov = @(
        '{802EC45A-1E99-4B83-9920-87C98277BA9D} 0xFFFFFFFFFFFFFFFF 5',
        '{8C416C79-D49B-4F01-A467-E56D3AA8234C} 0xFFFFFFFFFFFFFFFF 5'
      )
      Set-Content -Path $pf -Value $prov -Encoding ascii
      & logman.exe stop swretw -ets 2>&1 | Out-Null
      $o = & logman.exe start swretw -ets -pf $pf -o $etl -bs 1024 -nb 64 256 -max 256 -mode Sequential 2>&1
      Write-Status ('topology-etw: start: ' + (($o | Out-String).Trim() -replace '\s+', ' '))
      $tmp = Join-Path $env:TEMP 'topo.txt'; Remove-Item $tmp -Force -ErrorAction SilentlyContinue
      $p = Start-Process powershell.exe -ArgumentList ('-NoProfile -ExecutionPolicy Bypass -File "{0}" -Mode {1} -Out "{2}"' -f (Join-Path (Join-Path $Share 'watch') 'Topo.ps1'), $w[1], $tmp) -WindowStyle Hidden -PassThru
      if (-not $p.WaitForExit(20000)) { Write-Status 'topology-etw: no end after 20 s'; try { $p.Kill() } catch { } }
      if (Test-Path $tmp) { Write-Status ('topology-etw: ' + (Get-Content $tmp -TotalCount 1)) }
      $o = & logman.exe stop swretw -ets 2>&1
      if (Test-Path $etl) { Copy-Item -LiteralPath $etl -Destination $logs -Force; Write-Status ('topology-etw: {0} ({1} KB)' -f (Split-Path $etl -Leaf), [int]((Get-Item $etl).Length / 1KB)); Remove-Item -LiteralPath $etl -Force } else { Write-Status 'topology-etw: no file' }
      return 'ok'
    }
    'dwm-restart' {
      # 1.9.42: dwm.exe starts again (new swrumd.dll, or the picture back after a black screen); no trace
      Remove-Item 'C:\Users\Public\swrumd-dwm.txt' -Force -ErrorAction SilentlyContinue
      & taskkill.exe /f /im dwm.exe 2>&1 | Out-Null
      Start-Sleep -Seconds 8
      Write-Status ('dwm-restart: dwm now pid(s) ' + ((Get-Process dwm -ErrorAction SilentlyContinue | ForEach-Object { $_.Id }) -join ','))
      return 'ok'
    }
    'merged-etw' {
      # 1.9.0: ETW of DxgKrnl/DXGI/D3D11/DWM while dwm.exe restarts. arg = seconds (default 40)
      $sec = 40
      if ($w.Count -eq 2) { if (-not [int]::TryParse($w[1], [ref]$sec) -or $sec -lt 5 -or $sec -gt 300) { Write-Status "refused: $Step"; return 'fail' } }
      $logs = Join-Path $Share 'logs'
      $dir = 'C:\Users\Public\swretw'
      if (-not (Test-Path $dir)) { New-Item -ItemType Directory -Path $dir -Force | Out-Null }
      $stamp = Get-Date -Format 'yyyyMMdd-HHmmss'
      $etl = Join-Path $dir ('dwm-' + $stamp + '.etl')
      $pf = Join-Path $dir 'providers.txt'
      $prov = @(
        '{802EC45A-1E99-4B83-9920-87C98277BA9D} 0xFFFFFFFFFFFFFFFF 5',
        '{CA11C036-0102-4A2D-A6AD-F03CFED5D3C9} 0xFFFFFFFFFFFFFFFF 5',
        '{DB6F6DDB-AC77-4E88-8253-819DF9BBF140} 0xFFFFFFFFFFFFFFFF 5',
        '{9E9BBA3C-2E38-40CB-99F4-9E8281425164} 0xFFFFFFFFFFFFFFFF 5',
        '{A2D1C713-093B-43A7-B445-D09370EC9F47} 0xFFFFFFFFFFFFFFFF 5'
      )
      Set-Content -Path $pf -Value $prov -Encoding ascii
      Remove-Item 'C:\Users\Public\swrumd-dwm.txt' -Force -ErrorAction SilentlyContinue   # 1.9.15: a left-over count ran out at a later boot = black screen
      & logman.exe stop swretw -ets 2>&1 | Out-Null
      $o = & logman.exe start swretw -ets -pf $pf -o $etl -bs 1024 -nb 64 256 -max 512 -mode Sequential 2>&1
      Write-Status ('merged-etw: logman start: ' + (($o | Out-String).Trim() -replace '\s+', ' '))
      Start-Sleep -Seconds 3
      $d = Get-Process dwm -ErrorAction SilentlyContinue
      Write-Status ('merged-etw: killing dwm pid(s) ' + (($d | ForEach-Object { $_.Id }) -join ','))
      & taskkill.exe /f /im dwm.exe 2>&1 | Out-Null
      Start-Sleep -Seconds $sec
      $o = & logman.exe stop swretw -ets 2>&1
      Write-Status ('merged-etw: logman stop: ' + (($o | Out-String).Trim() -replace '\s+', ' '))
      $d = Get-Process dwm -ErrorAction SilentlyContinue
      Write-Status ('merged-etw: dwm now pid(s) ' + (($d | ForEach-Object { $_.Id }) -join ','))
      $xml = Join-Path $dir ('dwm-' + $stamp + '.xml')
      & tracerpt.exe $etl -o $xml -of XML -y 2>&1 | Out-Null
      foreach ($f in $etl, $xml) { if (Test-Path $f) { Copy-Item -LiteralPath $f -Destination $logs -Force } }
      $sz = 0; if (Test-Path $xml) { $sz = [int]((Get-Item $xml).Length / 1KB) }
      Write-Status ('merged-etw: {0} ({1} KB xml)' -f (Split-Path $etl -Leaf), $sz)
      return 'ok'
    }
    'qdc' {
      # 1.9.1: QueryDisplayConfig dump -> logs\qdc-<name>.txt
      if ($w.Count -ne 2 -or $w[1] -notmatch '^[A-Za-z0-9_.-]{1,32}$') { Write-Status "refused: $Step"; return 'fail' }
      $out = Join-Path (Join-Path $Share 'logs') ('qdc-' + $w[1] + '.txt')
      $tmp = 'C:\Users\Public\swr-qdc.txt'
      & powershell.exe -NoProfile -ExecutionPolicy Bypass -File (Join-Path (Join-Path $Share 'watch') 'Qdc.ps1') -Out $tmp 2>&1 | Out-Null
      if (Test-Path $tmp) { Copy-Item -LiteralPath $tmp -Destination $out -Force; Write-Status ('qdc: ' + ((Get-Content $tmp | Where-Object { $_ -match 'r=' }) -join ' / ')) } else { Write-Status 'qdc: no output' }
      return 'ok'
    }
    'etw-boot-on' {
      # 1.9.2: boot-time ETW (autologger SwrBoot) of DxgKrnl, from the next boot on
      $k = 'HKLM:\SYSTEM\CurrentControlSet\Control\WMI\Autologger\SwrBoot'
      $dir = 'C:\Users\Public\swretw'
      if (-not (Test-Path $dir)) { New-Item -ItemType Directory -Path $dir -Force | Out-Null }
      if (Test-Path $k) { Remove-Item -Path $k -Recurse -Force }
      New-Item -Path $k -Force | Out-Null
      New-ItemProperty -Path $k -Name Start -PropertyType DWord -Value 1 -Force | Out-Null
      New-ItemProperty -Path $k -Name Guid -PropertyType String -Value ('{' + [guid]::NewGuid().ToString() + '}') -Force | Out-Null
      New-ItemProperty -Path $k -Name FileName -PropertyType String -Value (Join-Path $dir 'boot.etl') -Force | Out-Null
      New-ItemProperty -Path $k -Name BufferSize -PropertyType DWord -Value 1024 -Force | Out-Null
      New-ItemProperty -Path $k -Name MinimumBuffers -PropertyType DWord -Value 64 -Force | Out-Null
      New-ItemProperty -Path $k -Name MaximumBuffers -PropertyType DWord -Value 256 -Force | Out-Null
      New-ItemProperty -Path $k -Name MaxFileSize -PropertyType DWord -Value 400 -Force | Out-Null
      New-ItemProperty -Path $k -Name LogFileMode -PropertyType DWord -Value 1 -Force | Out-Null
      New-ItemProperty -Path $k -Name FlushTimer -PropertyType DWord -Value 1 -Force | Out-Null
      $pk = Join-Path $k '{802EC45A-1E99-4B83-9920-87C98277BA9D}'
      New-Item -Path $pk -Force | Out-Null
      New-ItemProperty -Path $pk -Name Enabled -PropertyType DWord -Value 1 -Force | Out-Null
      New-ItemProperty -Path $pk -Name EnableLevel -PropertyType DWord -Value 5 -Force | Out-Null
      New-ItemProperty -Path $pk -Name MatchAnyKeyword -PropertyType QWord -Value ([int64]-1) -Force | Out-Null
      Write-Status 'etw-boot-on: autologger SwrBoot set (DxgKrnl, from the next boot)'
      return 'ok'
    }
    'etw-boot-off' {
      if ($w.Count -ne 2 -or $w[1] -notmatch '^[A-Za-z0-9_.-]{1,32}$') { Write-Status "refused: $Step"; return 'fail' }
      $k = 'HKLM:\SYSTEM\CurrentControlSet\Control\WMI\Autologger\SwrBoot'
      $o = & logman.exe stop SwrBoot -ets 2>&1
      if (Test-Path $k) { Remove-Item -Path $k -Recurse -Force }
      $etl = 'C:\Users\Public\swretw\boot.etl'
      $logs = Join-Path $Share 'logs'
      if (-not (Test-Path $etl)) { Write-Status 'etw-boot-off: autologger removed; no boot.etl'; return 'ok' }
      $dst = Join-Path $logs ('boot-' + $w[1] + '.etl')
      $xml = 'C:\Users\Public\swretw\boot.xml'
      & tracerpt.exe $etl -o $xml -of XML -y 2>&1 | Out-Null
      Copy-Item -LiteralPath $etl -Destination $dst -Force
      if (Test-Path $xml) { Copy-Item -LiteralPath $xml -Destination (Join-Path $logs ('boot-' + $w[1] + '.xml')) -Force }
      Remove-Item -LiteralPath $etl -Force -ErrorAction SilentlyContinue
      $sz = 0; if (Test-Path $xml) { $sz = [int]((Get-Item $xml).Length / 1MB) }
      Write-Status ('etw-boot-off: autologger removed; boot-{0}.etl ({1} MB xml)' -f $w[1], $sz)
      return 'ok'
    }
    'pubflag' {
      # 1.9.3: pubflag <swrumd-xxx|swidd-xxx> on|off -> C:\Users\Public\<name>.txt
      if ($w.Count -ne 3 -or $w[1] -notmatch '^(swrumd|swidd)-[a-z0-9-]{1,32}$' -or $w[2] -notmatch '^(on|off)$') { Write-Status "refused: $Step"; return 'fail' }
      $f = 'C:\Users\Public\' + $w[1] + '.txt'
      if ($w[2] -eq 'on') { Set-Content -Path $f -Value 'on' -Encoding ascii } else { Remove-Item $f -Force -ErrorAction SilentlyContinue }
      Write-Status ('pubflag: {0} {1}' -f $w[1], $w[2])
      return 'ok'
    }
    'merged-cleanup' {
      Remove-Item 'C:\Users\Public\swrumd-dwm.txt' -Force -ErrorAction SilentlyContinue
      Write-Status 'merged-cleanup: swrumd-dwm.txt removed'
      return 'ok'
    }
    'display-param' {
      $names = @('FullWanted', 'FullTry', 'TestCrashFull', 'PrimDescLive', 'FlipMode', 'CloneTrace', 'CloneFix', 'RenderDebug')
      if ($w.Count -ne 3 -or $names -notcontains $w[1] -or (@('0', '1', 'clear') -notcontains $w[2] -and -not (@('PrimDescLive', 'CloneFix') -contains $w[1] -and $w[2] -match '^[0-9]{1,4}$'))) { Write-Status "refused: $Step"; return 'fail' }
      $dk = 'HKLM:\SYSTEM\CurrentControlSet\Services\switchdisplay\Parameters'
      $old = (Get-ItemProperty -LiteralPath $dk -ErrorAction SilentlyContinue).($w[1])
      if ($w[2] -eq 'clear') { Remove-ItemProperty -LiteralPath $dk -Name $w[1] -ErrorAction SilentlyContinue }
      else { Set-ItemProperty -LiteralPath $dk -Name $w[1] -Value ([int]$w[2]) -Type DWord }
      Write-Status ('display-param: {0} {1} -> {2}' -f $w[1], $(if ($null -eq $old) { 'none' } else { $old }), $w[2])
      return 'ok'
    }
    'display-status' {
      $p = Get-ItemProperty -LiteralPath 'HKLM:\SYSTEM\CurrentControlSet\Services\switchdisplay\Parameters' -ErrorAction SilentlyContinue
      $o = foreach ($n in 'Version', 'StartCount', 'ModeNow', 'FullWanted', 'FullTry', 'FullConfirmed', 'FallbackCount', 'FallbackAt', 'TestCrashFull', 'TestCrashedAt', 'DriverLoads', 'BootDecisions', 'ReloadsInBoot') {
        $v = $p.$n; if ($n -eq 'Version' -and $null -ne $v) { $v = '0x{0:X}' -f [uint32]$v }
        '{0}={1}' -f $n, $(if ($null -eq $v) { '-' } else { $v })
      }
      $boot = (Get-CimInstance Win32_OperatingSystem -ErrorAction SilentlyContinue).LastBootUpTime
      $bc = @(Get-WinEvent -FilterHashtable @{ LogName = 'System'; Id = 1001; ProviderName = 'Microsoft-Windows-WER-SystemErrorReporting' } -MaxEvents 1 -ErrorAction SilentlyContinue)
      Write-Status ('display-status: ' + ($o -join ' ') + (' boot {0:yyyy-MM-dd HH:mm:ss}' -f $boot) + $(if ($bc.Count) { (' last bugcheck event {0:yyyy-MM-dd HH:mm:ss}' -f $bc[0].TimeCreated) } else { ' no bugcheck event' }))
      return 'ok'
    }
    'reboot' {
      if ($w.Count -ne 1) { Write-Status "refused: $Step"; return 'fail' }
      & shutdown.exe /r /t 15 /c 'SwitchWOA test watcher: restart for the test job' | Out-Null
      Write-Status 'reboot: Windows restarts in 15 s'
      return 'reboot'
    }
    'gpu-usage' {
      # 1.9.32: switchgpu 0.23.14 SWGPU_IOCTL_H3_USAGE, the same read the control center does.
      $n = 0
      if ($w.Count -ne 2 -or -not [int]::TryParse($w[1], [ref]$n) -or $n -lt 1 -or $n -gt 120) { Write-Status "refused: $Step"; return 'fail' }
      $ver = (Get-ItemProperty -LiteralPath $GpuKey -ErrorAction SilentlyContinue).Version
      if ([int]$ver -lt 0x170E) { Write-Status ('gpu-usage: switchgpu 0x{0:X} is too old' -f [int]$ver); return 'fail' }
      if (-not ('GpuUse' -as [type])) {
        Add-Type -TypeDefinition @'
using System; using System.Runtime.InteropServices; using Microsoft.Win32.SafeHandles;
public static class GpuUse {
  [DllImport("cfgmgr32.dll", CharSet = CharSet.Unicode)] static extern int CM_Get_Device_Interface_List_SizeW(out uint n, ref Guid g, string d, uint f);
  [DllImport("cfgmgr32.dll", CharSet = CharSet.Unicode)] static extern int CM_Get_Device_Interface_ListW(ref Guid g, string d, [Out] char[] b, uint n, uint f);
  [DllImport("kernel32.dll", CharSet = CharSet.Unicode, SetLastError = true)] static extern SafeFileHandle CreateFileW(string n, uint a, uint s, IntPtr sa, uint d, uint f, IntPtr t);
  [DllImport("kernel32.dll", SetLastError = true)] static extern bool DeviceIoControl(SafeFileHandle h, uint c, byte[] i, int il, byte[] o, int ol, out int r, IntPtr ov);
  public static byte[] Read() { Guid g = new Guid("2cc9cb4d-6412-4f31-a781-5d781e094b63"); uint n; if (CM_Get_Device_Interface_List_SizeW(out n, ref g, null, 0) != 0 || n < 2) return null;
    char[] b = new char[n]; if (CM_Get_Device_Interface_ListW(ref g, null, b, n, 0) != 0) return null; string p = new string(b, 0, Array.IndexOf(b, '\0'));
    using (SafeFileHandle h = CreateFileW(p, 0xC0000000, 3, IntPtr.Zero, 3, 0, IntPtr.Zero)) { if (h.IsInvalid) throw new System.ComponentModel.Win32Exception();
      byte[] o = new byte[64]; int r; if (!DeviceIoControl(h, 0x22E070, null, 0, o, 64, out r, IntPtr.Zero) || r != 64) throw new System.ComponentModel.Win32Exception(); return o; } }
}
'@
      }
      $line = @(); $first = $null; $b = $null
      try {
        for ($i = 0; $i -lt $n; $i++) {
          $b = [GpuUse]::Read()
          if ($null -eq $b) { Write-Status 'gpu-usage: no device interface'; return 'fail' }
          if ($null -eq $first) { $first = $b }
          $line += $(if ([BitConverter]::ToInt32($b, 8)) { '{0}' -f [BitConverter]::ToInt32($b, 12) } else { 'off' })
          Start-Sleep -Milliseconds 1000
        }
      } catch { Write-Status ('gpu-usage failed: ' + $_.Exception.Message); return 'fail' }
      $db = [BitConverter]::ToUInt64($b, 16) - [BitConverter]::ToUInt64($first, 16); $ds = [BitConverter]::ToUInt64($b, 24) - [BitConverter]::ToUInt64($first, 24)
      Write-Status ('gpu-usage: percent per second: ' + ($line -join ' '))
      Write-Status ('gpu-usage: average {0:0.0} % over {1:0.0} s, clock {2} kHz, samples {3}, skipped {4}' -f $(if ($ds) { 100.0 * $db / $ds } else { 0 }), ($ds / 1e6), [BitConverter]::ToInt32($b, 32), [BitConverter]::ToInt32($b, 36), [BitConverter]::ToInt32($b, 40))
      Write-Status ('gpu-usage: totals busy {0:0.000} s, sampled {1:0.000} s' -f ([BitConverter]::ToUInt64($b, 16) / 1e6), ([BitConverter]::ToUInt64($b, 24) / 1e6))
      return 'ok'
    }
    'cpu-top' {
      # 1.9.35: cpu-top <5..30>: who uses the CPU, memory, disk and queues right now (read only)
      $n = 0
      if ($w.Count -ne 2 -or -not [int]::TryParse($w[1], [ref]$n) -or $n -lt 5 -or $n -gt 30) { Write-Status "refused: $Step"; return 'fail' }
      $snap = { $h = @{}; Get-CimInstance Win32_Process -Property ProcessId, Name, KernelModeTime, UserModeTime, ReadTransferCount, WriteTransferCount | ForEach-Object { $h[[int]$_.ProcessId] = @($_.Name, [double]$_.KernelModeTime, [double]$_.UserModeTime, [double]$_.ReadTransferCount, [double]$_.WriteTransferCount) }; $h }
      $a = & $snap; $t = [Diagnostics.Stopwatch]::StartNew()
      Start-Sleep -Seconds $n
      $b = & $snap; $s = $t.Elapsed.TotalSeconds; $cores = [Environment]::ProcessorCount
      $r = @(foreach ($id in $b.Keys) { if ($a.ContainsKey($id) -and $a[$id][0] -eq $b[$id][0]) {
        $k = ($b[$id][1] - $a[$id][1]) / 1e7; $u = ($b[$id][2] - $a[$id][2]) / 1e7
        [pscustomobject]@{ N = $b[$id][0]; Id = $id; P = 100 * ($k + $u) / $s / $cores; K = 100 * $k / $s / $cores; IO = ($b[$id][3] - $a[$id][3] + $b[$id][4] - $a[$id][4]) / 1MB / $s } } })
      foreach ($x in @($r | Sort-Object P -Descending | Select-Object -First 14)) { Write-Status ('cpu-top: {0,5:0.0} % (kernel {1:0.0}) io {2:0.00} MB/s {3} {4}' -f $x.P, $x.K, $x.IO, $x.N, $x.Id) }
      $c = Get-CimInstance Win32_PerfFormattedData_PerfOS_Processor -Filter "Name='_Total'"
      $m = Get-CimInstance Win32_PerfFormattedData_PerfOS_Memory
      $d = Get-CimInstance Win32_PerfFormattedData_PerfDisk_PhysicalDisk -Filter "Name='_Total'"
      Write-Status ('cpu-top: total {0} % interrupt {1} % dpc {2} %; free {3} MB, commit {4} %, pages/s {5}; disk busy {6} % queue {7}' -f $c.PercentProcessorTime, $c.PercentInterruptTime, $c.PercentDPCTime, $m.AvailableMBytes, $m.PercentCommittedBytesInUse, $m.PagesPersec, $d.PercentDiskTime, $d.CurrentDiskQueueLength)
      foreach ($svc in 'switchcpu', 'switchfan', 'switchemc') {
        $k = Get-Item -LiteralPath "HKLM:\SYSTEM\CurrentControlSet\Services\$svc\Parameters" -ErrorAction SilentlyContinue
        if ($k) { Write-Status ('cpu-top: {0}: {1}' -f $svc, (@($k.GetValueNames() | Where-Object { $_ -match 'Khz|Freq|Temp|Rate|Profile|Auto|Duty' } | Sort-Object | Select-Object -First 16 | ForEach-Object { '{0}={1}' -f $_, $k.GetValue($_) }) -join ' ')) }
      }
      return 'ok'
    }
    'gpu-regs' {
      $k = Get-Item -LiteralPath $GpuKey
      $o = @(foreach ($v in @($k.GetValueNames() | Sort-Object)) { if ($v -match '^(H2|H3|F2|F3|G1|G3|Reset|Blit|AutoRes|Version$)' -and $k.GetValueKind($v) -eq 'DWord') { '{0}=0x{1:X}' -f $v, [int]$k.GetValue($v) } elseif ($v -match '^G3Clk') { $y = [byte[]]$k.GetValue($v); Write-Status ('gpu-regs: {0}: {1}' -f $v, (@(for ($j = 0; $j + 3 -lt $y.Length; $j += 4) { '{0:X8}' -f [BitConverter]::ToUInt32($y, $j) }) -join ' ')) } })
      for ($i = 0; $i -lt $o.Count; $i += 12) { Write-Status ('gpu-regs: ' + ($o[$i..([Math]::Min($i + 11, $o.Count - 1))] -join ' ')) }
      return 'ok'
    }
    'gpu-param' {
      $limits = @{ 'H3PteAperture' = 3; 'IdlePowerOffMs' = 600000; 'H2Recoveries' = 0; 'StatsMs' = 60000; 'IdleSlowdown' = 1 }   # 1.9.30: H2Recoveries 0 = forget old recoveries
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
      if ($name -eq 'StatsMs' -or $name -eq 'IdleSlowdown') { return 'ok' }   # 1.9.36: read at the next driver start; the job says when to restart
      return 'reboot'
    }
    'joy' {
      # 1.9.38: joy Install|Status|Test|XTest|Retry|Remove [seconds] - Joy-Con rail driver from <share>\..\joy (Install, Remove: user OK first)
      if ($w.Count -lt 2 -or $w.Count -gt 3 -or $w[1] -notmatch '^(Install|Status|Test|XTest|Retry|Remove|Save|Link|HidError|HidStart|Pair|BtWatch|BtRestart|Trace|Idle|HoldTest)$' -or ($w.Count -eq 3 -and $w[2] -notmatch '^\d{1,2}$')) { Write-Status "refused: $Step"; return 'fail' }
      if ($w[1] -eq 'Install') { Copy-Kit (Join-Path $Share 'joy') $JoyDir }
      else { if (-not (Test-Path $JoyDir)) { Write-Status 'joy: run joy Install first'; return 'fail' }; Copy-Item (Join-Path $Share 'joy\Joy.ps1') $JoyDir -Force }
      $t = Invoke-Kit (Join-Path $JoyDir 'Joy.ps1') $(if ($w.Count -eq 3) { @('-Mode', $w[1], '-Seconds', $w[2]) } else { @('-Mode', $w[1]) })
      foreach ($l in ($t -split "`n")) { if ($l.Trim()) { Write-Status ('  ' + $l.TrimEnd()) } }
      return 'ok'
    }
    'bt' {
      # 1.9.43: bt Status|Retry - switchbt from <share>\..\bt (Retry: ends the safe mode, user OK first)
      if ($w.Count -ne 2 -or $w[1] -notmatch '^(Status|Retry)$') { Write-Status "refused: $Step"; return 'fail' }
      $dir = 'C:\Users\Public\SwitchBtKit'
      if (-not (Test-Path $dir)) { New-Item -ItemType Directory -Path $dir -Force | Out-Null }
      Copy-Item (Join-Path $Share 'bt\Bluetooth.ps1') $dir -Force -ErrorAction Stop
      $t = Invoke-Kit (Join-Path $dir 'Bluetooth.ps1') @('-Mode', $w[1])
      foreach ($l in ($t -split "`n")) { if ($l.Trim() -and $l -notmatch 'driver trace|address|MAC') { Write-Status ('  ' + $l.TrimEnd()) } }
      return 'ok'
    }
    'screen-etw' {
      # 1.9.38: screen-etw <30..300>: ETW of DxgKrnl + Win32k + DWM while the screen goes off; the user wakes it (user OK first)
      $sec = 0
      if ($w.Count -ne 2 -or -not [int]::TryParse($w[1], [ref]$sec) -or $sec -lt 30 -or $sec -gt 300) { Write-Status "refused: $Step"; return 'fail' }
      $dir = 'C:\Users\Public\swretw'
      if (-not (Test-Path $dir)) { New-Item -ItemType Directory -Path $dir -Force | Out-Null }
      $etl = Join-Path $dir ('screen-' + (Get-Date -Format 'yyyyMMdd-HHmmss') + '.etl')
      $pf = Join-Path $dir 'providers.txt'
      Set-Content -Path $pf -Encoding ascii -Value @(
        '{802EC45A-1E99-4B83-9920-87C98277BA9D} 0xFFFFFFFFFFFFFFFF 4',
        '{8C416C79-D49B-4F01-A467-E56D3AA8234C} 0xFFFFFFFFFFFFFFFF 4',
        '{9E9BBA3C-2E38-40CB-99F4-9E8281425164} 0xFFFFFFFFFFFFFFFF 4')
      & logman.exe stop swretw -ets 2>&1 | Out-Null
      $o = & logman.exe start swretw -ets -pf $pf -o $etl -bs 1024 -nb 64 256 -max 512 -mode Sequential 2>&1
      Write-Status ('screen-etw: start: ' + (($o | Out-String).Trim() -replace '\s+', ' '))
      Add-Type -Namespace SwoaWatch -Name Scr -MemberDefinition '[DllImport("user32.dll")] public static extern bool PostMessage(IntPtr h, uint m, IntPtr w, IntPtr l);' -ErrorAction SilentlyContinue
      $t0 = Get-Date
      try {
        Set-KeepAwake $false
        Write-Status 'screen-etw: screen off now; wake it after about 15 s'
        [void][SwoaWatch.Scr]::PostMessage([IntPtr]0xFFFF, 0x112, [IntPtr]0xF170, [IntPtr]2)
        # The process is frozen in standby: wall-clock time, not a count of sleeps.
        while (((Get-Date) - $t0).TotalSeconds -lt $sec) { Start-Sleep -Seconds 1 }
      } finally {
        Set-KeepAwake $true
        $o = & logman.exe stop swretw -ets 2>&1
      }
      Write-Status ('screen-etw: stop: ' + (($o | Out-String).Trim() -replace '\s+', ' '))
      if (Test-Path $etl) { Copy-Item -LiteralPath $etl -Destination (Join-Path $Share 'logs') -Force; Write-Status ('screen-etw: {0} ({1} KB)' -f (Split-Path $etl -Leaf), [int]((Get-Item $etl).Length / 1KB)); Remove-Item -LiteralPath $etl -Force }
      return 'ok'
    }
    'screen-timeout' {
      # 1.9.38: screen-timeout never|restore|show - screen off and sleep after idle time (user OK 2026-12-20)
      if ($w.Count -ne 2 -or $w[1] -notmatch '^(never|restore|show)$') { Write-Status "refused: $Step"; return 'fail' }
      $save = Join-Path $Home0 'screen-timeout.txt'
      $set = @(@('SUB_VIDEO', 'VIDEOIDLE'), @('SUB_SLEEP', 'STANDBYIDLE'))
      $read = { @(foreach ($s in $set) {
        $hex = @(& powercfg.exe /query SCHEME_CURRENT $s[0] $s[1] | Where-Object { $_ -match ':\s*0x([0-9a-fA-F]{8})\s*$' } | ForEach-Object { [Convert]::ToInt64($Matches[1], 16) })
        if ($hex.Count -ge 2) { '{0} {1} {2} {3}' -f $s[0], $s[1], $hex[-2], $hex[-1] }
      }) }
      $old = @(& $read)
      Write-Status ('screen-timeout: before (setting, plugged in s, battery s): ' + ($old -join '; '))
      if ($w[1] -eq 'show') { return 'ok' }
      if ($old.Count -ne 2) { Write-Status 'screen-timeout: could not read the old values; nothing changed'; return 'fail' }
      if ($w[1] -eq 'never') {
        if (-not (Test-Path $save)) { Set-Content -Path $save -Value $old -Encoding ascii }
        $new = @($set | ForEach-Object { '{0} {1} 0 0' -f $_[0], $_[1] })
      } else {
        if (-not (Test-Path $save)) { Write-Status 'screen-timeout: no saved values'; return 'fail' }
        $new = @(Get-Content $save | Where-Object { $_ -match '^SUB_[A-Z]+ [A-Z]+ \d+ \d+$' })
      }
      foreach ($l in $new) {
        $p = $l -split ' '
        & powercfg.exe /setacvalueindex SCHEME_CURRENT $p[0] $p[1] $p[2] | Out-Null
        & powercfg.exe /setdcvalueindex SCHEME_CURRENT $p[0] $p[1] $p[3] | Out-Null
      }
      & powercfg.exe /setactive SCHEME_CURRENT | Out-Null
      $now = @(& $read)
      Write-Status ('screen-timeout: now: ' + ($now -join '; '))
      if (($now -join ';') -ne ($new -join ';')) { Write-Status 'screen-timeout: the new values were not taken'; return 'fail' }
      if ($w[1] -eq 'restore') { Remove-Item $save -Force -ErrorAction SilentlyContinue }
      return 'ok'
    }
    'smb-multichannel' {
      # 1.5.5: after a restart SMB to the PC hung until Explorer opened the share; the client
      # kept trying the PC's other interface (vEthernet 172.19.208.1, events 30822). The user
      # allowed turning SMB multichannel off on the Switch (2026-12-14).
      if ($w.Count -ne 2 -or ($w[1] -ne 'off' -and $w[1] -ne 'on')) { Write-Status "refused: $Step"; return 'fail' }
      $want = ($w[1] -eq 'on')
      try {
        $old = (Get-SmbClientConfiguration).EnableMultiChannel
        Set-SmbClientConfiguration -EnableMultiChannel $want -Confirm:$false -ErrorAction Stop
        $new = (Get-SmbClientConfiguration).EnableMultiChannel
        Write-Status ('smb-multichannel: EnableMultiChannel {0} -> {1}' -f $old, $new)
        return 'ok'
      } catch { Write-Status ('smb-multichannel failed: ' + $_.Exception.Message); return 'fail' }
    }
    'update-watcher' {
      $src = Join-Path (Join-Path $Share 'watch') 'Watch.ps1'
      if (-not (Test-Path $src)) { Write-Status "update-watcher: missing $src"; return 'fail' }
      Copy-Item $src (Join-Path $Home0 'Watch.ps1') -Force
      return 'restart'
    }
    'center-update' {
      # 1.9.49: center-update <folder on the share, centerNNNN>: puts that test build over the installed SwitchCenter
      # (user OK 2026-12-21). The old files stay in C:\ProgramData\SwitchWOA\center-old.
      if ($w.Count -ne 2 -or $w[1] -notmatch '^center[0-9]{3,5}[a-z]?$') { Write-Status "refused: $Step"; return 'fail' }
      $src = Join-Path (Join-Path $Share $w[1]) 'app'
      if (-not (Test-Path (Join-Path $src 'SwitchCenter.exe'))) { Write-Status "center-update: missing $src"; return 'fail' }
      $run = [string](Get-ItemProperty 'HKCU:\Software\Microsoft\Windows\CurrentVersion\Run' -ErrorAction SilentlyContinue).SwitchCenter
      $procs = @(Get-CimInstance Win32_Process -Filter "Name='SwitchCenter.exe'" -ErrorAction SilentlyContinue)
      foreach ($x in $procs) { Write-Status ('center-update: running {0}' -f $x.ExecutablePath) }
      Write-Status ('center-update: at login {0}' -f $run)
      $exe = $run.Trim().Trim('"')
      if (-not $exe -or -not (Test-Path $exe)) { $exe = [string]($procs | Select-Object -First 1).ExecutablePath }
      if (-not $exe -or $exe -notmatch '^[A-Z]:\\.+\\SwitchCenter\.exe$' -or -not (Test-Path $exe)) { Write-Status 'center-update: the installed SwitchCenter was not found'; return 'fail' }
      $dir = Split-Path $exe
      $old = 'C:\ProgramData\SwitchWOA\center-old'
      $new = Join-Path $env:TEMP 'swoa-center-new'
      $rc = Join-Path $env:windir 'System32\robocopy.exe'
      # from the share first, so that a broken connection cannot leave half a program
      & $rc $src $new /MIR /R:2 /W:2 /NFL /NDL /NJH /NJS /NP | Out-Null
      if ($LASTEXITCODE -ge 8) { Write-Status "center-update: copy from the share failed ($LASTEXITCODE)"; return 'fail' }
      $was = (Get-Item $exe).VersionInfo.ProductVersion
      if (-not (Test-Path (Join-Path $old 'SwitchCenter.exe'))) {
        & $rc $dir $old /E /R:2 /W:2 /NFL /NDL /NJH /NJS /NP | Out-Null
        if ($LASTEXITCODE -ge 8) { Write-Status "center-update: backup failed ($LASTEXITCODE)"; return 'fail' }
      }
      Get-Process SwitchCenter -ErrorAction SilentlyContinue | Stop-Process -Force
      Start-Sleep -Seconds 2
      & $rc $new $dir /E /R:5 /W:2 /NFL /NDL /NJH /NJS /NP | Out-Null
      $code = $LASTEXITCODE
      Start-Process (Join-Path $env:windir 'explorer.exe') ('"{0}"' -f $exe)      # as the normal user, not elevated
      # the first start of a new build can take longer than 6 s
      for ($i = 0; $i -lt 10; $i++) { Start-Sleep -Seconds 3; $now = @(Get-CimInstance Win32_Process -Filter "Name='SwitchCenter.exe'" -ErrorAction SilentlyContinue); if ($now.Count) { break } }
      Write-Status ('center-update: {0}: {1} -> {2}, copy={3}, running={4}' -f $dir, $was, (Get-Item $exe).VersionInfo.ProductVersion, $code, $now.Count)
      if ($code -ge 8 -or $now.Count -eq 0) { return 'fail' }
      return 'ok'
    }
    'center-check' {
      # 1.9.51: is SwitchCenter running, and the program errors of the last 30 minutes about it (read only)
      foreach ($x in @(Get-CimInstance Win32_Process -Filter "Name='SwitchCenter.exe'" -ErrorAction SilentlyContinue)) { Write-Status ('center-check: running {0} since {1:HH:mm:ss}' -f $x.ProcessId, $x.CreationDate) }
      $ev = @(Get-WinEvent -FilterHashtable @{ LogName = 'Application'; Level = 1, 2, 3; StartTime = (Get-Date).AddMinutes(-30) } -ErrorAction SilentlyContinue | Where-Object { (@($_.Properties | ForEach-Object { $_.Value }) -join ' ') -match 'SwitchCenter' } | Select-Object -First 4)
      foreach ($e in $ev) { $i = 0; foreach ($l in @(((@($e.Properties | ForEach-Object { $_.Value }) -join "`n") -split '[\r\n]+') | Where-Object { $_ } | Select-Object -First 14)) { Write-Status ('center-check: {0:HH:mm:ss} {1} {2}: {3}' -f $e.TimeCreated, $e.ProviderName, $e.Id, $l) } }
      return 'ok'
    }
    'uefi-version' {
      # 1.9.31: the UEFI Windows was started by, and USB devices that are present (read only)
      $b = Get-ItemProperty 'HKLM:\HARDWARE\DESCRIPTION\System\BIOS' -ErrorAction SilentlyContinue
      $o = Get-CimInstance Win32_OperatingSystem
      Write-Status ('uefi-version: {0}; Windows started {1:yyyy-MM-dd HH:mm:ss}' -f $b.BIOSVersion, $o.LastBootUpTime)
      foreach ($d in @(Get-PnpDevice -PresentOnly -ErrorAction SilentlyContinue | Where-Object { $_.InstanceId -match '^(USB|ACPI\\NVDA|ACPI\\SWOA)' })) {
        Write-Status ('  {0} | {1} | {2}' -f $d.Status, $d.FriendlyName, $d.InstanceId)
      }
      return 'ok'
    }
    'kit-logs' {
      # 1.9.29: kit-logs: the GPU kit's own log files from C:\ to logs\kit-<time> (read only)
      $dst = Join-Path (Join-Path $Share 'logs') ('kit-{0:yyyyMMdd-HHmmss}' -f (Get-Date))
      New-Item -ItemType Directory -Force $dst | Out-Null
      $f = @(Get-ChildItem 'C:\SwitchWOA-*.txt' -File -ErrorAction SilentlyContinue | Where-Object { $_.LastWriteTime -gt (Get-Date).AddHours(-2) -and $_.Length -lt 40MB })
      foreach ($x in $f) { Copy-Item $x.FullName $dst -Force }
      Write-Status ('kit-logs: {0} file(s) -> {1}' -f $f.Count, $dst)
      return 'ok'
    }
    'relupdate' {
      # 1.9.28: relupdate old|new|status: the release's own packages from relupdate\old and relupdate\new.
      #   old: force the previous release's drivers onto the devices. new: exactly what the control center's
      #   update does (add-driver, then CONFIGFLAG_REINSTALL for the next boot; touch is installed at once).
      if ($w.Count -ne 2 -or $w[1] -notmatch '^(old|new|status)$') { Write-Status "refused: $Step"; return 'fail' }
      if (-not ('RelUpd' -as [type])) {
        Add-Type -TypeDefinition @'
using System; using System.Runtime.InteropServices;
public static class RelUpd {
  [DllImport("newdev.dll", CharSet = CharSet.Unicode, SetLastError = true)] static extern bool UpdateDriverForPlugAndPlayDevicesW(IntPtr w, string id, string inf, uint flags, out bool reboot);
  [DllImport("cfgmgr32.dll", CharSet = CharSet.Unicode)] static extern int CM_Locate_DevNodeW(out uint d, string id, uint f);
  [DllImport("cfgmgr32.dll")] static extern int CM_Get_DevNode_Registry_PropertyW(uint d, uint p, out uint t, ref uint b, ref uint l, uint f);
  [DllImport("cfgmgr32.dll")] static extern int CM_Set_DevNode_Registry_PropertyW(uint d, uint p, ref uint b, uint l, uint f);
  public static string Force(string id, string inf) { bool r; bool ok = UpdateDriverForPlugAndPlayDevicesW(IntPtr.Zero, id, inf, 1, out r); return ok ? "ok, reboot " + r : "error 0x" + Marshal.GetLastWin32Error().ToString("X8"); }
  public static string Mark(string inst) { uint d, t, f = 0, l = 4; int c = CM_Locate_DevNodeW(out d, inst, 0); if (c != 0) return "locate CR " + c;
    if (CM_Get_DevNode_Registry_PropertyW(d, 0x0B, out t, ref f, ref l, 0) != 0) f = 0; f |= 0x20; return "CR " + CM_Set_DevNode_Registry_PropertyW(d, 0x0B, ref f, 4, 0); }
}
'@
      }
      $set = @(@('SWOA0501', 'Switch-Touch\switchtouch.inf'), @('SWOA0E01', 'Switch-Display\switchdisplay.inf'), @('SWOA0F01', 'Switch-Gpu\switchgpu.inf'))
      $local = Join-Path $Home0 'relupdate'
      if ($w[1] -ne 'status') {
        $src = Join-Path (Join-Path $Share 'relupdate') $w[1]
        if (-not (Test-Path $src)) { Write-Status "relupdate: missing $src"; return 'fail' }
        foreach ($k in 'Switch-Touch', 'Switch-Display', 'Switch-Gpu') { Copy-Kit (Join-Path $src $k) (Join-Path (Join-Path $local $w[1]) $k) }
      }
      foreach ($x in $set) {
        $inst = @(Get-ChildItem ('HKLM:\SYSTEM\CurrentControlSet\Enum\ACPI\' + $x[0]) -ErrorAction SilentlyContinue | ForEach-Object { 'ACPI\' + $x[0] + '\' + $_.PSChildName })[0]
        if (-not $inst) { Write-Status ('relupdate: no device ' + $x[0]); continue }
        if ($w[1] -ne 'status') {
          $inf = Join-Path (Join-Path $local $w[1]) $x[1]
          $t0 = Get-Date
          if ($w[1] -eq 'old') { $r = [RelUpd]::Force('ACPI\' + $x[0], $inf) }
          elseif ($x[0] -eq 'SWOA0501') { & pnputil.exe /add-driver $inf /install | Out-Null; $r = "pnputil $LASTEXITCODE (live)" }
          else { & pnputil.exe /add-driver $inf | Out-Null; $r = "pnputil $LASTEXITCODE, mark " + [RelUpd]::Mark($inst) }
          Write-Status ('relupdate {0} {1}: {2}, {3:N0} s' -f $w[1], $x[0], $r, ((Get-Date) - $t0).TotalSeconds)
        }
        $d = Get-PnpDevice -InstanceId $inst -ErrorAction SilentlyContinue
        $v = (Get-PnpDeviceProperty -InstanceId $inst -KeyName 'DEVPKEY_Device_DriverVersion' -ErrorAction SilentlyContinue).Data
        Write-Status ('relupdate: {0} driver {1} status {2} problem {3}' -f $x[0], $v, $d.Status, $d.Problem)
      }
      $g = Get-ItemProperty -LiteralPath $GpuKey -ErrorAction SilentlyContinue
      Write-Status ('relupdate: switchgpu recoveries {0}, last reason {1}, culprit chid {2}, result {3}' -f $g.H2Recoveries, $g.H2LastReason, $g.H2LastCulprit, $g.H2LastResult)
      return 'ok'
    }
    'minidumps' {
      # 1.9.27: display-param RenderDebug
      # 1.9.26: minidumps [1..4]: newest blue screen minidumps and display watchdog reports to logs\ (read only)
      $n = 2
      if ($w.Count -gt 2 -or ($w.Count -eq 2 -and (-not [int]::TryParse($w[1], [ref]$n) -or $n -lt 1 -or $n -gt 4))) { Write-Status "refused: $Step"; return 'fail' }
      $f = @(Get-ChildItem 'C:\Windows\Minidump\*.dmp' -ErrorAction SilentlyContinue | Sort-Object LastWriteTime -Descending | Select-Object -First $n)
      $f += @(Get-ChildItem 'C:\Windows\LiveKernelReports' -Filter '*.dmp' -Recurse -ErrorAction SilentlyContinue | Sort-Object LastWriteTime -Descending | Select-Object -First $n)
      foreach ($x in $f) {
        Write-Status ('minidumps: {0} {1:yyyy-MM-dd HH:mm:ss} {2} KB' -f $x.FullName, $x.LastWriteTime, [int]($x.Length / 1KB))
        if ($x.Length -lt 64MB) { Copy-Item -LiteralPath $x.FullName -Destination (Join-Path (Join-Path $Share 'logs') ('dump-' + $x.Name)) -Force }
      }
      if ($f.Count -eq 0) { Write-Status 'minidumps: none' }
      $m = Get-Item 'C:\Windows\MEMORY.DMP' -ErrorAction SilentlyContinue
      if ($m) { Write-Status ('minidumps: MEMORY.DMP {0:yyyy-MM-dd HH:mm:ss} {1} MB (not copied)' -f $m.LastWriteTime, [int]($m.Length / 1MB)) }
      return 'ok'
    }
    'crashinfo' {
      # 1.5.7: after a blue screen: stop code, storage errors, SD card / page file state (read only).
      $o = @(); $since = (Get-Date).AddHours(-24)
      $o += ('boot {0}' -f (Get-CimInstance Win32_OperatingSystem).LastBootUpTime)
      $o += '--- stop codes (Kernel-Power 41, BugCheck 1001), last 24 h'
      foreach ($e in @(Get-WinEvent -FilterHashtable @{ LogName = 'System'; Id = 41, 1001, 6008; StartTime = $since } -ErrorAction SilentlyContinue)) {
        $o += ('{0:MM-dd HH:mm:ss} {1} {2} {3}' -f $e.TimeCreated, $e.ProviderName, $e.Id, (($e.Properties | Select-Object -First 6 | ForEach-Object { if ($_.Value -is [ValueType] -and $_.Value -isnot [datetime]) { '0x{0:X}' -f $_.Value } else { [string]$_.Value } }) -join ', '))
      }
      $o += '--- errors and warnings in the System log, last 24 h, by source'
      $ev = @(Get-WinEvent -FilterHashtable @{ LogName = 'System'; Level = 1, 2, 3; StartTime = $since } -ErrorAction SilentlyContinue)
      $o += @($ev | Group-Object ProviderName, Id | Sort-Object Count -Descending | ForEach-Object { '{0,5} {1}' -f $_.Count, $_.Name })
      $o += '--- storage events, last 7 days (newest 60)'
      $o += @(Get-WinEvent -FilterHashtable @{ LogName = 'System'; StartTime = (Get-Date).AddDays(-7) } -ErrorAction SilentlyContinue |
              Where-Object { $_.ProviderName -match '^(disk|sdbus|sdstor|sffdisk|Ntfs|Microsoft-Windows-Ntfs|volmgr|volsnap|partmgr|storahci|stornvme|storport|Microsoft-Windows-StorPort|Microsoft-Windows-MemoryDiagnostics.*|Microsoft-Windows-WHEA-Logger)$' -and $_.Level -in 1, 2, 3 } |
              Select-Object -First 60 | ForEach-Object { $m = ([string]$_.Message -replace '\s+', ' '); '{0:MM-dd HH:mm:ss} {1} {2} L{3} {4} | {5}' -f $_.TimeCreated, $_.ProviderName, $_.Id, $_.Level, $m.Substring(0, [Math]::Min(160, $m.Length)), (($_.Properties | Select-Object -First 5 | ForEach-Object { [string]$_.Value }) -join ', ') })
      $o += '--- disks, volumes, page file, memory'
      try { $o += @(Get-PhysicalDisk | ForEach-Object { '{0} | {1} | {2} | {3} | {4:N1} GB' -f $_.FriendlyName, $_.BusType, $_.HealthStatus, $_.OperationalStatus, ($_.Size / 1GB) }) } catch { $o += $_.Exception.Message }
      $o += @(Get-CimInstance Win32_LogicalDisk | ForEach-Object { '{0} type {1} {2} free {3:N1} of {4:N1} GB' -f $_.DeviceID, $_.DriveType, $_.FileSystem, ($_.FreeSpace / 1GB), ($_.Size / 1GB) })
      $o += @(Get-CimInstance Win32_PageFileUsage | ForEach-Object { '{0} allocated {1} MB, used {2} MB, peak {3} MB' -f $_.Name, $_.AllocatedBaseSize, $_.CurrentUsage, $_.PeakUsage })
      try { $mm = Get-MMAgent; $o += ('MemoryCompression {0}, PageCombining {1}' -f $mm.MemoryCompression, $mm.PageCombining) } catch { $o += $_.Exception.Message }
      $o += ([string](& fsutil.exe dirty query C: 2>&1) -replace '[^\x20-\x7E]', '?')
      $cc = Get-ItemProperty 'HKLM:\SYSTEM\CurrentControlSet\Control\CrashControl' -ErrorAction SilentlyContinue
      $o += ('CrashDumpEnabled {0}, AutoReboot {1}' -f $cc.CrashDumpEnabled, $cc.AutoReboot)
      $d = @(Get-ChildItem 'C:\Windows\Minidump\*.dmp', 'C:\Windows\MEMORY.DMP' -ErrorAction SilentlyContinue | Sort-Object LastWriteTime -Descending | Select-Object -First 4)
      foreach ($x in $d) { $o += ('{0} {1:yyyy-MM-dd HH:mm:ss} {2} bytes' -f $x.FullName, $x.LastWriteTime, $x.Length) }
      Set-Content -Path (Join-Path $Ctl 'crashinfo.txt') -Value $o -Encoding UTF8
      Write-Status 'crashinfo: ctl\crashinfo.txt'
      return 'ok'
    }
    'sdcheck' {
      # 1.5.8: READ ONLY check of the Windows disk: which switch drivers run, chkdsk without
      # repair, then the whole disk is read once (every 8th block twice, compared).
      $o = @('sdcheck ' + (Get-Date -Format 'yyyy-MM-dd HH:mm:ss'))
      $o += @(Get-CimInstance Win32_SystemDriver | Where-Object { $_.Name -match '^(switch|sd)' } | ForEach-Object { '{0} {1} {2}' -f $_.Name, $_.State, $_.PathName })
      $o += '--- chkdsk C: (no repair)'
      $ck = @(& chkdsk.exe C: 2>&1 | ForEach-Object { ([string]$_).Trim() } | Where-Object { $_ -and $_ -notmatch '%|\d+ .*\.\.\.' })
      $o += ('exit {0}' -f $LASTEXITCODE)      # 0 = no errors found, 3 = could not check / errors
      $o += @($ck | Select-Object -Last 40)
      Write-Status ('sdcheck: chkdsk exit {0}; reading the whole disk now' -f $LASTEXITCODE)
      $dn = (Get-Partition -DriveLetter C).DiskNumber
      $size = [int64](Get-Disk -Number $dn).Size
      $o += @([SwoaWatch.DiskRead]::Run(('\\.\PhysicalDrive{0}' -f $dn), $size, 1800))
      Set-Content -Path (Join-Path $Ctl 'sdcheck.txt') -Value $o -Encoding UTF8
      Write-Status ('sdcheck: ' + $o[-1])
      return 'ok'
    }
    'watchinfo' {
      # 1.5.2: why does the watcher started at sign-in not answer? Send the local log, the task
      # state, and the start-up events of this and the previous boots to <share>\ctl.
      $o = @()
      $t = Get-ScheduledTask -TaskName 'SwitchWOA-Watch' -ErrorAction SilentlyContinue
      $ti = Get-ScheduledTaskInfo -TaskName 'SwitchWOA-Watch' -ErrorAction SilentlyContinue
      $o += ('task state {0}; last run {1}; last result 0x{2:X}; next {3}' -f $t.State, $ti.LastRunTime, [uint32]$ti.LastTaskResult, $ti.NextRunTime)
      $o += ('task user {0} logon {1} run level {2}' -f $t.Principal.UserId, $t.Principal.LogonType, $t.Principal.RunLevel)
      $o += ('boot {0}' -f (Get-CimInstance Win32_OperatingSystem).LastBootUpTime)
      $o += '--- powershell processes'
      $o += @(Get-CimInstance Win32_Process -Filter "Name = 'powershell.exe'" | ForEach-Object { '{0} {1} {2}' -f $_.ProcessId, $_.CreationDate, $_.CommandLine })
      $o += '--- net use'
      $o += @(net use 2>&1 | ForEach-Object { [string]$_ })
      $o += '--- cmdkey'
      $o += @(cmdkey /list 2>&1 | ForEach-Object { [string]$_ } | Where-Object { $_ -match 'Target|User|192|DESKTOP' })
      $o += '--- task scheduler events (last 3 days)'
      try { $o += @(Get-WinEvent -FilterHashtable @{ LogName = 'Microsoft-Windows-TaskScheduler/Operational'; StartTime = (Get-Date).AddDays(-3) } -ErrorAction Stop |
              Where-Object { $_.Message -match 'SwitchWOA' } | Select-Object -First 60 | ForEach-Object { '{0} {1} {2}' -f $_.TimeCreated, $_.Id, ($_.Message -replace '\s+', ' ').Substring(0, [Math]::Min(200, ($_.Message -replace '\s+', ' ').Length)) }) } catch { $o += ('  ' + $_.Exception.Message) }
      $o += '--- SMB client connectivity events (last 3 days)'
      try { $o += @(Get-WinEvent -FilterHashtable @{ LogName = 'Microsoft-Windows-SmbClient/Connectivity'; StartTime = (Get-Date).AddDays(-3) } -MaxEvents 60 -ErrorAction Stop |
              ForEach-Object { '{0} {1} {2}' -f $_.TimeCreated, $_.Id, ($_.Message -replace '\s+', ' ').Substring(0, [Math]::Min(200, ($_.Message -replace '\s+', ' ').Length)) }) } catch { $o += ('  ' + $_.Exception.Message) }
      $o += '--- WLAN connect events (last 3 days)'
      try { $o += @(Get-WinEvent -FilterHashtable @{ LogName = 'Microsoft-Windows-WLAN-AutoConfig/Operational'; StartTime = (Get-Date).AddDays(-3); Id = 8000, 8001, 8002, 8003, 11001, 11004 } -MaxEvents 60 -ErrorAction Stop |
              ForEach-Object { '{0} {1}' -f $_.TimeCreated, $_.Id }) } catch { $o += ('  ' + $_.Exception.Message) }
      Set-Content -Path (Join-Path $Ctl 'watchinfo.txt') -Value $o -Encoding ascii
      Copy-Item $LocalLog (Join-Path $Ctl 'watch-local.log') -Force -ErrorAction SilentlyContinue
      Write-Status 'watchinfo: ctl\watchinfo.txt + ctl\watch-local.log'
      return 'ok'
    }
    'shot' {
      # 1.9.4: shot <name> [nocolour] - two desktop screenshots + a colour picture sent to the panel
      if ($w.Count -lt 2 -or $w[1] -notmatch '^[a-z0-9]+$') { Write-Status "refused: $Step"; return 'fail' }
      $tmp = Join-Path $env:TEMP ('shot-' + $w[1])
      $al = '-NoProfile -ExecutionPolicy Bypass -File "{0}" -Out "{1}"' -f (Join-Path (Join-Path $Share 'watch') 'Shot.ps1'), $tmp
      if ($w.Count -gt 2 -and $w[2] -eq 'nocolour') { $al += ' -NoColour' }
      $p = Start-Process powershell.exe -ArgumentList $al -WindowStyle Hidden -PassThru
      if (-not $p.WaitForExit(90000)) { Write-Status 'shot: no end after 90 s, stopped'; try { $p.Kill() } catch { } }
      foreach ($f in @(Get-ChildItem ($tmp + '*') -ErrorAction SilentlyContinue)) { Copy-Item $f.FullName (Join-Path (Join-Path $Share 'logs') $f.Name) -Force }
      if (Test-Path ($tmp + '.txt')) { Write-Status ('shot: ' + ((Get-Content ($tmp + '.txt') | Select-Object -Last 4) -join ' / ')) } else { Write-Status 'shot: no output' }
      return 'ok'
    }
    'clone-probe' {
      # 1.9.18: clone-probe <name>: which explicit Duplicate configurations Windows accepts (validate only)
      if ($w.Count -ne 2 -or $w[1] -notmatch '^[A-Za-z0-9_.-]{1,32}$') { Write-Status "refused: $Step"; return 'fail' }
      $tmp = Join-Path $env:TEMP 'cloneprobe.txt'; Remove-Item $tmp -Force -ErrorAction SilentlyContinue
      $p = Start-Process powershell.exe -ArgumentList ('-NoProfile -ExecutionPolicy Bypass -File "{0}" -Out "{1}"' -f (Join-Path (Join-Path $Share 'watch') 'CloneProbe.ps1'), $tmp) -WindowStyle Hidden -PassThru
      if (-not $p.WaitForExit(60000)) { Write-Status 'clone-probe: no end after 60 s'; try { $p.Kill() } catch { } }
      if (Test-Path $tmp) { Copy-Item $tmp (Join-Path (Join-Path $Share 'logs') ('cloneprobe-' + $w[1] + '.txt')) -Force; Write-Status ('clone-probe: ' + (Get-Content $tmp -Tail 1)) } else { Write-Status 'clone-probe: no output' }
      return 'ok'
    }
    'topology' {
      # 1.9.5: topology internal|clone|extend|external - same as Win+P
      if ($w.Count -ne 2 -or $w[1] -notmatch '^(internal|clone|extend|external)$') { Write-Status "refused: $Step"; return 'fail' }
      $tmp = Join-Path $env:TEMP 'topo.txt'; Remove-Item $tmp -Force -ErrorAction SilentlyContinue
      $p = Start-Process powershell.exe -ArgumentList ('-NoProfile -ExecutionPolicy Bypass -File "{0}" -Mode {1} -Out "{2}"' -f (Join-Path (Join-Path $Share 'watch') 'Topo.ps1'), $w[1], $tmp) -WindowStyle Hidden -PassThru
      if (-not $p.WaitForExit(60000)) { Write-Status 'topology: no end after 60 s'; try { $p.Kill() } catch { } }
      if (Test-Path $tmp) { Write-Status ('topology: ' + (Get-Content $tmp -TotalCount 1)) } else { Write-Status 'topology: no output' }
      return 'ok'
    }
    'events' {
      # 1.9.6: events <name> [hours] - start, stop, driver and service events (read only)
      $h = 1
      if ($w.Count -lt 2 -or $w.Count -gt 3 -or $w[1] -notmatch '^[A-Za-z0-9_-]{1,30}$') { Write-Status "refused: $Step"; return 'fail' }
      if ($w.Count -eq 3 -and (-not [int]::TryParse($w[2], [ref]$h) -or $h -lt 1 -or $h -gt 48)) { Write-Status "refused: $Step"; return 'fail' }
      $ev = @(Get-WinEvent -FilterHashtable @{ LogName = 'System'; StartTime = (Get-Date).AddHours(-$h) } -ErrorAction SilentlyContinue | Where-Object { $_.ProviderName -notmatch 'LsaSrv|DistributedCOM' } | Sort-Object TimeCreated)
      $out = @($ev | ForEach-Object { '{0:HH:mm:ss.fff} {1} {2} L{3} {4}' -f $_.TimeCreated, $_.ProviderName, $_.Id, $_.Level, ((@($_.Properties | ForEach-Object { $_.Value }) -join ', ') -replace '\s+', ' ') } | ForEach-Object { if ($_.Length -gt 400) { $_.Substring(0, 400) } else { $_ } })
      $f = 'events-' + $w[1] + '.txt'
      Set-Content -Path (Join-Path (Join-Path $Share 'logs') $f) -Value $out -Encoding UTF8
      Write-Status ('events: logs\' + $f + ' (' + $out.Count + ' events)')
      return 'ok'
    }
    'wiggle' {
      # 1.9.7: wiggle primary|second <seconds> [dump] - moves a window, for frame counting
      $n = 0
      if ($w.Count -lt 3 -or $w.Count -gt 4 -or $w[1] -notmatch '^(primary|second)$' -or -not [int]::TryParse($w[2], [ref]$n) -or $n -lt 4 -or $n -gt 40 -or ($w.Count -eq 4 -and $w[3] -ne 'dump')) { Write-Status "refused: $Step"; return 'fail' }
      $tmp = Join-Path $env:TEMP 'wiggle.txt'; Remove-Item $tmp -Force -ErrorAction SilentlyContinue
      $p = Start-Process powershell.exe -ArgumentList ('-NoProfile -ExecutionPolicy Bypass -File "{0}" -Screen {1} -Seconds {2} -Dump {3} -Out "{4}"' -f (Join-Path (Join-Path $Share 'watch') 'Wiggle.ps1'), $w[1], $n, [int]($w.Count -eq 4), $tmp) -WindowStyle Hidden -PassThru
      if (-not $p.WaitForExit(($n + 60) * 1000)) { Write-Status 'wiggle: no end'; try { $p.Kill() } catch { } }
      if (Test-Path $tmp) { Write-Status ('wiggle: ' + (Get-Content $tmp -TotalCount 1)) } else { Write-Status 'wiggle: no output' }
      return 'ok'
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
    Set-Where ("job {0} step {1}" -f $Id, $step)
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
      # 1.6.0: 'reboot' right after a step that needs a restart: restart now
      if ($left.Count -gt 0 -and $left[0].Trim() -eq 'reboot' -and $step.Trim() -ne 'reboot') {
        $left.RemoveAt(0)
        & shutdown.exe /r /t 15 /c 'SwitchWOA test watcher: restart for the test job' | Out-Null
        Write-Status 'reboot: Windows restarts in 15 s'
      }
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

Set-Where 'starting'
# 1.5.6: move the misplaced beat files (name = a number, one line '<date> pid <n> <text>') away.
try {
  $stray = Join-Path $Home0 'stray-beats'
  $moved = 0; $dirs = @((Get-Location).ProviderPath, (Join-Path $env:SystemRoot 'System32')) | Select-Object -Unique
  foreach ($d in $dirs) {
    foreach ($f in @(Get-ChildItem -LiteralPath $d -File -ErrorAction SilentlyContinue | Where-Object { $_.Name -match '^\d+$' -and $_.Length -lt 300 })) {
      if ((Get-Content -LiteralPath $f.FullName -TotalCount 1) -match '^\d{4}-\d\d-\d\d \d\d:\d\d:\d\d pid \d+ (idle|job|starting)') {
        New-Item -ItemType Directory -Force $stray | Out-Null
        Move-Item -LiteralPath $f.FullName -Destination (Join-Path $stray $f.Name) -Force; $moved++
      }
    }
  }
  if ($moved) { Write-Local ("moved $moved misplaced beat files to $stray") }
} catch { Write-Local ('stray beat files: ' + $_.Exception.Message) }
# 1.6.1: wait (up to 2 minutes) until Windows has a network, then connect the share
$t0 = Get-Date
while (-not [System.Net.NetworkInformation.NetworkInterface]::GetIsNetworkAvailable() -and ((Get-Date) - $t0).TotalSeconds -lt 120) { Set-Where 'starting: waiting for the network'; Start-Sleep -Seconds 3 }
Write-Local ('network available after {0:N0} s: {1}' -f ((Get-Date) - $t0).TotalSeconds, [System.Net.NetworkInformation.NetworkInterface]::GetIsNetworkAvailable())
Set-Where 'starting: connecting the share'
# 1.6.3: right after sign-in the first net use by name hangs (seen 12/17 21:51); the watcher then
# blocked on the share for minutes. Try again until it works (up to 6 minutes) before anything else.
$t0 = Get-Date; $n = 0
while ($true) {
  $n++; $script:LastConnect = [datetime]::MinValue
  if (Connect-Share) { Write-Local ('share connected on try {0} after {1:N0} s' -f $n, ((Get-Date) - $t0).TotalSeconds); break }
  # 1.6.8: a watcher that cannot reach the share keeps failing (12/17 22:30-22:36); a NEW watcher
  # process started a few minutes later always could (12/17 20:41-21:26, started by the watchdog).
  # So after 2 minutes this one exits; WatchDog.ps1 (every 2 minutes) starts a fresh one, which
  # continues the pending job.
  # 1.6.9: after a restart net use fails with 1223 (it wants a user name: the saved credentials are
  # not used yet), while a watcher started by WatchSetup (after Explorer opened the share) connects
  # at once. Ask the signed-in user's normal (not elevated) session to open the share too
  # (task SwitchWOA-Warm, made by WatchSetup), then try again; what it saw goes to watch.log.
  if (Get-ScheduledTask -TaskName 'SwitchWOA-Warm' -ErrorAction SilentlyContinue) {
    $wf = 'C:\Users\Public\swoa-warm.txt'
    Remove-Item $wf -Force -ErrorAction SilentlyContinue
    try { Start-ScheduledTask -TaskName 'SwitchWOA-Warm' -ErrorAction Stop } catch { Write-Local ('warm task: ' + $_.Exception.Message) }
    for ($w = 0; $w -lt 25 -and -not (Select-String -Path $wf -Pattern 'warm end' -Quiet -ErrorAction SilentlyContinue); $w++) { Start-Sleep -Seconds 1 }
    $wt = (@(Get-Content $wf -ErrorAction SilentlyContinue) | Where-Object { $_.Trim() }) -join ' | '
    Write-Local ('warm (normal session): ' + (($wt -replace '[^\x20-\x7E]', '?') -replace '\?{3,}', '?..'))
  }
  if (((Get-Date) - $t0).TotalSeconds -gt 480) {
    Write-Local 'share not connected after 8 minutes; exiting so that the watchdog starts a fresh watcher'
    try { $mutex.ReleaseMutex() } catch { }
    exit 3
  }
  Set-Where ('starting: share try {0} failed' -f $n); Start-Sleep -Seconds 10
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
  Set-Where 'idle: looking for job.txt on the share'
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
  Set-Where 'idle: sleeping'
  Start-Sleep -Seconds 5
}
