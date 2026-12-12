<#
.SYNOPSIS
  switchcpu 1.0.0.6 automatic CPU clock (load-based governor) test kit
  (Administrator). Also installs switchfan 1.0.0.5 (TMP451 wake fix, which
  the 80 C thermal guard needs, and a smooth fan curve).

  -Mode Install : pnputil /add-driver switchfan.inf + switchcpu.inf /install, then report
  -Mode Status  : clock, load, temperature, automatic mode, driver trace
  -Mode Test    : automatic mode (cap profile 3) idle / 1-core / 4-core load, PASS or FAIL
  -Mode Hot     : automatic mode (cap profile 6) with 4 busy cores until the
                  80 C guard holds the clock (max 10 min), then 2 min cool-down
  -Mode Watch   : clock, load, temperature every 0.5 s (Ctrl+C to stop)
  -Mode Fixed   : back to the fixed standard profile (automatic mode off)

  Log: C:\SwitchWOA-CpuDvfs.txt
#>
param([Parameter(Mandatory = $true)][ValidateSet('Install', 'Status', 'Test', 'Hot', 'Watch', 'Fixed')][string]$Mode)

$ErrorActionPreference = 'Continue'
# Windows PowerShell may run as x86: reach System32 via Sysnative.
$Sys = Join-Path $env:windir 'Sysnative'
if (-not (Test-Path (Join-Path $Sys 'pnputil.exe'))) { $Sys = Join-Path $env:windir 'System32' }
$Pnputil = Join-Path $Sys 'pnputil.exe'
$Here = Split-Path -Parent $MyInvocation.MyCommand.Path
# In the release the drivers sit one folder up (kits\Switch-CpuClock); in a test kit next to this file.
$DrvDir = if (Test-Path (Join-Path $Here 'switchcpu.inf')) { $Here } else { Split-Path -Parent $Here }
$Log = 'C:\SwitchWOA-CpuDvfs.txt'
$Key = 'HKLM:\SYSTEM\CurrentControlSet\Services\switchcpu\Parameters'
$FanKey = 'HKLM:\SYSTEM\CurrentControlSet\Services\switchfan\Parameters'
function Log([string]$s) { Write-Host $s; Add-Content -Path $Log -Value $s -Encoding UTF8 }
$isAdmin = ([Security.Principal.WindowsPrincipal][Security.Principal.WindowsIdentity]::GetCurrent()).IsInRole([Security.Principal.WindowsBuiltInRole]::Administrator)
if (-not $isAdmin) { Write-Host 'Run this from an elevated (Administrator) prompt.'; exit 1 }

Add-Type -TypeDefinition @'
using System;
using System.Threading;
using System.Runtime.InteropServices;
using Microsoft.Win32.SafeHandles;

public static class SwDvfs {
    [DllImport("kernel32.dll", SetLastError = true, CharSet = CharSet.Unicode)]
    static extern SafeFileHandle CreateFile(string name, uint access, uint share, IntPtr sa, uint disposition, uint flags, IntPtr template);
    [DllImport("kernel32.dll", SetLastError = true)]
    static extern bool DeviceIoControl(SafeFileHandle h, uint code, byte[] inBuf, int inLen, byte[] outBuf, int outLen, out int returned, IntPtr ov);

    public const uint GET_STATUS = 0x00226000, SET_PROFILE = 0x0022A008, SET_AUTO = 0x0022A00C;

