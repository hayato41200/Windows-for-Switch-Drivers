<#
  Render.ps1 - W3 test kit for switchrender (Nintendo Switch GPU, WDDM render-only
  adapter on the root device Root\SwitchWoaRender). ASCII only, Windows PowerShell 5.1.

  -Mode Install : trust the test certificate, remove an old switchrender, create the
                  root device, install switchrender.inf on it, then show Status.
  -Mode Status  : device state, driver trace (Parameters key), WDDM adapters seen by
                  D3DKMTEnumAdapters2 (type, WDDM version, switchrender escape).
  -Mode Remove  : remove the root device and the switchrender driver package.
  -Mode Probe   : restart the device with CapsMode/CtxMode variants, show the order of
                  driver calls (Seq), the interfaces asked for, and a DxgKrnl ETW trace
                  of the first restart (C:\SwitchWOA-Render-dxg.etl).

  -Mode SendLogs: copy the log and the ETW trace to <share>\logs (no elevation needed).
                  Every other mode also tries this at the end.

  Log: C:\SwitchWOA-Render.txt
#>
param([Parameter(Mandatory = $true)][ValidateSet('Install', 'Status', 'Remove', 'Probe', 'SendLogs')][string]$Mode)

$ErrorActionPreference = 'Continue'
$Sys = Join-Path $env:windir 'Sysnative'
if (-not (Test-Path (Join-Path $Sys 'pnputil.exe'))) { $Sys = Join-Path $env:windir 'System32' }
$Pnputil = Join-Path $Sys 'pnputil.exe'
$Here = Split-Path -Parent $MyInvocation.MyCommand.Path
$Log = 'C:\SwitchWOA-Render.txt'
$Key = 'HKLM:\SYSTEM\CurrentControlSet\Services\switchrender\Parameters'
$HwId = 'Root\SwitchWoaRender'
$Summary = New-Object System.Collections.Generic.List[string]
function Log([string]$s) { Write-Host $s; Add-Content -Path $Log -Value $s -Encoding UTF8 }
function Sum([string]$s) { $Summary.Add($s); Log $s }
# Copy the log (and the ETW trace) to the PC share, like the GPU kit's AutoTest.
function Send-Logs {
  $cands = @()
  foreach ($sf in (Join-Path $Here 'share.txt'), (Join-Path (Split-Path -Parent $Here) 'share.txt')) {
    if (Test-Path $sf) { $t = (Get-Content $sf -TotalCount 1).Trim(); if ($t) { $cands += $t } }
  }
  $cands += '\DESKTOP-9Q9MN0V\D\SwitchShare\gpu', '\192.168.11.27\D\SwitchShare\gpu'
  foreach ($share in $cands) {
    try {
      if (-not (Test-Path $share)) { continue }
      $dir = Join-Path $share 'logs'
      if (-not (Test-Path $dir)) { New-Item -ItemType Directory -Force $dir | Out-Null }
      if (Test-Path $Log) { Copy-Item $Log (Join-Path $dir 'SwitchWOA-Render.txt') -Force -ErrorAction Stop }
      if (Test-Path 'C:\SwitchWOA-Render-dxg.etl') { Copy-Item 'C:\SwitchWOA-Render-dxg.etl' (Join-Path $dir 'SwitchWOA-Render-dxg.etl') -Force -ErrorAction Stop }
      Set-Content -Path (Join-Path $dir 'LAST-Render.txt') -Value ("$Mode  " + (Get-Date -Format 'yyyy-MM-dd HH:mm:ss')) -Encoding ascii
      Write-Host ('Logs sent to ' + $dir) -ForegroundColor Green
      return $true
    } catch { Write-Host ('Could not send to ' + $share + ': ' + $_.Exception.Message) -ForegroundColor Yellow }
  }
  Write-Host 'Logs were not sent. Run SendLogs.cmd (it runs without administrator rights).' -ForegroundColor Yellow
  return $false
}

