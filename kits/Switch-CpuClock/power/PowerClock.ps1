<#
.SYNOPSIS
  switchcpu 1.0.0.7 power guard test kit (Administrator).
  -Mode Install : install the switchcpu next to this file, then report
  -Mode Watch   : clock, load, battery current and limit every 10 s (Ctrl+C to stop); changes nothing
  -Mode Test    : needs the Switch plugged into a WEAK source (USB port of a PC). Automatic mode up to
                  1766 MHz, 4 busy cores, 6 min: the cap must go down while the battery runs down.
                  The settings from before are put back at the end.
  -Mode Back    : back to switchcpu 1.0.0.6 (folder old)
  Log: PowerClock.txt next to this file (or C:\SwitchWOA-PowerClock.txt)
#>
param([Parameter(Mandatory = $true)][ValidateSet('Install', 'Watch', 'Test', 'Back')][string]$Mode)

$ErrorActionPreference = 'Continue'
$Sys = Join-Path $env:windir 'Sysnative'
if (-not (Test-Path (Join-Path $Sys 'pnputil.exe'))) { $Sys = Join-Path $env:windir 'System32' }
$Pnputil = Join-Path $Sys 'pnputil.exe'
$Here = Split-Path -Parent $MyInvocation.MyCommand.Path
# In the release the driver sits one folder up; in the test kit next to this file.
$DrvDir = if (Test-Path (Join-Path $Here 'switchcpu.inf')) { $Here } else { Split-Path -Parent $Here }
$Log = 'C:\SwitchWOA-PowerClock.txt'
$Key = 'HKLM:\SYSTEM\CurrentControlSet\Services\switchcpu\Parameters'
$BatKey = 'HKLM:\SYSTEM\CurrentControlSet\Services\switchbattery\Parameters'
function Log([string]$s) { Write-Host $s; Add-Content -Path $Log -Value $s -Encoding UTF8 }
$isAdmin = ([Security.Principal.WindowsPrincipal][Security.Principal.WindowsIdentity]::GetCurrent()).IsInRole([Security.Principal.WindowsBuiltInRole]::Administrator)
if (-not $isAdmin) { Write-Host 'Run this from an elevated (Administrator) prompt.'; exit 1 }

Add-Type -TypeDefinition @'
using System;
using System.Threading;
using System.Runtime.InteropServices;
using Microsoft.Win32.SafeHandles;
public static class SwPwr {
    [DllImport("kernel32.dll", SetLastError = true, CharSet = CharSet.Unicode)]
    static extern SafeFileHandle CreateFile(string name, uint access, uint share, IntPtr sa, uint disposition, uint flags, IntPtr template);
    [DllImport("kernel32.dll", SetLastError = true)]
    static extern bool DeviceIoControl(SafeFileHandle h, uint code, byte[] inBuf, int inLen, byte[] outBuf, int outLen, out int returned, IntPtr ov);
    static byte[] Call(uint code, byte[] input, int outLen) {
        using (SafeFileHandle h = CreateFile(@"\\.\SwitchCpu", 0xC0000000, 3, IntPtr.Zero, 3, 0, IntPtr.Zero)) {
            if (h.IsInvalid) throw new System.ComponentModel.Win32Exception(Marshal.GetLastWin32Error());
            byte[] output = new byte[outLen];
            int returned;
            if (!DeviceIoControl(h, code, input, input == null ? 0 : input.Length, output, outLen, out returned, IntPtr.Zero))
                throw new System.ComponentModel.Win32Exception(Marshal.GetLastWin32Error());
            return output;
        }
    }
    // 0 Version 1 Khz 2 Mv 3 Active 4 Requested 5 Throttled 6 SoC 7 Board 8 TempValid 9 Count 10 Switches
    // 11 LastError 12 Auto 13 AutoMax 14 LoadMax 15 LoadAvg 16 PowerLimit 17 PowerCap 18 BatteryMa
    public static int[] Status() {
        byte[] b = Call(0x00226000, null, 76);
        int[] v = new int[19];
        for (int i = 0; i < 19; i++) v[i] = BitConverter.ToInt32(b, i * 4);
        return v;
    }
    public static void Set(int profile) { Call(0x0022A008, BitConverter.GetBytes(profile), 0); }
    public static void Auto(int max) {
        byte[] b = new byte[8];
        BitConverter.GetBytes(1).CopyTo(b, 0);
        BitConverter.GetBytes(max).CopyTo(b, 4);
        Call(0x0022A00C, b, 0);
    }
    static volatile bool stop;
    static Thread[] threads = new Thread[0];
    public static void StartLoad(int count) {
        stop = false;
        threads = new Thread[count];
        for (int i = 0; i < count; i++) { threads[i] = new Thread(Spin); threads[i].IsBackground = true; threads[i].Start(); }
    }
    public static void StopLoad() { stop = true; foreach (Thread t in threads) t.Join(); threads = new Thread[0]; }
    static void Spin() { uint x = 1; while (!stop) { for (int i = 0; i < 100000; i++) { x = x * 1103515245 + 12345; } } if (x == 1) Console.Write(""); }
}
'@