    static byte[] Call(uint code, byte[] input, int outLen) {
        using (SafeFileHandle h = CreateFile(@"\\.\SwitchCpu", 0xC0000000, 3, IntPtr.Zero, 3, 0, IntPtr.Zero)) {
            if (h.IsInvalid) throw new System.ComponentModel.Win32Exception(Marshal.GetLastWin32Error(), "open \\\\.\\SwitchCpu");
            byte[] output = new byte[outLen];
            int returned;
            if (!DeviceIoControl(h, code, input, input == null ? 0 : input.Length, output, outLen, out returned, IntPtr.Zero))
                throw new System.ComponentModel.Win32Exception(Marshal.GetLastWin32Error(), string.Format("IOCTL 0x{0:X8}", code));
            return output;
        }
    }
    // SWCPU_STATUS v2: 16 ULONG/LONG fields.
    // 0 Version 1 Khz 2 Mv 3 Active 4 Requested 5 Throttled 6 SoC 7 Board 8 TempValid
    // 9 Count 10 Switches 11 LastError 12 Auto 13 AutoMax 14 LoadMax 15 LoadAvg
    public static int[] Status() {
        byte[] b = Call(GET_STATUS, null, 64);
        int[] v = new int[16];
        for (int i = 0; i < 16; i++) v[i] = BitConverter.ToInt32(b, i * 4);
        return v;
    }
    public static void Set(int profile) { Call(SET_PROFILE, BitConverter.GetBytes(profile), 0); }
    public static void Auto(int max) {
        byte[] b = new byte[8];
        BitConverter.GetBytes(1).CopyTo(b, 0);
        BitConverter.GetBytes(max).CopyTo(b, 4);
        Call(SET_AUTO, b, 0);
    }

    static volatile bool stop;
    static Thread[] threads = new Thread[0];
    public static void StartLoad(int count) {
        StopLoad();
        stop = false;
        threads = new Thread[count];
        for (int i = 0; i < count; i++) {
            threads[i] = new Thread(Spin);
            threads[i].IsBackground = true;
            threads[i].Start();
        }
    }
    public static void StopLoad() {
        stop = true;
        foreach (Thread t in threads) t.Join();
        threads = new Thread[0];
    }
    static void Spin() {
        uint x = 12345;
        while (!stop) { for (int i = 0; i < 100000; i++) { x = x * 1103515245 + 12345; } }
        if (x == 1) Console.Write("");
    }
}
'@

function Fmt($s) {
  $t = if ($s[8] -ne 0) { "SoC $($s[6]) C" } else { 'temp ??' }
  $a = if ($s[12] -ne 0) { "auto<=$($s[13])" } else { "fixed $($s[4])" }
  return ("{0,7:N1} MHz {1,4} mV p{2} {3} load max {4,3}% avg {5,3}% {6} sw={7}{8}" -f ($s[1] / 1000), $s[2], $s[3], $a, $s[14], $s[15], $t, $s[10],
          $(if ($s[5] -ne 0) { ' THROTTLED' } else { '' }))
}

function Show-Status {
  $dev = @(Get-CimInstance Win32_PnPEntity -ErrorAction SilentlyContinue | Where-Object { $_.PNPDeviceID -like 'ACPI\SWOA0701*' -or $_.PNPDeviceID -like 'ACPI\SWOA0401*' })
  foreach ($d in $dev) {
    Log ("device: {0}  name='{1}' status={2} problem={3} service={4}" -f $d.PNPDeviceID, $d.Name, $d.Status, $d.ConfigManagerErrorCode, $d.Service)
  }
  foreach ($svc in 'switchcpu', 'switchfan') {
    $img = (Get-ItemProperty "HKLM:\SYSTEM\CurrentControlSet\Services\$svc" -ErrorAction SilentlyContinue).ImagePath
    $sys = Join-Path $Sys "drivers\$svc.sys"
    $ver = if (Test-Path $sys) { (Get-Item $sys).VersionInfo.FileVersion } else { '-' }
    $date = if (Test-Path $sys) { (Get-Item $sys).LastWriteTime.ToString('yyyy-MM-dd HH:mm') } else { '-' }
    Log ("{0}: {1} ({2})" -f $svc, $date, $img)
  }
  try {
    $s = [SwDvfs]::Status()
    Log ("status v{0}: {1}" -f $s[0], (Fmt $s))
    if ($s[0] -lt 2) { Log 'OLD DRIVER: status version 1, the automatic mode is not there. Run Install.cmd and restart.' }
  } catch { Log "status: $($_.Exception.Message)" }
  $p = Get-ItemProperty $Key -ErrorAction SilentlyContinue
  if ($p) {
    $vals = $p.PSObject.Properties | Where-Object { $_.Name -notmatch '^PS' } | ForEach-Object { '{0}=0x{1:X}' -f $_.Name, [uint32]$_.Value }
    Log ('switchcpu trace: ' + ($vals -join ' '))
  }
  $f = Get-ItemProperty $FanKey -ErrorAction SilentlyContinue
  if ($f) { Log ("switchfan: SoC {0} C board {1} C duty {2} runs {3} cfg 0x{4:X2} wakes {5}" -f $f.TempSoC, $f.TempBoard, $f.Duty, $f.Runs, [uint32]$f.SensorConfig, $f.SensorWakes) }
}