if ($Mode -eq 'SendLogs') { [void](Send-Logs); exit 0 }
$isAdmin = ([Security.Principal.WindowsPrincipal][Security.Principal.WindowsIdentity]::GetCurrent()).IsInRole([Security.Principal.WindowsBuiltInRole]::Administrator)
if (-not $isAdmin) { Write-Host 'Run this from an elevated (Administrator) prompt.'; exit 1 }
try {
  Add-Type -Namespace SwoaCon -Name Native -MemberDefinition @'
[DllImport("kernel32.dll")] public static extern IntPtr GetStdHandle(int n);
[DllImport("kernel32.dll")] public static extern bool GetConsoleMode(IntPtr h, out uint m);
[DllImport("kernel32.dll")] public static extern bool SetConsoleMode(IntPtr h, uint m);
'@
  $h = [SwoaCon.Native]::GetStdHandle(-10)
  $m = [uint32]0
  if ([SwoaCon.Native]::GetConsoleMode($h, [ref]$m)) { [void][SwoaCon.Native]::SetConsoleMode($h, (($m -band (-bnot [uint32]0x40)) -bor 0x80)) }
} catch { }
try { [Console]::OutputEncoding = [Text.Encoding]::UTF8 } catch { }

Add-Type -TypeDefinition @'
using System;
using System.Text;
using System.Runtime.InteropServices;

public static class SwoaRender {
  // ---------------- SetupAPI: create a root-enumerated device and install a driver on it
  [StructLayout(LayoutKind.Sequential)]
  struct SP_DEVINFO_DATA { public int cbSize; public Guid ClassGuid; public int DevInst; public IntPtr Reserved; }

  [DllImport("setupapi.dll", SetLastError = true)]
  static extern IntPtr SetupDiCreateDeviceInfoList(ref Guid cls, IntPtr hwnd);
  [DllImport("setupapi.dll", SetLastError = true, CharSet = CharSet.Unicode)]
  static extern bool SetupDiCreateDeviceInfoW(IntPtr set, string name, ref Guid cls, string desc, IntPtr hwnd, int flags, ref SP_DEVINFO_DATA data);
  [DllImport("setupapi.dll", SetLastError = true)]
  static extern bool SetupDiSetDeviceRegistryPropertyW(IntPtr set, ref SP_DEVINFO_DATA data, int prop, byte[] buf, int size);
  [DllImport("setupapi.dll", SetLastError = true)]
  static extern bool SetupDiCallClassInstaller(int fn, IntPtr set, ref SP_DEVINFO_DATA data);
  [DllImport("setupapi.dll", SetLastError = true)]
  static extern bool SetupDiDestroyDeviceInfoList(IntPtr set);
  [DllImport("newdev.dll", SetLastError = true, CharSet = CharSet.Unicode)]
  static extern bool UpdateDriverForPlugAndPlayDevicesW(IntPtr hwnd, string hwid, string inf, int flags, out bool reboot);

  const int DICD_GENERATE_ID = 1;
  const int SPDRP_HARDWAREID = 1;
  const int DIF_REGISTERDEVICE = 0x19;
  const int INSTALLFLAG_FORCE = 1;

  public static string CreateRootDevice(string hwid) {
    Guid cls = new Guid("4d36e968-e325-11ce-bfc1-08002be10318");   // Display
    IntPtr set = SetupDiCreateDeviceInfoList(ref cls, IntPtr.Zero);
    if (set == new IntPtr(-1)) return "SetupDiCreateDeviceInfoList error " + Marshal.GetLastWin32Error();
    try {
      SP_DEVINFO_DATA d = new SP_DEVINFO_DATA();
      d.cbSize = Marshal.SizeOf(typeof(SP_DEVINFO_DATA));
      if (!SetupDiCreateDeviceInfoW(set, "Display", ref cls, null, IntPtr.Zero, DICD_GENERATE_ID, ref d))
        return "SetupDiCreateDeviceInfo error " + Marshal.GetLastWin32Error();
      byte[] ids = Encoding.Unicode.GetBytes(hwid + "\0\0");
      if (!SetupDiSetDeviceRegistryPropertyW(set, ref d, SPDRP_HARDWAREID, ids, ids.Length))
        return "SetupDiSetDeviceRegistryProperty error " + Marshal.GetLastWin32Error();
      if (!SetupDiCallClassInstaller(DIF_REGISTERDEVICE, set, ref d))
        return "DIF_REGISTERDEVICE error " + Marshal.GetLastWin32Error();
      return "ok";
    } finally { SetupDiDestroyDeviceInfoList(set); }
  }