function I32($v) { if ($null -eq $v) { return 0 }; return [BitConverter]::ToInt32([BitConverter]::GetBytes([int64]$v), 0) }
function Line($s) {
  $b = Get-ItemProperty $BatKey -ErrorAction SilentlyContinue
  $plug = if (((I32 $b.LastPowerState) -band 1) -ne 0) { 'plugged' } else { 'on battery' }
  $lim = @('no limit', 'LIMIT: charger too weak', 'LIMIT: battery nearly empty')[$s[16]]
  return ("{0} {1,7:N1} MHz load {2,3}% auto {3} max p{4} cap p{5} {6} | battery {7}% {8} mA {9} | SoC {10} C" -f (Get-Date -Format 'HH:mm:ss'),
          ($s[1] / 1000), $s[14], $s[12], $s[13], $s[17], $lim, $b.LastCapacity, (I32 $b.LastAvgCurrentMa), $plug, $s[6])
}
function Report {
  $f = Join-Path $Sys 'drivers\switchcpu.sys'
  $trace = Get-ItemProperty $Key -ErrorAction SilentlyContinue
  Log ("switchcpu.sys in system32\drivers {0} bytes; running DriverVersion {1}" -f (Get-Item $f -ErrorAction SilentlyContinue).Length, $trace.DriverVersion)
  try { $s = [SwPwr]::Status(); Log ("status version {0}" -f $s[0]); Log (Line $s) } catch { Log "status: $($_.Exception.Message)" }
}
function Installed {   # published names of switchcpu.inf in the driver store
  $dir = Join-Path $env:windir 'INF'
  Get-ChildItem $dir -Filter 'oem*.inf' | Where-Object { (Select-String -Path $_.FullName -Pattern '^\s*CatalogFile\s*=\s*switchcpu\.cat' -Quiet) }
}

Log ''
Log "=== PowerClock $Mode  $(Get-Date -Format 'yyyy-MM-dd HH:mm:ss')"
switch ($Mode) {
  'Install' {
    & $Pnputil /add-driver (Join-Path $DrvDir 'switchcpu.inf') /install | ForEach-Object { Log "  $_" }
    Log "pnputil exit $LASTEXITCODE (0 = done, 3010 = restart needed)"
    Start-Sleep -Seconds 3
    Report
    Log 'Now set "Automatic" again in the control center (the new driver starts with the standard clock).'
  }
  'Back' {
    foreach ($i in @(Installed)) {
      if (Select-String -Path $i.FullName -Pattern 'DriverVer\s*=.*1\.0\.0\.7' -Quiet) {
        & $Pnputil /delete-driver $i.Name /uninstall | ForEach-Object { Log "  $_" }
        Log "pnputil delete $($i.Name) exit $LASTEXITCODE"
      }
    }
    & $Pnputil /add-driver (Join-Path $Here 'old\switchcpu.inf') /install | ForEach-Object { Log "  $_" }
    Log "pnputil exit $LASTEXITCODE"
    & $Pnputil /scan-devices | Out-Null
    Start-Sleep -Seconds 3
    Report
  }
  'Watch' {
    while ($true) { try { Log (Line ([SwPwr]::Status())) } catch { Log $_.Exception.Message }; Start-Sleep -Seconds 10 }
  }
  'Test' {
    $s = [SwPwr]::Status()
    if ($s[0] -lt 3) { Log 'OLD DRIVER: run Install.cmd first.'; break }
    $b = Get-ItemProperty $BatKey
    if (((I32 $b.LastPowerState) -band 1) -eq 0) { Log 'Not plugged in. Connect the Switch to a weak source (USB port of a PC) and start again.'; break }
    $wasAuto = $s[12]; $wasMax = $s[13]; $wasFixed = $s[4]
    $drain = 0; $limited = $false; $aboveCap = 0; $minCap = 6
    try {
      Set-ItemProperty $Key -Name PowerGuardPct -Value 200 -Type DWord     # test at any charge
      [SwPwr]::Auto(6)
      [SwPwr]::StartLoad(4)
      for ($n = 0; $n -lt 36; $n++) {
        Start-Sleep -Seconds 10
        $s = [SwPwr]::Status(); Log (Line $s)
        if ($s[18] -le -50) { $drain++ }
        if ($s[16] -ne 0) { $limited = $true }
        if ($s[17] -lt $minCap) { $minCap = $s[17] }
        if ($s[3] -gt $s[17]) { $aboveCap++ }
      }
    } finally {
      [SwPwr]::StopLoad()
      Remove-ItemProperty $Key -Name PowerGuardPct -ErrorAction SilentlyContinue
      if ($wasAuto -ne 0) { [SwPwr]::Auto($wasMax) } else { [SwPwr]::Set($wasFixed) }
    }
    if ($drain -lt 3) { Log "RESULT: NOTHING TO TEST, the battery did not run down ($drain readings). Use a weaker source." }
    elseif ($limited -and $aboveCap -eq 0) { Log "RESULT PASS: the cap went down to profile $minCap while the battery ran down ($drain readings)." }
    else { Log "RESULT FAIL: drain readings $drain, limited $limited, above the cap $aboveCap times, lowest cap $minCap." }
    Log 'The settings from before are back.'
  }
}
try { Copy-Item $Log (Join-Path $Here 'PowerClock.txt') -Force -ErrorAction Stop } catch { }