# Sample for $Seconds every 100 ms; returns the samples (status arrays) and logs every 0.5 s.
function Sample([double]$Seconds, [string]$Label) {
  $list = New-Object System.Collections.ArrayList
  $sw = [Diagnostics.Stopwatch]::StartNew()
  $n = 0
  while ($sw.Elapsed.TotalSeconds -lt $Seconds) {
    try { $s = [SwDvfs]::Status(); [void]$list.Add(@([int]$sw.ElapsedMilliseconds) + $s) } catch { }
    if (($n % 5) -eq 0 -and $list.Count -gt 0) { Log ("  {0} {1,5:N1}s {2}" -f $Label, $sw.Elapsed.TotalSeconds, (Fmt ($list[$list.Count - 1] | Select-Object -Skip 1))) }
    $n++
    Start-Sleep -Milliseconds 100
  }
  return ,$list
}

# First time (ms) at which the clock reached $Khz or more ($Up) / at most $Khz (-not $Up); -1 if never.
function FirstAt($list, [int]$Khz, [bool]$Up) {
  foreach ($e in $list) { if (($Up -and $e[2] -ge $Khz) -or (-not $Up -and $e[2] -le $Khz)) { return $e[0] } }
  return -1
}

$Results = New-Object System.Collections.ArrayList
function Check([string]$Name, [bool]$Ok, [string]$Detail) {
  $r = if ($Ok) { 'PASS' } else { 'FAIL' }
  [void]$Results.Add("$r  $Name  ($Detail)")
  Log "  -> $r  $Name  ($Detail)"
}