  public static string InstallDriver(string hwid, string inf) {
    bool reboot;
    if (!UpdateDriverForPlugAndPlayDevicesW(IntPtr.Zero, hwid, inf, INSTALLFLAG_FORCE, out reboot))
      return "UpdateDriverForPlugAndPlayDevices error " + Marshal.GetLastWin32Error();
    return reboot ? "ok (restart needed)" : "ok";
  }

  // ---------------- D3DKMT: list WDDM adapters
  [StructLayout(LayoutKind.Sequential)]
  struct ADAPTERINFO { public uint hAdapter; public uint LuidLow; public int LuidHigh; public uint NumOfSources; public int PrecisePresent; }
  [StructLayout(LayoutKind.Sequential)]
  struct ENUMADAPTERS2 { public uint NumAdapters; public IntPtr pAdapters; }
  [StructLayout(LayoutKind.Sequential)]
  struct QUERYADAPTERINFO { public uint hAdapter; public int Type; public IntPtr pData; public uint Size; }
  [StructLayout(LayoutKind.Sequential)]
  struct ESCAPE { public uint hAdapter; public uint hDevice; public int Type; public uint Flags; public IntPtr pData; public uint Size; public uint hContext; }
  [StructLayout(LayoutKind.Sequential)]
  struct CLOSEADAPTER { public uint hAdapter; }

  [DllImport("gdi32.dll")] static extern int D3DKMTEnumAdapters2(ref ENUMADAPTERS2 e);
  [DllImport("gdi32.dll")] static extern int D3DKMTQueryAdapterInfo(ref QUERYADAPTERINFO q);
  [DllImport("gdi32.dll")] static extern int D3DKMTEscape(ref ESCAPE e);
  [DllImport("gdi32.dll")] static extern int D3DKMTCloseAdapter(ref CLOSEADAPTER c);

  static int Query(uint h, int type, IntPtr buf, int size) {
    QUERYADAPTERINFO q = new QUERYADAPTERINFO();
    q.hAdapter = h; q.Type = type; q.pData = buf; q.Size = (uint)size;
    return D3DKMTQueryAdapterInfo(ref q);
  }

  static string Flags(uint t) {
    string[] n = { "Render", "Display", "Software", "Post", "HybridDiscrete", "HybridIntegrated", "Indirect", "Paravirtualized", "ACG", "TimingsFromVidPn", "Detachable", "ComputeOnly", "Prototype" };
    StringBuilder sb = new StringBuilder();
    for (int i = 0; i < n.Length; i++) if ((t & (1u << i)) != 0) { if (sb.Length > 0) sb.Append('+'); sb.Append(n[i]); }
    return sb.Length > 0 ? sb.ToString() : "none";
  }

  // One line per adapter. "SWITCHRENDER" marks the one whose escape answered.
  public static string[] Adapters() {
    ENUMADAPTERS2 e = new ENUMADAPTERS2();
    int st = D3DKMTEnumAdapters2(ref e);
    if (st != 0) return new string[] { "D3DKMTEnumAdapters2 status 0x" + st.ToString("X8") };
    int sz = Marshal.SizeOf(typeof(ADAPTERINFO));
    e.pAdapters = Marshal.AllocHGlobal(sz * (int)Math.Max(e.NumAdapters, 1));
    IntPtr buf = Marshal.AllocHGlobal(4096);
    try {
      st = D3DKMTEnumAdapters2(ref e);
      if (st != 0) return new string[] { "D3DKMTEnumAdapters2 (2) status 0x" + st.ToString("X8") };
      string[] r = new string[e.NumAdapters];
      for (int i = 0; i < e.NumAdapters; i++) {
        ADAPTERINFO a = (ADAPTERINFO)Marshal.PtrToStructure(new IntPtr(e.pAdapters.ToInt64() + i * sz), typeof(ADAPTERINFO));
        StringBuilder sb = new StringBuilder();
        sb.AppendFormat("adapter {0}: luid {1:X8}:{2:X8} sources {3}", i, a.LuidHigh, a.LuidLow, a.NumOfSources);
        // KMTQAITYPE_ADAPTERTYPE = 15
        Marshal.WriteInt32(buf, 0);
        st = Query(a.hAdapter, 15, buf, 4);
        sb.Append(st == 0 ? " type " + Flags((uint)Marshal.ReadInt32(buf)) : " type ? 0x" + st.ToString("X8"));
        // KMTQAITYPE_DRIVERVERSION = 13 (D3DKMT_DRIVERVERSION, e.g. 1300 = WDDM 1.3)
        Marshal.WriteInt32(buf, 0);
        st = Query(a.hAdapter, 13, buf, 4);
        sb.Append(st == 0 ? " wddm " + Marshal.ReadInt32(buf) : " wddm ? 0x" + st.ToString("X8"));
        // KMTQAITYPE_ADAPTERREGISTRYINFO = 8: AdapterString, BiosString, DacType, ChipType (WCHAR[260] each)
        for (int k = 0; k < 4 * 260 * 2; k += 4) Marshal.WriteInt32(buf, k, 0);
        st = Query(a.hAdapter, 8, buf, 4 * 260 * 2);
        if (st == 0) { string s = Marshal.PtrToStringUni(buf); if (!String.IsNullOrEmpty(s)) sb.Append(" name '" + s + "'"); }
        // switchrender private escape 'SWRV' -> version
        Marshal.WriteInt32(buf, 0, 0x56525753); Marshal.WriteInt32(buf, 4, 0);
        ESCAPE x = new ESCAPE();
        x.hAdapter = a.hAdapter; x.Type = 0; x.pData = buf; x.Size = 8;
        st = D3DKMTEscape(ref x);
        if (st == 0 && Marshal.ReadInt32(buf, 4) != 0) {
          uint v = (uint)Marshal.ReadInt32(buf, 4);
          sb.AppendFormat(" SWITCHRENDER {0}.{1}.{2}", (v >> 16) & 0xFF, (v >> 8) & 0xFF, v & 0xFF);
        }
        r[i] = sb.ToString();
        CLOSEADAPTER c = new CLOSEADAPTER(); c.hAdapter = a.hAdapter; D3DKMTCloseAdapter(ref c);
      }
      return r;
    } finally { Marshal.FreeHGlobal(buf); Marshal.FreeHGlobal(e.pAdapters); }
  }
}
'@

function Get-RenderDevices {
  @(Get-PnpDevice -ErrorAction SilentlyContinue | Where-Object {
    $_.HardwareID -and (@($_.HardwareID) -contains $HwId)
  })
}