switch ($Mode) {
  'Install' {
    Log ''
    Log "=== CpuDvfs Install  $(Get-Date -Format 'yyyy-MM-dd HH:mm:ss')"
    foreach ($inf in 'switchfan.inf', 'switchcpu.inf') {
      $path = Join-Path $DrvDir $inf
      if (-not (Test-Path $path)) { Log "$inf not here: skipped (install it from its own kit)"; continue }
      Log "pnputil /add-driver $inf /install"
      (& $Pnputil /add-driver $path /install 2>&1) | ForEach-Object { Log "  $_" }
      Log "  exit=$LASTEXITCODE"
    }
    Start-Sleep -Seconds 5
    Show-Status
    Log 'If status still says version 1 (or "reboot" was printed above), restart Windows, then run Test.cmd.'
  }
  'Status' { Log ''; Log "=== CpuDvfs Status  $(Get-Date -Format 'yyyy-MM-dd HH:mm:ss')"; Show-Status }
  'Fixed' {
    Log ''
    Log "=== CpuDvfs Fixed  $(Get-Date -Format 'yyyy-MM-dd HH:mm:ss')"
    try { [SwDvfs]::Set(1); Log 'fixed standard profile (1017.6 MHz): OK' } catch { Log "set: $($_.Exception.Message)" }
    Show-Status
  }
  'Watch' {
    Write-Host '(Ctrl+C to stop)'
    while ($true) {
      try { Write-Host ("{0}  {1}" -f (Get-Date -Format 'HH:mm:ss.f'), (Fmt ([SwDvfs]::Status()))) } catch { Write-Host $_.Exception.Message }
      Start-Sleep -Milliseconds 500
    }
  }
  'Test' {
    Log ''
    Log "=== CpuDvfs Test  $(Get-Date -Format 'yyyy-MM-dd HH:mm:ss')"
    Show-Status
    try { [SwDvfs]::Auto(3) } catch { Log "auto: $($_.Exception.Message)"; break }
    $s = [SwDvfs]::Status()
    Check 'automatic mode on, cap profile 3' ($s[12] -eq 1 -and $s[13] -eq 3) ("auto={0} max={1}" -f $s[12], $s[13])
    $sw0 = $s[10]

    Log '--- 1. idle 12 s (do not touch the Switch; read once a second so the test itself stays quiet)'
    Start-Sleep -Seconds 2
    $swA = ([SwDvfs]::Status())[10]
    $low = 0; $all = 0
    for ($i = 0; $i -lt 10; $i++) {
      Start-Sleep -Seconds 1
      $s = [SwDvfs]::Status()
      $all++; if ($s[1] -le 614400) { $low++ }
      Log ("  idle {0,2}s {1}" -f ($i + 3), (Fmt $s))
    }
    $n = $s[10] - $swA
    Check 'idle stays at 614.4 MHz most of the time' ($low * 100 / $all -ge 70) ("{0}/{1} one-second samples at 614.4 MHz" -f $low, $all)
    Check 'idle: at most 2 clock changes a second' ($n -le 20) ("{0} changes in 10 s" -f $n)

    Log '--- 2. one busy thread 5 s'
    [SwDvfs]::StartLoad(1)
    $l = Sample 5 '1core'
    [SwDvfs]::StopLoad()
    $t = FirstAt $l 1420800 $true
    $top = @($l | Where-Object { $_[0] -ge 1000 -and $_[2] -ge 1420800 }).Count
    $late = @($l | Where-Object { $_[0] -ge 1000 }).Count
    Check 'one busy core raises the clock to the cap (1420.8 MHz)' ($t -ge 0 -and $t -le 1000) ("first at cap after {0} ms" -f $t)
    Check 'stays at the cap under load' ($late -gt 0 -and $top * 100 / $late -ge 80) ("{0}/{1} samples after 1 s at cap" -f $top, $late)
    $s = [SwDvfs]::Status()
    Check 'never above the cap' (@($l | Where-Object { $_[2] -gt 1420800 }).Count -eq 0) 'max sampled clock'

    Log '--- 3. load stopped: back down'
    $l = Sample 5 'after'
    $t = FirstAt $l 614400 $false
    Check 'back to 614.4 MHz after the load (within 4 s)' ($t -ge 0 -and $t -le 4000) ("614.4 MHz after {0} ms" -f $t)

    Log '--- 4. four busy threads 5 s'
    [SwDvfs]::StartLoad(4)
    $l = Sample 5 '4core'
    [SwDvfs]::StopLoad()
    $t = FirstAt $l 1420800 $true
    Check 'four busy cores raise the clock to the cap' ($t -ge 0 -and $t -le 1000) ("first at cap after {0} ms" -f $t)

    Log '--- 5. light, bursty load 10 s (50 ms busy every 400 ms): thrash check'
    $s = [SwDvfs]::Status(); $swA = $s[10]
    $sw = [Diagnostics.Stopwatch]::StartNew()
    while ($sw.Elapsed.TotalSeconds -lt 10) {
      [SwDvfs]::StartLoad(1); Start-Sleep -Milliseconds 50; [SwDvfs]::StopLoad(); Start-Sleep -Milliseconds 350
    }
    $s = [SwDvfs]::Status()
    $n = $s[10] - $swA
    Check 'clock changes during 10 s of bursts stay at or below 20' ($n -le 20) ("{0} changes" -f $n)
    Check 'light bursts do not keep the clock at the cap' ($s[1] -le 1017600) ("{0:N1} MHz at the end" -f ($s[1] / 1000))
    Log ("  now: {0}" -f (Fmt $s))

    Log '--- 6. cap change and fixed profile end the automatic mode'
    try { [SwDvfs]::Auto(1) } catch { Log "auto(1): $($_.Exception.Message)" }
    [SwDvfs]::StartLoad(4)
    $l = Sample 2 'cap1'
    [SwDvfs]::StopLoad()
    Check 'cap profile 1: never above 1017.6 MHz' (@($l | Where-Object { $_[2] -gt 1017600 }).Count -eq 0) 'max sampled clock'
    try { [SwDvfs]::Set(1) } catch { Log "set: $($_.Exception.Message)" }
    $s = [SwDvfs]::Status()
    Check 'fixed profile turns the automatic mode off' ($s[12] -eq 0 -and $s[1] -eq 1017600) (Fmt $s)
    Check 'no failed clock change' ($s[11] -eq 0) ("lastError=0x{0:X8}" -f $s[11])
    Log ("  clock changes in the whole test: {0}" -f ($s[10] - $sw0))

    Log '--- summary'
    foreach ($r in $Results) { Log "  $r" }
    Log '(Fixed standard profile now. Choose "Automatic" in the control center to keep it on.)'
  }
  'Hot' {
    Log ''
    Log "=== CpuDvfs Hot  $(Get-Date -Format 'yyyy-MM-dd HH:mm:ss')"
    Show-Status
    try { [SwDvfs]::Auto(6) } catch { Log "auto: $($_.Exception.Message)"; break }
    [SwDvfs]::StartLoad(4)
    $sw = [Diagnostics.Stopwatch]::StartNew()
    $seen = $false; $maxT = 0; $over = 0
    try {
      while ($sw.Elapsed.TotalMinutes -lt 10) {
        $s = [SwDvfs]::Status()
        if ($s[8] -ne 0 -and $s[6] -gt $maxT) { $maxT = $s[6] }
        if ($s[5] -ne 0 -and $s[1] -gt 1017600) { $over++ }
        $f = Get-ItemProperty $FanKey -ErrorAction SilentlyContinue
        $fan = if ($f) { "fan {0,3}%" -f [int]($f.Duty * 100 / 236) } else { 'fan ?' }
        Log ("  {0,5:N0}s {1} {2}" -f $sw.Elapsed.TotalSeconds, (Fmt $s), $fan)
        if ($s[5] -ne 0 -and -not $seen) { $seen = $true; Log '  guard engaged: 30 s more under load' ; $until = $sw.Elapsed.TotalSeconds + 30 }
        if ($seen -and $sw.Elapsed.TotalSeconds -ge $until) { break }
        Start-Sleep -Seconds 2
      }
    } finally { [SwDvfs]::StopLoad() }
    Check 'temperature moves (TMP451 awake)' ($maxT -ge 50) ("max SoC {0} C" -f $maxT)
    if ($seen) {
      Check 'while guarded, never above 1017.6 MHz' ($over -eq 0) ("{0} samples above" -f $over)
      Log '--- cool-down 2 min (idle)'
      $sw = [Diagnostics.Stopwatch]::StartNew()
      while ($sw.Elapsed.TotalMinutes -lt 2) {
        $f = Get-ItemProperty $FanKey -ErrorAction SilentlyContinue
        $fan = if ($f) { "fan {0,3}%" -f [int]($f.Duty * 100 / 236) } else { 'fan ?' }
        Log ("  {0,5:N0}s {1} {2}" -f $sw.Elapsed.TotalSeconds, (Fmt ([SwDvfs]::Status())), $fan); Start-Sleep -Seconds 5
      }
      $s = [SwDvfs]::Status()
      Log ("  released below 70 C: {0}" -f $(if ($s[5] -eq 0) { 'yes' } else { 'not yet' }))
    } else {
      Log '  The guard did not engage in 10 min (SoC stayed below 80 C): OK, the fan keeps up. Nothing more to check.'
    }
    try { [SwDvfs]::Set(1) } catch { }
    Log '--- summary'
    foreach ($r in $Results) { Log "  $r" }
  }
}