function Show-Status {
  Log ''
  Log '--- device'
  $devs = Get-RenderDevices
  if ($devs.Count -eq 0) { Sum 'device: none (run Install.cmd)' }
  foreach ($d in $devs) {
    $prob = (Get-PnpDeviceProperty -InstanceId $d.InstanceId -KeyName 'DEVPKEY_Device_ProblemCode' -ErrorAction SilentlyContinue).Data
    $drv = (Get-PnpDeviceProperty -InstanceId $d.InstanceId -KeyName 'DEVPKEY_Device_DriverVersion' -ErrorAction SilentlyContinue).Data
    $inf = (Get-PnpDeviceProperty -InstanceId $d.InstanceId -KeyName 'DEVPKEY_Device_DriverInfPath' -ErrorAction SilentlyContinue).Data
    Sum ("device: {0} status {1} problem {2} driver {3} {4}" -f $d.InstanceId, $d.Status, $prob, $drv, $inf)
    $dkey = (Get-PnpDeviceProperty -InstanceId $d.InstanceId -KeyName 'DEVPKEY_Device_Driver' -ErrorAction SilentlyContinue).Data
    if ($dkey) {
      $umd = (Get-ItemProperty -Path "HKLM:\SYSTEM\CurrentControlSet\Control\Class\$dkey" -Name UserModeDriverName -ErrorAction SilentlyContinue).UserModeDriverName
      Sum ("UserModeDriverName: {0}" -f $(if ($umd) { ($umd -join ',') } else { '(none)' }))
    }
  }
  Log ''
  Log '--- switchrender trace (Parameters)'
  if (Test-Path $Key) {
    $p = Get-ItemProperty -Path $Key
    $names = @($p.PSObject.Properties | Where-Object { $_.Name -notlike 'PS*' } | ForEach-Object { $_.Name } | Sort-Object)
    foreach ($n in $names) {
      $v = $p.$n
      if ($v -is [int] -or $v -is [uint32] -or $v -is [long]) { Log ("  {0} = {1} (0x{2:X8})" -f $n, $v, ([uint32]([int64]$v -band 0xFFFFFFFF))) }
      else { Log "  $n = $v" }
    }
    $init = $p.InitStatus
    if ($null -ne $init) { Sum ("DxgkInitialize status 0x{0:X8}" -f ([uint32]([int64]$init -band 0xFFFFFFFF))) }
    if ($null -ne $p.CntStart) { Sum ("StartDevice calls {0}, QueryAdapterInfo calls {1}, QAI types 0x{2:X}" -f $p.CntStart, $p.CntQai, $p.QaiMask) }
    Show-Seq
    if ($null -ne $p.CntSubmit) { Sum ("submits {0}, completions {1}, paging {2}, sync fallbacks {3}" -f $p.CntSubmit, $p.CntComplete, $p.CntPaging, $p.CntSyncFail) }
  } else { Log '  (no Parameters key yet: the driver has not run)' }
  Log ''
  Log '--- WDDM adapters (D3DKMTEnumAdapters2)'
  $found = $false
  foreach ($l in [SwoaRender]::Adapters()) {
    Log "  $l"
    if ($l -match 'SWITCHRENDER') { $found = $true; Sum "adapter: $l" }
  }
  $likely = $false
  foreach ($l in [SwoaRender]::Adapters()) { if ($l -match 'sources 0 type Render wddm 1300') { $likely = $true } }
  if ($found) { Sum 'W3 RENDER RESULT PASS (switchrender is a WDDM adapter)' }
  elseif ($likely) { Sum 'W3 RENDER RESULT PASS? (a render-only WDDM 1.3 adapter is listed, but the escape did not answer)' }
  else { Sum 'W3 RENDER RESULT FAIL (no switchrender adapter in D3DKMTEnumAdapters2)' }
  Log ''
  Log '--- events (last 2 h): dxgkrnl, display, PnP for switchrender'
  $since = (Get-Date).AddHours(-2)
  $ev = @(Get-WinEvent -FilterHashtable @{ LogName = 'System'; StartTime = $since } -ErrorAction SilentlyContinue |
    Where-Object { $_.ProviderName -match 'Dxgk|Display|Kernel-PnP|DeviceSetupManager|UserPnp' -or $_.Message -match 'switchrender|SwitchWoaRender' } |
    Select-Object -First 25)
  foreach ($e in $ev) {
    $msg = ($e.Message -replace '\s+', ' ')
    if ($msg.Length -gt 220) { $msg = $msg.Substring(0, 220) }
    Log ("  {0:HH:mm:ss} {1} {2}: {3}" -f $e.TimeCreated, $e.ProviderName, $e.Id, $msg)
  }
  Show-DxgLogs 120
}

function Show-DxgLogs([int]$Minutes = 120) {
  Log ''
  Log "--- DxgKrnl logs (last $Minutes min)"
  $since = (Get-Date).AddMinutes(-$Minutes)
  $logs = @(Get-WinEvent -ListLog '*DxgKrnl*' -ErrorAction SilentlyContinue | Where-Object { $_.RecordCount -gt 0 })
  foreach ($l in $logs) {
    $ev = @(Get-WinEvent -FilterHashtable @{ LogName = $l.LogName; StartTime = $since } -MaxEvents 30 -ErrorAction SilentlyContinue)
    foreach ($e in $ev) {
      $msg = ($e.Message -replace '\s+', ' ')
      if ($msg.Length -gt 260) { $msg = $msg.Substring(0, 260) }
      Log ("  {0:HH:mm:ss} {1} {2}: {3}" -f $e.TimeCreated, $l.LogName, $e.Id, $msg)
    }
  }
  if ($logs.Count -eq 0) { Log '  (no DxgKrnl log with events)' }
}

function Get-Problem([string]$Id) {
  (Get-PnpDeviceProperty -InstanceId $Id -KeyName 'DEVPKEY_Device_ProblemCode' -ErrorAction SilentlyContinue).Data
}

$DdiNames = @('-', 'AddDevice', 'StartDevice', 'StopDevice', 'RemoveDevice', 'DispatchIo', 'Isr', 'Dpc',
  'ChildRelations', 'ChildStatus', 'DeviceDescriptor', 'SetPowerState', 'AcpiEvent', 'ResetDevice', 'Unload',
  'QueryInterface', 'EtwLogging', 'QAI', 'NodeMetadata', 'CreateDevice', 'DestroyDevice', 'CreateContext',
  'DestroyContext', 'CreateAlloc', 'DestroyAlloc', 'DescribeAlloc', 'StdAllocData', 'OpenAlloc', 'CloseAlloc',
  'Paging', 'Patch', 'Submit', 'Preempt', 'QueryFence', 'ResetTimeout', 'RestartTimeout', 'CollectDbg', 'Render',
  'Present', 'Escape', 'SetPalette', 'PointerPos', 'PointerShape', 'IsSupportedVidPn', 'RecFunctionalVidPn',
  'EnumCofunc', 'SetSourceAddress', 'SetSourceVisibility', 'CommitVidPn', 'UpdatePresentPath', 'RecMonitorModes',
  'RecTopology', 'GetScanLine', 'ControlInterrupt', 'VidPnHWCaps', 'StopAndRelease')
$QaiNames = @{ 0 = 'UMDRIVERPRIVATE'; 1 = 'DRIVERCAPS'; 2 = 'QUERYSEGMENT'; 4 = 'QUERYSEGMENT2'; 5 = 'QUERYSEGMENT3';
  6 = 'NUMPOWERCOMPONENTS'; 7 = 'POWERCOMPONENTINFO'; 8 = 'PREFERREDGPUNODE' }

function Show-Seq {
  $p = Get-ItemProperty -Path $Key -ErrorAction SilentlyContinue
  if ($null -eq $p -or $null -eq $p.Seq) { Sum 'call order: (none recorded)'; return }
  $out = New-Object System.Collections.Generic.List[string]
  foreach ($b in [byte[]]$p.Seq) {
    if ($b -ge 0x80) { $t = $b - 0x80; $n = $QaiNames[[int]$t]; if (-not $n) { $n = "$t" }; $out.Add("QAI:$n") }
    elseif ($b -lt $DdiNames.Count) { $out.Add($DdiNames[$b]) } else { $out.Add("id$b") }
  }
  Sum ("call order ({0} calls): {1}" -f $p.SeqCount, ($out -join ' > '))
}

function Restart-Render([string]$Id) {
  foreach ($n in 'Seq', 'SeqCount', 'QaiLastType', 'QaiLastStatus', 'CapsModeUsed', 'CtxModeUsed', 'QiList', 'CtxFlags', 'DevFlags') { Remove-ItemProperty -Path $Key -Name $n -ErrorAction SilentlyContinue }
  (& $Pnputil /disable-device $Id 2>&1) | Out-Null
  Start-Sleep -Seconds 2
  (& $Pnputil /enable-device $Id 2>&1) | Out-Null
  Start-Sleep -Seconds 10
  $st = (Get-PnpDevice -InstanceId $Id -ErrorAction SilentlyContinue).Status
  $prob = Get-Problem $Id
  $listed = @([SwoaRender]::Adapters() | Where-Object { $_ -match 'SWITCHRENDER|sources 0 type Render wddm 1[23]00' })
  $p = Get-ItemProperty -Path $Key -ErrorAction SilentlyContinue
  $seq = if ($p -and $p.Seq) { [byte[]]$p.Seq } else { @() }
  $seg = @($seq | Where-Object { $_ -eq 0x82 -or $_ -eq 0x85 }).Count -gt 0
  $stopped = @($seq | Where-Object { $_ -eq 3 }).Count -gt 0
  [pscustomobject]@{ Status = $st; Problem = $prob; Listed = ($listed.Count -gt 0); Line = ($listed -join ' / '); Segments = $seg; Stopped = $stopped }
}

function Show-Qi {
  $p = Get-ItemProperty -Path $Key -ErrorAction SilentlyContinue
  if ($p -and $null -ne $p.CtxFlags) { Sum ("CreateContext flags 0x{0:X} node {1}, CreateDevice flags 0x{2:X}" -f $p.CtxFlags, $p.CtxNode, $p.DevFlags) }
  if ($null -eq $p -or $null -eq $p.QiList) { return }
  $b = [byte[]]$p.QiList
  for ($i = 0; $i + 20 -le $b.Length; $i += 20) {
    $g = New-Object Guid (, [byte[]]$b[$i..($i + 15)])
    $size = [BitConverter]::ToUInt16($b, $i + 16)
    $ver = [BitConverter]::ToUInt16($b, $i + 18)
    Sum ("QueryInterface {0} size {1} version {2}" -f $g, $size, $ver)
  }
}

function Start-DxgEtw {
  $etl = 'C:\SwitchWOA-Render-dxg.etl'
  (& logman stop SwoaDxg -ets 2>&1) | Out-Null
  Remove-Item $etl -ErrorAction SilentlyContinue
  $o = (& logman start SwoaDxg -p 'Microsoft-Windows-DxgKrnl' 0xFFFFFFFFFFFFFFFF 0xFF -o $etl -ets 2>&1) | Out-String
  Log "logman start exit=$LASTEXITCODE"
  $etl
}

function Stop-DxgEtw([string]$Etl) {
  (& logman stop SwoaDxg -ets 2>&1) | Out-Null
  if (-not (Test-Path $Etl)) { Sum 'ETW: no trace file'; return }
  # Only warnings and errors, filtered natively (reading every event took minutes on the Switch).
  $bad = @(Get-WinEvent -Path $Etl -Oldest -FilterXPath '*[System[Level>0 and Level<=3]]' -MaxEvents 50 -ErrorAction SilentlyContinue)
  Sum ("ETW DxgKrnl warnings/errors: {0} (trace kept in {1})" -f $bad.Count, $Etl)
  foreach ($e in ($bad | Select-Object -First 25)) {
    $msg = ''
    try { $msg = $e.Message } catch { }
    if (-not $msg) { $msg = (@($e.Properties | ForEach-Object { $_.Value }) -join ', ') }
    $msg = ($msg -replace '\s+', ' ')
    if ($msg.Length -gt 200) { $msg = $msg.Substring(0, 200) }
    Sum ("  ETW L{0} id {1} {2}: {3}" -f $e.Level, $e.Id, $e.TaskDisplayName, $msg)
  }
}

function Invoke-Probe {
  $devs = Get-RenderDevices
  if ($devs.Count -eq 0) { Sum 'device: none (run Install.cmd first)'; return }
  $id = $devs[0].InstanceId
  if (-not (Test-Path $Key)) { New-Item -Path $Key -Force | Out-Null }
  $variants = @(@(0, 0), @(0, 1), @(0, 2), @(0, 4), @(1, 0), @(1, 1), @(0, 7))
  $first = $true
  $win = $null
  foreach ($v in $variants) {
    Set-ItemProperty -Path $Key -Name CapsMode -Value $v[0] -Type DWord
    Set-ItemProperty -Path $Key -Name CtxMode -Value $v[1] -Type DWord
    $etl = $null
    if ($first) { $etl = Start-DxgEtw }
    $r = Restart-Render $id
    $tag = if ($r.Listed) { '  <== LISTED' } elseif ($r.Segments) { '  <== got to QUERYSEGMENT' } else { '' }
    Sum ("probe Caps {0} Ctx {1}: status {2} problem {3} stopped {4}{5}" -f $v[0], $v[1], $r.Status, $r.Problem, $r.Stopped, $tag)
    if ($first) {
      Show-Seq
      Show-Qi
      Stop-DxgEtw $etl
      $first = $false
    }
    if ($r.Listed -or $r.Segments -or -not $r.Stopped) { $win = $v; Show-Seq; break }
  }
  if ($win) { Sum ("W3 PROBE RESULT: Caps {0} Ctx {1} went further (left set)" -f $win[0], $win[1]) }
  else {
    Set-ItemProperty -Path $Key -Name CapsMode -Value 0 -Type DWord
    Set-ItemProperty -Path $Key -Name CtxMode -Value 0 -Type DWord
    Sum 'W3 PROBE RESULT: every variant was stopped after CreateContext (settings back to 0)'
  }
}

function Remove-Old {
  foreach ($d in Get-RenderDevices) {
    Log "pnputil /remove-device $($d.InstanceId)"
    (& $Pnputil /remove-device $d.InstanceId 2>&1) | ForEach-Object { Log "  $_" }
  }
  $oem = & $Pnputil /enum-drivers 2>&1 | Out-String
  foreach ($x in [regex]::Matches($oem, '(oem\d+\.inf)\s*\r?\n[^\r\n]*:\s*switchrender\.inf')) {
    $name = $x.Groups[1].Value
    Log "pnputil /delete-driver $name /uninstall /force"
    (& $Pnputil /delete-driver $name /uninstall /force 2>&1) | ForEach-Object { Log "  $_" }
  }
}

Log ''
Log ("=== Render.ps1 -Mode {0}  {1:yyyy-MM-dd HH:mm:ss}" -f $Mode, (Get-Date))

switch ($Mode) {
  'Install' {
    if (-not [Environment]::Is64BitProcess) { Sum 'This PowerShell is not 64-bit (ARM64); run Install.cmd from Explorer.'; break }
    $inf = Join-Path $Here 'switchrender.inf'
    if (-not (Test-Path $inf)) { Sum "missing: $inf"; break }
    $cer = Join-Path $Here 'SwitchWOA-Test.cer'
    if (Test-Path $cer) {
      foreach ($store in 'Root', 'TrustedPublisher') {
        (& certutil -addstore -f $store $cer 2>&1) | Out-Null
        Log "certutil -addstore $store exit=$LASTEXITCODE"
      }
    }
    Remove-Old
    if (Test-Path $Key) { Remove-Item -Path $Key -Recurse -Force -ErrorAction SilentlyContinue }
    Log "create root device $HwId"
    $r = [SwoaRender]::CreateRootDevice($HwId)
    Sum "create device: $r"
    if ($r -eq 'ok') {
      Log "install $inf"
      $r = [SwoaRender]::InstallDriver($HwId, $inf)
      Sum "install driver: $r"
    }
    Start-Sleep -Seconds 5
    Show-Status
  }
  'Status' { Show-Status }
  'Probe' {
    Invoke-Probe
    Show-Status
  }
  'Remove' {
    Remove-Old
    Sum 'switchrender removed. Restart Windows if the device is still listed.'
  }
}

Log ''
Log '=== SUMMARY'
foreach ($s in $Summary) { Write-Host $s }
[void](Send-Logs)
