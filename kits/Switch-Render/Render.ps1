<#
  Render.ps1 - W3 test kit for switchrender (Nintendo Switch GPU, WDDM render-only
  adapter on the root device Root\SwitchWoaRender). ASCII only, Windows PowerShell 5.1.

  -Mode Install : trust the test certificate, remove an old switchrender, create the
                  root device, install switchrender.inf on it, then show Status.
  -Mode Status  : device state, driver trace (Parameters key), WDDM adapters seen by
                  D3DKMTEnumAdapters2 (type, WDDM version, switchrender escape).
  -Mode Remove  : remove the root device and the switchrender driver package.
  -Mode Probe   : restart the device with SegMode variants (0.2.x: segment layout),
                  show the order of driver calls (Seq), the interfaces asked for, and a
                  DxgKrnl ETW trace of the first restart (C:\SwitchWOA-Render-dxg.etl).
  -Mode Kmt     : run kmttest.exe -v (D3DKMT calls against the adapter) and log it.
                  0.5.0+: also three submissions through D3DKMTRender (W5a).
  -Mode Tdr     : kmttest.exe -v -tdr (a submission that never completes), then
                  kmttest.exe -v again to show recovery. 0.18.0 (T2): the driver cleans
                  the hang up itself after 1.5 s, before Windows' TDR fires.
  -Mode App     : 0.19.0+ (W7f): start Windows Terminal, Notepad and Paint one at a time
                  with only that program allowed on swrumd.dll (running ones are skipped),
                  capture each window to a PNG and log what swrumd.dll was asked to do.
  -Mode D3D     : 0.7.0+ (W6a): run d3dprobe.exe (DXGI adapter list + D3D11CreateDevice on
                  the switchrender adapter) and log the calls swrumd.dll recorded in
                  C:\Users\Public\swrumd.log.

  -Mode Idd     : 0.22.0+ (W8b1): add the test indirect display SwitchIdd (Root\SwitchWoaIdd,
                  IddCx) that asks Windows to compose its desktop on switchrender. For 60 s
                  dwm.exe (8 opens at most) and the IDD host WUDFHost.exe may use swrumd.dll;
                  0.22.1: two phases, A asks for switchrender, B lets Windows pick;
                  then the IDD device is removed again. Frames: C:\Users\Public\swidd.
  -Mode Perf    : 0.24.0+ (W8b2): about 14 min. A window that animates ~60 times a second
                  (anim.ps1) makes DWM compose every refresh. M: main screen, 60 s (DWM on
                  the CPU as today). A: the IDD composed on switchrender, 10 min. B: the
                  IDD with dwm.exe refused (Windows composes it on the CPU), 2 min. Logs
                  IDD fps, the longest gap, DWM and system CPU, DWM memory, restarts.
  -Mode Fault   : 0.25.0+ (W8b2): up to 6 runs of 60 s, the IDD saving BMPs in every second
                  run only; stops at the first sign of a dead GPU channel and says in which
                  kind of run it came (does the IDD's frame copy break DWM's GPU work?).

  -Mode SendLogs: copy the log and the ETW trace to <share>\logs (no elevation needed).
                  Every other mode also tries this at the end.

  Log: C:\SwitchWOA-Render.txt
#>
param([Parameter(Mandatory = $true)][ValidateSet('Install', 'Status', 'Remove', 'Probe', 'Kmt', 'Tdr', 'D3D', 'App', 'Idd', 'Perf', 'Fault', 'Panel', 'PanelQuick', 'PanelApps', 'PanelAppsND', 'PanelAppsDS', 'PanelAppsRC', 'PanelAppsFL', 'PanelAppsMS', 'PanelAppsSB', 'PanelAppsNC', 'PanelAppsCL', 'PanelAppsAuto', 'SendLogs', 'Desktop', 'DesktopStop')][string]$Mode, [switch]$Diag)

$ErrorActionPreference = 'Continue'
$Sys = Join-Path $env:windir 'Sysnative'
if (-not (Test-Path (Join-Path $Sys 'pnputil.exe'))) { $Sys = Join-Path $env:windir 'System32' }
$Pnputil = Join-Path $Sys 'pnputil.exe'
$Here = Split-Path -Parent $MyInvocation.MyCommand.Path
$Log = 'C:\SwitchWOA-Render.txt'
$Key = 'HKLM:\SYSTEM\CurrentControlSet\Services\switchrender\Parameters'
$HwId = 'Root\SwitchWoaRender'
$SeqFile = 'C:\switchrender-seq.bin'
$UmdLog = 'C:\Users\Public\swrumd.log'
$IddHwId = 'Root\SwitchWoaIdd'
$IddDir = 'C:\Users\Public\swidd'
$DwmFile = 'C:\Users\Public\swrumd-dwm.txt'
$Summary = New-Object System.Collections.Generic.List[string]
function Log([string]$s) { if ($script:Stamp) { $s = (Get-Date -Format 'HH:mm:ss.f') + ' ' + $s }; Write-Host $s; Add-Content -Path $Log -Value $s -Encoding UTF8 }
function Sum([string]$s) { $Summary.Add($s); Log $s }
# Copy the log (and the ETW trace) to the PC share, like the GPU kit's AutoTest.
function Send-Logs {
  $cands = @()
  foreach ($sf in (Join-Path $Here 'share.txt'), (Join-Path (Split-Path -Parent $Here) 'share.txt')) {
    if (Test-Path $sf) { $t = (Get-Content $sf -TotalCount 1).Trim(); if ($t) { $cands += $t } }
  }
  $cands += '\\DESKTOP-9Q9MN0V\D\SwitchShare\gpu', '\\192.168.11.27\D\SwitchShare\gpu'
  foreach ($share in $cands) {
    try {
      if (-not (Test-Path $share)) { continue }
      $dir = Join-Path $share 'logs'
      if (-not (Test-Path $dir)) { New-Item -ItemType Directory -Force $dir | Out-Null }
      if (Test-Path $Log) { Copy-Item $Log (Join-Path $dir 'SwitchWOA-Render.txt') -Force -ErrorAction Stop }
      if (Test-Path 'C:\SwitchWOA-Render-dxg.etl') { Copy-Item 'C:\SwitchWOA-Render-dxg.etl' (Join-Path $dir 'SwitchWOA-Render-dxg.etl') -Force -ErrorAction Stop }
      # Newest crash dump (last 24 h) so a blue screen can be read on the PC.
      $dmp = Get-ChildItem 'C:\Windows\Minidump\*.dmp' -ErrorAction SilentlyContinue | Sort-Object LastWriteTime -Descending | Select-Object -First 1
      if ($dmp -and $dmp.LastWriteTime -gt (Get-Date).AddDays(-1)) {
        try { Copy-Item $dmp.FullName (Join-Path $dir ('Render-' + $dmp.Name)) -Force -ErrorAction Stop; Write-Host ('Crash dump sent: ' + $dmp.Name) } catch { Write-Host ('Crash dump not sent: ' + $_.Exception.Message) }
      }
      # Live kernel reports (TDR watchdog dumps, last 24 h; needs administrator).
      Get-ChildItem 'C:\Windows\LiveKernelReports' -Recurse -Filter *.dmp -ErrorAction SilentlyContinue |
        Where-Object { $_.LastWriteTime -gt (Get-Date).AddDays(-1) } | Sort-Object LastWriteTime -Descending | Select-Object -First 2 |
        ForEach-Object { try { Copy-Item $_.FullName (Join-Path $dir ('Render-' + $_.Name)) -Force -ErrorAction Stop; Write-Host ('Live dump sent: ' + $_.Name) } catch { Write-Host ('Live dump not sent: ' + $_.Exception.Message) } }
      if (Test-Path $UmdLog) { Copy-Item $UmdLog (Join-Path $dir 'swrumd.log') -Force -ErrorAction SilentlyContinue }
      Get-ChildItem 'C:\Users\Public' -Filter 'd3dprobe_*.log' -ErrorAction SilentlyContinue | ForEach-Object { Copy-Item $_.FullName (Join-Path $dir ('dxvk-' + $_.Name)) -Force -ErrorAction SilentlyContinue }
      Get-ChildItem 'C:\Users\Public\swrdirect' -Filter '*.log' -ErrorAction SilentlyContinue | ForEach-Object { Copy-Item $_.FullName (Join-Path $dir ('dxvk-direct-' + $_.Name)) -Force -ErrorAction SilentlyContinue }
      Get-ChildItem 'C:\Users\Public' -Filter 'swgpu-*.txt' -ErrorAction SilentlyContinue | ForEach-Object { Copy-Item $_.FullName (Join-Path $dir $_.Name) -Force -ErrorAction SilentlyContinue }
      Get-ChildItem 'C:\Users\Public' -Filter 'swr-app-*.png' -ErrorAction SilentlyContinue | ForEach-Object { Copy-Item $_.FullName (Join-Path $dir $_.Name) -Force -ErrorAction SilentlyContinue }
      foreach ($n in 'WindowsTerminal', 'Notepad', 'mspaint') { Get-ChildItem 'C:\Users\Public' -Filter ($n + '_*.log') -ErrorAction SilentlyContinue | ForEach-Object { Copy-Item $_.FullName (Join-Path $dir ('dxvk-' + $_.Name)) -Force -ErrorAction SilentlyContinue } }
      if (Test-Path $IddDir) { Get-ChildItem $IddDir -ErrorAction SilentlyContinue | ForEach-Object { Copy-Item $_.FullName (Join-Path $dir ('swidd-' + $_.Name)) -Force -ErrorAction SilentlyContinue } }
      if (Test-Path $SeqFile) { Copy-Item $SeqFile (Join-Path $dir 'switchrender-seq.bin') -Force -ErrorAction SilentlyContinue }
      # 0.26.112: the GPU desktop (SwitchCenter switch) run log and state
      # 0.26.116: desktop.log and state.txt were sometimes missing (a copy that failed silently):
      # read them with sharing allowed, retry, and say why when it still fails
      foreach ($n in 'desktop.log', 'desktop-old.log', 'state.txt', 'gpu-check.txt') {
        $f = Join-Path 'C:\ProgramData\SwitchWOA\GpuDesktop' $n
        if (-not (Test-Path $f)) { continue }
        $err = ''
        for ($i = 0; $i -lt 5; $i++) {
          try {
            $fs = New-Object IO.FileStream($f, [IO.FileMode]::Open, [IO.FileAccess]::Read, ([IO.FileShare]::ReadWrite -bor [IO.FileShare]::Delete))
            try { $out = [IO.File]::Create((Join-Path $dir ('desk-' + $n))); try { $fs.CopyTo($out) } finally { $out.Close() } } finally { $fs.Close() }
            $err = ''; break
          } catch { $err = $_.Exception.Message; Start-Sleep -Milliseconds 300 }
        }
        if ($err) { Set-Content -Path (Join-Path $dir ('desk-' + $n + '.copy-error.txt')) -Value $err -Encoding ascii }
      }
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

  // ---------------- 0.22.5 (W8b1): display paths (QueryDisplayConfig) and "extend"
  [DllImport("user32.dll")] static extern int GetDisplayConfigBufferSizes(uint flags, out uint nPath, out uint nMode);
  [DllImport("user32.dll")] static extern int QueryDisplayConfig(uint flags, ref uint nPath, IntPtr paths, ref uint nMode, IntPtr modes, IntPtr topo);
  [DllImport("user32.dll")] static extern int SetDisplayConfig(uint nPath, IntPtr paths, uint nMode, IntPtr modes, uint flags);

  // One line per path whose target is available (QDC_ALL_PATHS), active ones first.
  public static string[] Paths() {
    uint np, nm;
    int st = GetDisplayConfigBufferSizes(1, out np, out nm);
    if (st != 0) return new string[] { "GetDisplayConfigBufferSizes error " + st };
    IntPtr p = Marshal.AllocHGlobal((int)np * 72), m = Marshal.AllocHGlobal((int)nm * 64);
    try {
      st = QueryDisplayConfig(1, ref np, p, ref nm, m, IntPtr.Zero);
      if (st != 0) return new string[] { "QueryDisplayConfig error " + st };
      System.Collections.Generic.List<string> act = new System.Collections.Generic.List<string>();
      System.Collections.Generic.List<string> avail = new System.Collections.Generic.List<string>();
      System.Collections.Generic.HashSet<string> seen = new System.Collections.Generic.HashSet<string>();
      for (int i = 0; i < np; i++) {
        long o = p.ToInt64() + i * 72;
        Func<int, int> R = k => Marshal.ReadInt32(new IntPtr(o + k));
        if (R(60) == 0) continue;   // target not available
        bool active = (R(68) & 1) != 0;
        string t = String.Format("target luid {0:X8}:{1:X8} id {2} tech {3}", R(24), R(20), R(28), R(36));
        string line = String.Format("{0} {1} <- source luid {2:X8}:{3:X8} id {4}", active ? "ACTIVE   " : "available", t, R(4), R(0), R(8));
        if (active) act.Add(line);
        else if (seen.Add(t)) avail.Add(line);
      }
      act.AddRange(avail);
      act.Insert(0, String.Format("{0} paths, {1} modes (QDC_ALL_PATHS)", np, nm));
      return act.ToArray();
    } finally { Marshal.FreeHGlobal(p); Marshal.FreeHGlobal(m); }
  }

  // SDC_APPLY | SDC_TOPOLOGY_EXTEND
  public static int Extend() { return SetDisplayConfig(0, IntPtr.Zero, 0, IntPtr.Zero, 0x80 | 0x04); }

  // ---------------- 0.26.11 (W8b3 speed): turn the IDD monitor (720x1280 with SwitchIdd
  // portrait=1) to landscape, so Windows composes it rotated and switchdisplay only copies.
  [StructLayout(LayoutKind.Sequential, CharSet = CharSet.Unicode)]
  public struct DISPLAY_DEVICE {
    public int cb;
    [MarshalAs(UnmanagedType.ByValTStr, SizeConst = 32)] public string DeviceName;
    [MarshalAs(UnmanagedType.ByValTStr, SizeConst = 128)] public string DeviceString;
    public int StateFlags;
    [MarshalAs(UnmanagedType.ByValTStr, SizeConst = 128)] public string DeviceID;
    [MarshalAs(UnmanagedType.ByValTStr, SizeConst = 128)] public string DeviceKey;
  }
  [StructLayout(LayoutKind.Sequential, CharSet = CharSet.Unicode)]
  public struct DEVMODE {
    [MarshalAs(UnmanagedType.ByValTStr, SizeConst = 32)] public string dmDeviceName;
    public short dmSpecVersion, dmDriverVersion, dmSize, dmDriverExtra;
    public int dmFields;
    public int dmPositionX, dmPositionY, dmDisplayOrientation, dmDisplayFixedOutput;
    public short dmColor, dmDuplex, dmYResolution, dmTTOption, dmCollate;
    [MarshalAs(UnmanagedType.ByValTStr, SizeConst = 32)] public string dmFormName;
    public short dmLogPixels;
    public int dmBitsPerPel, dmPelsWidth, dmPelsHeight, dmDisplayFlags, dmDisplayFrequency;
    public int dmICMMethod, dmICMIntent, dmMediaType, dmDitherType, dmReserved1, dmReserved2, dmPanningWidth, dmPanningHeight;
  }
  [DllImport("user32.dll", CharSet = CharSet.Unicode)] static extern bool EnumDisplayDevices(string dev, uint i, ref DISPLAY_DEVICE dd, uint flags);
  [DllImport("user32.dll", CharSet = CharSet.Unicode)] static extern bool EnumDisplaySettings(string dev, int mode, ref DEVMODE dm);
  [DllImport("user32.dll", CharSet = CharSet.Unicode)] static extern int ChangeDisplaySettingsEx(string dev, ref DEVMODE dm, IntPtr hwnd, uint flags, IntPtr param);

  // Orientation: 0 = DMDO_DEFAULT, 1 = 90, 2 = 180, 3 = 270. Returns a line for the log.
  public static string Orient(string match, int orientation) {
    for (uint i = 0; i < 32; i++) {
      DISPLAY_DEVICE dd = new DISPLAY_DEVICE(); dd.cb = Marshal.SizeOf(dd);
      if (!EnumDisplayDevices(null, i, ref dd, 0)) break;
      if (dd.DeviceString == null || dd.DeviceString.IndexOf(match, StringComparison.OrdinalIgnoreCase) < 0) continue;
      DEVMODE dm = new DEVMODE(); dm.dmSize = (short)Marshal.SizeOf(dm);
      if (!EnumDisplaySettings(dd.DeviceName, -1, ref dm)) return dd.DeviceName + ": EnumDisplaySettings failed";
      string before = String.Format("{0}x{1} orientation {2}", dm.dmPelsWidth, dm.dmPelsHeight, dm.dmDisplayOrientation);
      bool nowSide = (dm.dmDisplayOrientation & 1) != 0, wantSide = (orientation & 1) != 0;
      if (nowSide != wantSide) { int t = dm.dmPelsWidth; dm.dmPelsWidth = dm.dmPelsHeight; dm.dmPelsHeight = t; }
      dm.dmDisplayOrientation = orientation;
      dm.dmFields |= 0x80 | 0x80000 | 0x100000;   // DM_DISPLAYORIENTATION | DM_PELSWIDTH | DM_PELSHEIGHT
      int r = ChangeDisplaySettingsEx(dd.DeviceName, ref dm, IntPtr.Zero, 1 /* CDS_UPDATEREGISTRY */, IntPtr.Zero);
      return String.Format("{0} ({1}): {2} -> {3}x{4} orientation {5}: ChangeDisplaySettingsEx {6}", dd.DeviceName, dd.DeviceString,
                           before, dm.dmPelsWidth, dm.dmPelsHeight, orientation, r);
    }
    return "no display device matching '" + match + "'";
  }

  // ---------------- 0.26.111 (W8b3 touch): which screen each touch device is mapped to, and
  // the primary screen. The touch screen stays mapped to DISPLAY1 (switchdisplay's own output,
  // hidden while the IDD frames are on the panel), so taps land on the hidden screen.
  [StructLayout(LayoutKind.Sequential, CharSet = CharSet.Unicode)]
  public struct POINTER_DEVICE_INFO {
    public uint displayOrientation; public IntPtr device; public int pointerDeviceType; public IntPtr monitor;
    public uint startingCursorId; public ushort maxActiveContacts;
    [MarshalAs(UnmanagedType.ByValTStr, SizeConst = 520)] public string productString;
  }
  [StructLayout(LayoutKind.Sequential, CharSet = CharSet.Unicode)]
  public struct MONITORINFOEX {
    public int cbSize; public int l, t, r, b, wl, wt, wr, wb; public uint dwFlags;
    [MarshalAs(UnmanagedType.ByValTStr, SizeConst = 32)] public string szDevice;
  }
  [DllImport("user32.dll")] static extern bool GetPointerDevices(ref uint count, [In, Out] POINTER_DEVICE_INFO[] devs);
  [DllImport("user32.dll", CharSet = CharSet.Unicode)] static extern bool GetMonitorInfo(IntPtr hm, ref MONITORINFOEX mi);
  [DllImport("user32.dll", CharSet = CharSet.Unicode)] static extern uint GetRawInputDeviceInfo(IntPtr dev, uint cmd, System.Text.StringBuilder data, ref uint size);
  [DllImport("user32.dll", CharSet = CharSet.Unicode, EntryPoint = "ChangeDisplaySettingsExW")] static extern int ChangeDisplaySettingsApply(string dev, IntPtr dm, IntPtr hwnd, uint flags, IntPtr param);

  static POINTER_DEVICE_INFO[] PointerList() {
    uint n = 0;
    GetPointerDevices(ref n, null);
    if (n == 0) return new POINTER_DEVICE_INFO[0];
    POINTER_DEVICE_INFO[] d = new POINTER_DEVICE_INFO[n];
    if (!GetPointerDevices(ref n, d)) return new POINTER_DEVICE_INFO[0];
    return d;
  }
  static string MonitorName(IntPtr hm) {
    MONITORINFOEX mi = new MONITORINFOEX(); mi.cbSize = Marshal.SizeOf(mi);
    return GetMonitorInfo(hm, ref mi) ? String.Format("{0} ({1},{2} {3}x{4}{5})", mi.szDevice, mi.l, mi.t, mi.r - mi.l, mi.b - mi.t, (mi.dwFlags & 1) != 0 ? " primary" : "") : "monitor ?";
  }
  static string RawName(IntPtr dev) {
    uint size = 0;
    GetRawInputDeviceInfo(dev, 0x20000007, null, ref size);   // RIDI_DEVICENAME
    if (size == 0 || size > 4096) return "";
    System.Text.StringBuilder sb = new System.Text.StringBuilder((int)size + 1);
    uint r = GetRawInputDeviceInfo(dev, 0x20000007, sb, ref size);
    return (r != 0 && r != uint.MaxValue) ? sb.ToString() : "";
  }
  // One line per pointer device: type (3 = touch), the screen it is mapped to, its raw input name.
  public static string[] Pointers() {
    POINTER_DEVICE_INFO[] d = PointerList();
    if (d.Length == 0) return new string[] { "no pointer devices (GetPointerDevices)" };
    string[] r = new string[d.Length];
    for (int i = 0; i < d.Length; i++)
      r[i] = String.Format("type {0} contacts {1} orientation {2} -> {3}; {4}; {5}", d[i].pointerDeviceType, d[i].maxActiveContacts,
                           d[i].displayOrientation, MonitorName(d[i].monitor), d[i].productString, RawName(d[i].device));
    return r;
  }
  public static string[] TouchRawNames() {
    System.Collections.Generic.List<string> r = new System.Collections.Generic.List<string>();
    foreach (POINTER_DEVICE_INFO d in PointerList()) if (d.pointerDeviceType == 3) { string n = RawName(d.device); if (n.Length > 0) r.Add(n); }
    return r.ToArray();
  }
  // \\.\DISPLAYn of SwitchIdd's monitor ("" if none)
  public static string IddScreen() {
    for (uint i = 0; i < 32; i++) {
      DISPLAY_DEVICE dd = new DISPLAY_DEVICE(); dd.cb = Marshal.SizeOf(dd);
      if (!EnumDisplayDevices(null, i, ref dd, 0)) break;
      if ((dd.StateFlags & 1) != 0 && dd.DeviceString != null && dd.DeviceString.IndexOf("IddCx", StringComparison.OrdinalIgnoreCase) >= 0) return dd.DeviceName;
    }
    return "";
  }
  // The monitor's device interface path (\\?\DISPLAY#...#{e6f07b5f-...}), the form the
  // Wisp\Pen\Digimon map uses.
  public static string MonitorInterface(string screen) {
    DISPLAY_DEVICE dd = new DISPLAY_DEVICE(); dd.cb = Marshal.SizeOf(dd);
    return EnumDisplayDevices(screen, 0, ref dd, 1 /* EDD_GET_DEVICE_INTERFACE_NAME */) ? dd.DeviceID : "";
  }
  // 0.26.112: UTC seconds since 1601 when Windows started (SwitchIdd 0.1.29 computes the same).
  [DllImport("kernel32.dll")] static extern ulong GetTickCount64();
  public static ulong BootStamp() { return (ulong)(DateTime.UtcNow.ToFileTimeUtc() / 10000000L) - GetTickCount64() / 1000UL; }
  // Moves every screen so that 'screen' is at 0,0 and makes it the primary one.
  public static string SetPrimary(string screen) {
    DEVMODE t = new DEVMODE(); t.dmSize = (short)Marshal.SizeOf(t);
    if (!EnumDisplaySettings(screen, -1, ref t)) return screen + ": EnumDisplaySettings failed";
    int dx = t.dmPositionX, dy = t.dmPositionY;
    System.Text.StringBuilder log = new System.Text.StringBuilder();
    for (uint i = 0; i < 32; i++) {
      DISPLAY_DEVICE dd = new DISPLAY_DEVICE(); dd.cb = Marshal.SizeOf(dd);
      if (!EnumDisplayDevices(null, i, ref dd, 0)) break;
      if ((dd.StateFlags & 1) == 0) continue;   // not part of the desktop
      DEVMODE dm = new DEVMODE(); dm.dmSize = (short)Marshal.SizeOf(dm);
      if (!EnumDisplaySettings(dd.DeviceName, -1, ref dm)) continue;
      dm.dmPositionX -= dx; dm.dmPositionY -= dy;
      dm.dmFields = 0x20;   // DM_POSITION
      bool me = String.Equals(dd.DeviceName, screen, StringComparison.OrdinalIgnoreCase);
      uint fl = 1u | 0x10000000u | (me ? 0x10u : 0u);   // CDS_UPDATEREGISTRY | CDS_NORESET (| CDS_SET_PRIMARY)
      int r = ChangeDisplaySettingsEx(dd.DeviceName, ref dm, IntPtr.Zero, fl, IntPtr.Zero);
      log.AppendFormat("{0} -> {1},{2}{3} ({4}); ", dd.DeviceName, dm.dmPositionX, dm.dmPositionY, me ? " primary" : "", r);
    }
    log.AppendFormat("apply {0}", ChangeDisplaySettingsApply(null, IntPtr.Zero, IntPtr.Zero, 0, IntPtr.Zero));
    return log.ToString();
  }
}
'@

# 0.26.113: Get-PnpDevice takes seconds on the Switch; the GPU desktop reads the Enum key instead.
function Find-EnumDevice([string]$Enum, [string]$HwIdWant) {
  $r = @()
  foreach ($c in @(Get-ChildItem -Path ('HKLM:\SYSTEM\CurrentControlSet\Enum\' + $Enum) -ErrorAction SilentlyContinue)) {
    foreach ($i in @(Get-ChildItem -Path $c.PSPath -ErrorAction SilentlyContinue)) {
      $h = $i.GetValue('HardwareID')
      if ($h -and (@($h) -contains $HwIdWant)) { $r += [pscustomobject]@{ InstanceId = ($Enum + '\' + $c.PSChildName + '\' + $i.PSChildName); Status = '?' } }
    }
  }
  return $r
}
function Get-RenderDevices {
  if ($script:FastPnp) { return @(Find-EnumDevice 'ROOT' $HwId) }
  @(Get-PnpDevice -ErrorAction SilentlyContinue | Where-Object {
    $_.HardwareID -and (@($_.HardwareID) -contains $HwId)
  })
}

# 0.6.2: Windows resets the GPU (TDR) when a job takes longer than TdrDelay
# (2 s by default) and that reset blue-screens with switchrender. The first job
# can wait seconds for the GPU to wake, and switchgpu recovers its own hangs in
# about 3 s, so give Windows 10 s. Read at boot only. Returns $true if changed.
$GfxKey = 'HKLM:\SYSTEM\CurrentControlSet\Control\GraphicsDrivers'
function Set-TdrDelay {
  $changed = $false
  $cur = Get-ItemProperty -Path $GfxKey -ErrorAction SilentlyContinue
  foreach ($pair in @(@('TdrDelay', 10), @('TdrDdiDelay', 20))) {
    $now = $cur.($pair[0])
    if ($null -eq $now -or [int]$now -lt $pair[1]) {
      Set-ItemProperty -Path $GfxKey -Name $pair[0] -Value $pair[1] -Type DWord
      Log ("{0}: {1} -> {2}" -f $pair[0], $(if ($null -eq $now) { 'not set' } else { $now }), $pair[1])
      $changed = $true
    }
  }
  return $changed
}

# One line of autoflags.txt (next to this script) per call: flag file names separated by spaces,
# '-' = none. The counter in swgpu-autorun.txt is reset when autoflags.txt changes.
function Get-AutoFlags {
  $script:AutoRunIdx = 0
  $af = Join-Path $PSScriptRoot 'autoflags.txt'
  if (-not (Test-Path $af)) { return }
  $lines = @(Get-Content $af | ForEach-Object { $_.Trim() } | Where-Object { $_ })
  $stamp = [string](Get-Item $af).LastWriteTimeUtc.Ticks
  $cf = 'C:\Users\Public\swgpu-autorun.txt'
  $prev = if (Test-Path $cf) { (Get-Content $cf -TotalCount 1) -split ' ' } else { @('', '-1') }
  $script:AutoRunIdx = if ($prev[0] -eq $stamp) { [int]$prev[1] + 1 } else { 0 }
  Set-Content -Path $cf -Value ($stamp + ' ' + $script:AutoRunIdx) -Encoding ascii
  if ($lines.Count) {
    $tok = @($lines[$script:AutoRunIdx % $lines.Count] -split '\s+')
    if ($tok -contains 'gpu-oldwait') { $script:GpuOldWait = $true }   # (switchgpu 0.23.11 H3WaitUs = 0)
    if ($tok -contains 'cpu-fixed') { $script:CpuFixed = $true }   # PanelQuick only
    if ($tok -contains 'touch-map') { $script:TouchMap = $true }   # 0.26.111: touch to the IDD screen
    if ($tok -contains 'idd-primary') { $script:IddPrimary = $true }   # 0.26.111: the IDD screen is the main one
    $tok | Where-Object { $_ -match '^(swrumd|swidd)-[a-z0-9-]+\.txt$' }
  }
}

# 2026-12-16 (W8b3 speed): CPU clock during the speed test. switchcpu 1.0.0.5+ can change the clock
# with the load; 'cpu-fixed' in autoflags.txt holds the standard profile (the one Windows boots with)
# for one PanelQuick run. The state from before the run is put back.
$script:CpuFixed = $false
$script:GpuOldWait = $false
$script:CpuPrev = $null
function Initialize-CpuApi {
  if ('SwoaCpu' -as [type]) { return }
  Add-Type -TypeDefinition @'
using System;
using System.Collections.Generic;
using System.Runtime.InteropServices;
using System.Threading;
using Microsoft.Win32.SafeHandles;
public static class SwoaCpu {
  [DllImport("kernel32.dll", SetLastError = true, CharSet = CharSet.Unicode)]
  static extern SafeFileHandle CreateFile(string n, uint a, uint s, IntPtr sa, uint d, uint f, IntPtr t);
  [DllImport("kernel32.dll", SetLastError = true)]
  static extern bool DeviceIoControl(SafeFileHandle h, uint c, byte[] i, int il, byte[] o, int ol, out int r, IntPtr ov);
  static byte[] Call(uint code, byte[] input, int outLen) {
    using (SafeFileHandle h = CreateFile(@"\\.\SwitchCpu", 0xC0000000, 3, IntPtr.Zero, 3, 0, IntPtr.Zero)) {
      if (h.IsInvalid) throw new System.ComponentModel.Win32Exception(Marshal.GetLastWin32Error());
      byte[] o = new byte[outLen]; int r;
      if (!DeviceIoControl(h, code, input, input == null ? 0 : input.Length, o, outLen, out r, IntPtr.Zero))
        throw new System.ComponentModel.Win32Exception(Marshal.GetLastWin32Error());
      return o;
    }
  }
  // 1 kHz, 3 active, 4 requested, 5 throttled, 6 SoC C, 10 switches, 12 auto, 13 auto max, 14 load max, 15 load avg
  public static int[] Status() {
    byte[] b = Call(0x00226000, null, 64); int[] v = new int[16];
    for (int i = 0; i < 16; i++) v[i] = BitConverter.ToInt32(b, i * 4);
    return v;
  }
  public static int DefaultProfile() {
    byte[] b = Call(0x00226004, null, 100); int n = BitConverter.ToInt32(b, 0);
    for (int i = 0; i < n && i < 8; i++) if ((BitConverter.ToInt32(b, 4 + i * 12 + 8) & 2) != 0) return i;
    return -1;
  }
  public static void Fix(int p) { Call(0x0022A008, BitConverter.GetBytes(p), 0); }
  public static void Auto(int max) {
    byte[] b = new byte[8]; b[0] = 1; BitConverter.GetBytes(max).CopyTo(b, 4); Call(0x0022A00C, b, 0);
  }
  static Thread th; static volatile bool stop; static string result = "";
  static void Loop() {
    SortedDictionary<int, int> h = new SortedDictionary<int, int>();
    int n = 0, err = 0, thr = 0, tmax = 0, sw0 = -1, sw1 = 0, au = 0; long sum = 0, lm = 0, la = 0;
    while (!stop) {
      try {
        int[] s = Status();
        n++; sum += s[1]; lm += s[14]; la += s[15]; au += s[12] != 0 ? 1 : 0; thr += s[5] != 0 ? 1 : 0;
        if (s[6] > tmax) tmax = s[6];
        if (sw0 < 0) sw0 = s[10]; sw1 = s[10];
        int c; h.TryGetValue(s[1], out c); h[s[1]] = c + 1;
      } catch (Exception) { err++; }
      Thread.Sleep(250);
    }
    if (n == 0) { result = "no samples, " + err + " errors"; return; }
    string t = "";
    foreach (KeyValuePair<int, int> k in h) t += string.Format(" {0} MHz {1} %", k.Key / 1000, k.Value * 100 / n);
    result = string.Format("avg {0} MHz,{1}; auto {2} %, switches {3}, busiest core {4} %, all cores {5} %, SoC max {6} C, throttled {7} % ({8} samples, {9} errors)",
      sum / n / 1000, t, au * 100 / n, sw1 - sw0, lm / n, la / n, tmax, thr * 100 / n, n, err);
  }
  public static void Start() { stop = false; result = ""; th = new Thread(Loop); th.IsBackground = true; th.Start(); }
  public static string Stop() { if (th == null) return ""; stop = true; th.Join(3000); th = null; return result; }
}
'@
}
function Set-CpuForTest {
  try {
    Initialize-CpuApi
    $s = [SwoaCpu]::Status()
    Sum ("W8B3 CPU: before: {0} MHz, auto {1} (max profile {2}), requested profile {3}, SoC {4} C" -f [int]($s[1] / 1000), $s[12], $s[13], $s[4], $s[6])
    if ($script:CpuFixed) {
      $def = [SwoaCpu]::DefaultProfile()
      if ($def -lt 0) { Sum 'W8B3 CPU: no standard profile, clock left alone'; return }
      $script:CpuPrev = $s
      [SwoaCpu]::Fix($def)
      $n = [SwoaCpu]::Status()
      Sum ("W8B3 CPU: FIXED at the standard profile {0}: {1} MHz" -f $def, [int]($n[1] / 1000))
    }
  } catch { Sum ('W8B3 CPU: ' + $_.Exception.Message) }
}
function Restore-Cpu {
  $s = $script:CpuPrev
  if ($null -eq $s) { return }
  try {
    [SwoaCpu]::Fix($s[4])
    if ($s[12] -ne 0) { [SwoaCpu]::Auto($s[13]) }
    $n = [SwoaCpu]::Status()
    Sum ("W8B3 CPU: restored: auto {0} (max profile {1}), requested profile {2}" -f $n[12], $n[13], $n[4])
    $script:CpuPrev = $null
  } catch { Sum ('W8B3 CPU: restore failed: ' + $_.Exception.Message) }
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
    if ($null -ne $p.CntSubmit) { Sum ("submits {0} (virtual {4}), completions {1}, paging {2}, sync fallbacks {3}" -f $p.CntSubmit, $p.CntComplete, $p.CntPaging, $p.CntSyncFail, $p.CntSubmitVirt) }
    if ($null -ne $p.PtSegSize) { Sum ("page-table segment {0} MB at 0x{1:X}{2:X8}, SegMode {3}" -f ([int64]$p.PtSegSize / 1MB), $p.PtSegPaHi, ([uint32]([int64]$p.PtSegPaLo -band 0xFFFFFFFF)), $p.SegModeUsed) }
    if ($null -ne $p.CntUpdatePt) { Sum ("GpuMmu: processes {0}, root size asked {1}, root set {2} (entries {3}), page table updates {4}, entries written {5}, TLB flushes {6}, levels asked 0x{7:X}" -f $p.CntCreateProcess, $p.CntRootSize, $p.CntSetRoot, $p.RootNumEntries, $p.CntUpdatePt, $p.CntPteWritten, $p.CntFlushTlb, $p.LevelMask) }
  } else { Log '  (no Parameters key yet: the driver has not run)' }
  Log ''
  Log '--- WDDM adapters (D3DKMTEnumAdapters2)'
  $found = $false
  foreach ($l in [SwoaRender]::Adapters()) {
    Log "  $l"
    if ($l -match 'SWITCHRENDER') { $found = $true; Sum "adapter: $l" }
  }
  $likely = $false
  $wddm2 = $false
  foreach ($l in [SwoaRender]::Adapters()) {
    if ($l -match 'sources 0 type Render wddm (1300|2000)') { $likely = $true }
    if ($l -match 'wddm 2000' -and $l -match 'SWITCHRENDER') { $wddm2 = $true }
  }
  if ($found) { Sum ('W4 RENDER RESULT PASS (switchrender is a WDDM adapter' + $(if ($wddm2) { ', WDDM 2.0)' } else { ', WDDM 1.3)' })) }
  elseif ($likely) { Sum 'W4 RENDER RESULT PASS? (a render-only adapter is listed, but the escape did not answer)' }
  else { Sum 'W4 RENDER RESULT FAIL (no switchrender adapter in D3DKMTEnumAdapters2)' }
  Log ''
  Log '--- call order saved on disk (survives a blue screen)'
  Show-SeqFile
  Log ''
  $g = Get-ItemProperty -Path $GfxKey -ErrorAction SilentlyContinue
  Log ("TDR wait: TdrDelay {0}, TdrDdiDelay {1} (Windows default 2 / 5 s)" -f $g.TdrDelay, $g.TdrDdiDelay)
  Log '--- blue screens (last 24 h)'
  $bc = @(Get-WinEvent -FilterHashtable @{ LogName = 'System'; Id = 1001; StartTime = (Get-Date).AddDays(-1) } -ErrorAction SilentlyContinue | Where-Object { $_.ProviderName -match 'WER-SystemErrorReporting|BugCheck' })
  foreach ($e in $bc) { Sum ("bugcheck {0:HH:mm:ss}: {1}" -f $e.TimeCreated, (($e.Message -replace '\s+', ' ') -replace '^(.{0,260}).*$', '$1')) }
  $dl = @(Get-ChildItem 'C:\Windows\Minidump\*.dmp' -ErrorAction SilentlyContinue | Sort-Object LastWriteTime -Descending | Select-Object -First 3)
  foreach ($d in $dl) { Log ("  minidump {0} {1:yyyy-MM-dd HH:mm:ss} {2} bytes" -f $d.Name, $d.LastWriteTime, $d.Length) }
  if ($bc.Count -eq 0) { Log '  (none)' }
  # Kernel-Power 41 keeps the stop code and its 4 parameters even when no dump is written.
  $kp = @(Get-WinEvent -FilterHashtable @{ LogName = 'System'; ProviderName = 'Microsoft-Windows-Kernel-Power'; Id = 41; StartTime = (Get-Date).AddDays(-1) } -ErrorAction SilentlyContinue)
  foreach ($e in $kp) {
    $p = $e.Properties
    if ($p.Count -ge 5 -and [uint64]$p[0].Value -ne 0) {
      Sum ("stop code {0:HH:mm:ss}: 0x{1:X} (0x{2:X}, 0x{3:X}, 0x{4:X}, 0x{5:X})" -f $e.TimeCreated, [uint64]$p[0].Value, [uint64]$p[1].Value, [uint64]$p[2].Value, [uint64]$p[3].Value, [uint64]$p[4].Value)
    }
  }
  $lk = @(Get-ChildItem 'C:\Windows\LiveKernelReports' -Recurse -File -ErrorAction SilentlyContinue | Where-Object { $_.LastWriteTime -gt (Get-Date).AddDays(-1) })
  foreach ($f in $lk) { Log ("  live kernel report: {0} {1:HH:mm:ss} {2} bytes" -f $f.FullName, $f.LastWriteTime, $f.Length) }
  $cc = Get-ItemProperty 'HKLM:\SYSTEM\CurrentControlSet\Control\CrashControl' -ErrorAction SilentlyContinue
  if ($cc) { Log ("  crash dump setting: CrashDumpEnabled {0}, MinidumpDir {1}, AutoReboot {2}" -f $cc.CrashDumpEnabled, $cc.MinidumpDir, $cc.AutoReboot) }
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
  'RecTopology', 'GetScanLine', 'ControlInterrupt', 'VidPnHWCaps', 'StopAndRelease',
  'CreateProcess', 'DestroyProcess', 'SetRootPageTable', 'GetRootPageTableSize', 'CalibrateGpuClock', 'SetStablePowerState', 'ret', 'QueryDependentEngineGroup', 'QueryEngineStatus', 'ResetEngine', 'CancelCommand', 'SurpriseRemoval')
$QaiNames = @{ 0 = 'UMDRIVERPRIVATE'; 1 = 'DRIVERCAPS'; 2 = 'QUERYSEGMENT'; 4 = 'QUERYSEGMENT2'; 5 = 'QUERYSEGMENT3';
  6 = 'NUMPOWERCOMPONENTS'; 7 = 'POWERCOMPONENTINFO'; 8 = 'PREFERREDGPUNODE'; 9 = 'PSTATEINFO';
  10 = 'HISTORYBUFFERPRECISION'; 11 = 'QUERYSEGMENT4'; 12 = 'SEGMENTMEMORYSTATE'; 13 = 'GPUMMUCAPS';
  14 = 'PAGETABLELEVELDESC'; 15 = 'PHYSICALADAPTERCAPS'; 16 = 'DISPLAYCAPSEXT'; 47 = '64BITONLYCAPS' }

function Format-Seq([byte[]]$Bytes) {
  # Names with repeats folded: "Paging x37".
  $out = New-Object System.Collections.Generic.List[string]
  $prev = $null; $run = 0
  foreach ($b in $Bytes) {
    if ($b -ge 0x80) { $t = $b - 0x80; $n = $QaiNames[[int]$t]; if (-not $n) { $n = "$t" }; $n = "QAI:$n" }
    elseif ($b -lt $DdiNames.Count) { $n = $DdiNames[$b] } else { $n = "id$b" }
    if ($n -eq $prev) { $run++; continue }
    if ($null -ne $prev) { $out.Add($(if ($run -gt 1) { "$prev x$run" } else { $prev })) }
    $prev = $n; $run = 1
  }
  if ($null -ne $prev) { $out.Add($(if ($run -gt 1) { "$prev x$run" } else { $prev })) }
  return ($out -join ' > ')
}

function Show-Seq {
  $p = Get-ItemProperty -Path $Key -ErrorAction SilentlyContinue
  if ($null -eq $p -or $null -eq $p.Seq) { Sum 'call order: (none recorded)'; return }
  Sum ("call order ({0} calls): {1}" -f $p.SeqCount, (Format-Seq ([byte[]]$p.Seq)))
}

function Show-SeqFile {
  # Written through to disk by the driver (0.3.1+), so it survives a blue screen.
  if (-not (Test-Path $SeqFile)) { Log '  (no switchrender-seq.bin)'; return }
  $raw = [IO.File]::ReadAllBytes($SeqFile)
  if ($raw.Length -lt 8) { Log '  (switchrender-seq.bin too short)'; return }
  $ver = [BitConverter]::ToUInt32($raw, 0); $n = [BitConverter]::ToUInt32($raw, 4)
  $body = $raw[8..([Math]::Min($raw.Length, 8 + $n) - 1)]
  Sum ("call order on disk (driver 0x{0:X}, {1} calls, {2:yyyy-MM-dd HH:mm:ss}): {3}" -f $ver, $n, (Get-Item $SeqFile).LastWriteTime, (Format-Seq ([byte[]]$body)))
}
function Restart-Render([string]$Id) {
  foreach ($n in 'Seq', 'SeqCount', 'QaiLastType', 'QaiLastStatus', 'CapsModeUsed', 'CtxModeUsed', 'SegModeUsed', 'QiList', 'CtxFlags', 'DevFlags', 'LevelMask') { Remove-ItemProperty -Path $Key -Name $n -ErrorAction SilentlyContinue }
  (& $Pnputil /disable-device $Id 2>&1) | Out-Null
  Start-Sleep -Seconds 2
  Set-ItemProperty -Path $Key -Name LoadsLeft -Value 1 -Type DWord
  (& $Pnputil /enable-device $Id 2>&1) | Out-Null
  Start-Sleep -Seconds 10
  $st = (Get-PnpDevice -InstanceId $Id -ErrorAction SilentlyContinue).Status
  $prob = Get-Problem $Id
  $listed = @([SwoaRender]::Adapters() | Where-Object { $_ -match 'SWITCHRENDER|sources 0 type Render wddm (1[23]00|2000)' })
  $p = Get-ItemProperty -Path $Key -ErrorAction SilentlyContinue
  $seq = if ($p -and $p.Seq) { [byte[]]$p.Seq } else { @() }
  $seg = @($seq | Where-Object { $_ -eq 0x82 -or $_ -eq 0x85 -or $_ -eq 0x8B }).Count -gt 0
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
  # Warnings, errors and id 494 (dxgkrnl's text messages, logged at level 0), filtered natively (reading every event took minutes on the Switch).
  $bad = @(Get-WinEvent -Path $Etl -Oldest -FilterXPath '*[System[(Level>0 and Level<=3) or EventID=494]]' -MaxEvents 50 -ErrorAction SilentlyContinue)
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
  Set-ItemProperty -Path $Key -Name CapsMode -Value 0 -Type DWord
  Set-ItemProperty -Path $Key -Name CtxMode -Value 0 -Type DWord
  # SegMode: bit0 add an aperture segment, bit1 allocations may use the page-table
  # segment, bit2 page-table segment without PopulatedFromSystemMemory
  # 0.3.0: PtMode 0 only (PtMode 1, the contiguous page-table segment, crashed in 0.2.2)
  Set-ItemProperty -Path $Key -Name PtMode -Value 0 -Type DWord
  $variants = @(0, 1)
  $first = $true
  $win = $null
  foreach ($v in $variants) {
    Set-ItemProperty -Path $Key -Name SegMode -Value $v -Type DWord
    $etl = $null
    if ($first) { $etl = Start-DxgEtw }
    $r = Restart-Render $id
    $tag = if ($r.Listed) { '  <== LISTED' } elseif ($r.Segments) { '  <== got to QUERYSEGMENT' } else { '' }
    Sum ("probe SegMode {0}: status {1} problem {2} stopped {3}{4}" -f $v, $r.Status, $r.Problem, $r.Stopped, $tag)
    if ($first) {
      Show-Seq
      Show-Qi
      Stop-DxgEtw $etl
      $first = $false
    }
    if ($r.Listed) { $win = $v; Show-Seq; break }
  }
  if ($null -ne $win) { Sum ("W4 PROBE RESULT: SegMode {0} is listed (left set)" -f $win) }
  else {
    Set-ItemProperty -Path $Key -Name SegMode -Value 0 -Type DWord
    Sum 'W4 PROBE RESULT: no SegMode variant was listed (setting back to 0)'
  }
}

function Invoke-Kmt([string[]]$KmtArgs = @('-v'), [string]$Label = 'kmt') {
  $exe = Join-Path $Here 'kmttest.exe'
  if (-not (Test-Path $exe)) { Sum 'kmttest.exe is missing from the kit'; return $null }
  Log ''
  Log ('--- kmttest.exe ' + ($KmtArgs -join ' '))
  $out = & $exe @KmtArgs 2>&1
  $code = $LASTEXITCODE
  $text = @()
  foreach ($l in $out) { Log "  $l"; $text += "$l"; if ("$l" -match 'RESULT|FAIL|TDR reset seen|self reset seen|Windows reset the adapter') { $Summary.Add("${Label}: $l") } }
  Sum ("{0}: kmttest exit code {1}" -f $Label, $code)
  return ($text -join "`n")
}

function Show-TdrEvents {
  Log ''
  Log '--- display driver resets (System log, last 30 minutes)'
  $since = (Get-Date).AddMinutes(-30)
  try {
    $ev = Get-WinEvent -FilterHashtable @{ LogName = 'System'; StartTime = $since } -ErrorAction Stop |
      Where-Object { $_.ProviderName -match 'Display|dxgkrnl' -or $_.Id -eq 4101 }
    foreach ($e in $ev) { Log ("  {0:HH:mm:ss} {1} id={2} {3}" -f $e.TimeCreated, $e.ProviderName, $e.Id, (($e.Message -split "`n")[0])) }
    if (-not $ev) { Log '  (none)' }
  } catch { Log "  (none: $($_.Exception.Message))" }
  $lkr = 'C:\Windows\LiveKernelReports'
  if (Test-Path $lkr) {
    Get-ChildItem $lkr -Recurse -File -ErrorAction SilentlyContinue | Where-Object { $_.LastWriteTime -gt $since } |
      ForEach-Object { Log ("  live kernel report: {0} {1} bytes" -f $_.FullName, $_.Length) }
  }
}

function Invoke-D3D {
  $exe = Join-Path $Here 'd3dprobe.exe'
  if (-not (Test-Path $exe)) { Sum 'd3dprobe.exe is missing from the kit'; return }
  $umd = Join-Path $Sys 'swrumd.dll'
  if (Test-Path $umd) { Log ('swrumd.dll in System32: ' + (Get-Item $umd).Length + ' bytes, ' + (Get-Item $umd).LastWriteTime) }
  else { Sum 'swrumd.dll is NOT in System32 (run Install.cmd with the 0.7.0 kit)' }
  # 0.8.3: the GPU itself (switchgpu). DXVK/NVK and switchrender both need it awake.
  $gk = 'HKLM:\SYSTEM\CurrentControlSet\Services\switchgpu\Parameters'
  $g = Get-ItemProperty -LiteralPath $gk -ErrorAction SilentlyContinue
  if ($g) {
    Sum ('switchgpu: AutoResident {0}; boot guard tripped {1}; pending {2}; E1Result 0x{3:X8}; resident active {4}; GpcKhz {5}; version 0x{6:X}' -f $g.AutoResident, $g.AutoResidentGuardTripped, $g.AutoResidentPending, [uint32]$g.E1Result, $g.B3eResidentActive, $g.GpcKhz, [uint32]$g.Version)
    if ($g.AutoResident -ne 1) { Sum 'GPU CHECK: AutoResident is off, the GPU does not start (run F3On.cmd in the gpu kit, restart Windows, then Install.cmd here)' }
  } else { Sum 'switchgpu: no Parameters key (switchgpu not installed?)' }
  $dxDir = Join-Path $Sys 'swrdxvk'
  foreach ($f in 'swr_d3d11.dll', 'swr_dxgi.dll', 'vulkan-1.dll', 'vulkan_nouveau.dll', 'nouveau_icd.json') {
    $p = Join-Path $dxDir $f
    if (Test-Path $p) { Log ('swrdxvk\' + $f + ': ' + (Get-Item $p).Length + ' bytes') } else { Sum ('swrdxvk\' + $f + ' is NOT installed (run Install.cmd with the 0.8.0 kit)') }
  }
  Remove-Item $UmdLog -Force -ErrorAction SilentlyContinue
  Get-ChildItem 'C:\Users\Public' -Filter 'd3dprobe_*.log' -ErrorAction SilentlyContinue | Remove-Item -Force -ErrorAction SilentlyContinue
  Get-ChildItem 'C:\Users\Public\swrdirect' -Filter '*.log' -ErrorAction SilentlyContinue | Remove-Item -Force -ErrorAction SilentlyContinue
  Remove-Item 'C:\Users\Public\swgpu-*.txt' -Force -ErrorAction SilentlyContinue
  # 0.8.2: DXVK + NVK called directly first (no D3D runtime, no swrumd.dll), for comparison.
  Log ''
  Log '--- d3dprobe.exe -dxvk (direct)'
  $dout = & $exe -dxvk 2>&1
  $dcode = $LASTEXITCODE
  foreach ($l in $dout) { Log "  $l"; if ("$l" -match 'RESULT|D3D11CreateDevice|vk_error|error') { $Summary.Add("direct: $l") } }
  Sum ("direct: d3dprobe -dxvk exit code {0}" -f $dcode)
  $dtxt = ($dout | ForEach-Object { "$_" }) -join "`n"
  if ($dtxt -match 'D3D READBACK RESULT PASS') { Sum 'W6D DIRECT RESULT PASS (DXVK + NVK alone clear and read back correctly)' }
  elseif ($dtxt -match 'DIRECT DXVK RESULT: device created') { Sum 'W6D DIRECT RESULT PARTIAL (DXVK device created alone, readback wrong)' }
  else { Sum 'W6D DIRECT RESULT FAIL (DXVK + NVK alone made no device either)' }
  if ($dtxt -match 'D3D TRIANGLE RESULT PASS') { Sum 'W6E DIRECT TRIANGLE RESULT PASS (DXVK + NVK alone drew the triangle)' } else { Sum 'W6E DIRECT TRIANGLE RESULT FAIL' }
  if ($dtxt -match 'D3D TEXDEPTH RESULT PASS') { Sum 'W6F DIRECT TEXDEPTH RESULT PASS (DXVK + NVK alone)' } else { Sum 'W6F DIRECT TEXDEPTH RESULT FAIL' }
  if ($dtxt -match 'D3D COMPUTE RESULT PASS') { Sum 'W6G DIRECT COMPUTE RESULT PASS (DXVK + NVK alone)' } else { Sum 'W6G DIRECT COMPUTE RESULT FAIL' }
  foreach ($dl in @(Get-ChildItem 'C:\Users\Public\swrdirect' -Filter '*.log' -ErrorAction SilentlyContinue)) {
    Log ''
    Log ('--- DXVK log (direct) ' + $dl.FullName)
    foreach ($l in @(Get-Content $dl.FullName -TotalCount 60)) { Log "  $l"; if ($l -match '^err:') { $Summary.Add("dxvk direct: $l") } }
  }
  Log ''
  Log '--- d3dprobe.exe'
  $out = & $exe -work 2>&1
  $code = $LASTEXITCODE
  foreach ($l in $out) { Log "  $l"; if ("$l" -match 'RESULT|D3D11CreateDevice|w6f .*(hr=0x[89A-F]|magenta|query)|w6g .*(hr=0x[89A-F]|wrong|green|mip|parts)|w7g |w8a ') { $Summary.Add("d3d: $l") } }
  Sum ("d3d: d3dprobe exit code {0}" -f $code)
  $txt = ($out | ForEach-Object { "$_" }) -join "`n"
  if ($txt -match 'D3D WORK RESULT: texture') { Sum 'W6C DEVICE RESULT PASS (the D3D11 device was created and texture, view, clear and flush reached swrumd.dll)' }
  elseif ($txt -match 'D3D11CreateDevice\(adapter \d+\): hr=0x\w+ OK') { Sum 'W6C DEVICE RESULT PARTIAL (device created, the work steps did not finish)' }
  else { Sum 'W6C DEVICE RESULT FAIL (no D3D11 device; see swrumd.log below)' }
  if ($txt -match 'D3D READBACK RESULT PASS') { Sum 'W6D READBACK RESULT PASS (DXVK + NVK cleared the texture on the GPU and Map read it back)' }
  elseif ($txt -match 'wrong pixels \d+') { Sum 'W6D READBACK RESULT FAIL (pixels came back but were wrong)' }
  else { Sum 'W6D READBACK RESULT FAIL (no pixels read back; see swrumd.log and the DXVK logs below)' }
  if ($txt -match 'D3D TRIANGLE RESULT PASS') { Sum 'W6E TRIANGLE RESULT PASS (shaders, input layout and draw went through swrumd.dll to DXVK + NVK; green triangle read back)' }
  elseif ($txt -match 'D3D TRIANGLE RESULT FAIL \(wrong') { Sum 'W6E TRIANGLE RESULT FAIL (drawn, wrong pixels)' }
  else { Sum 'W6E TRIANGLE RESULT FAIL (not drawn; see swrumd.log: bridge lines and stub calls)' }
  if ($txt -match 'D3D TEXDEPTH RESULT PASS') { Sum 'W6F TEXDEPTH RESULT PASS (texture, depth buffer, scissor, constant buffers and event query through swrumd.dll)' }
  elseif ($txt -match 'D3D TEXDEPTH RESULT FAIL [(]wrong') { Sum 'W6F TEXDEPTH RESULT FAIL (drawn, wrong pixels)' }
  else { Sum 'W6F TEXDEPTH RESULT FAIL (not drawn; see the w6f lines and swrumd.log)' }
  if ($txt -match 'D3D COMPUTE RESULT PASS') { Sum 'W6G COMPUTE RESULT PASS (compute, UAVs, tessellation, indirect draw and GenMips through swrumd.dll)' }
  elseif ($txt -match 'D3D COMPUTE RESULT FAIL [(]wrong') { Sum 'W6G COMPUTE RESULT FAIL (ran, wrong results; see the w6g parts line)' }
  else { Sum 'W6G COMPUTE RESULT FAIL (not run; see the w6g lines and swrumd.log)' }
  # 0.20.0 (W7g): the calls Terminal / Notepad / Paint made in W7f.
  if ($txt -match 'D3D W7G RESULT PASS') { Sum 'W7G CALLS RESULT PASS (ClearView, Discard, SO targets, offer/reclaim, shared texture opened on the same and a second device)' }
  elseif ($txt -match 'D3D W7G RESULT FAIL') { Sum ('W7G CALLS RESULT FAIL (' + ([regex]::Match($txt, 'D3D W7G RESULT FAIL \(([^)]*)\)').Groups[1].Value) + '; see the w7g lines)') }
  else { Sum 'W7G CALLS RESULT FAIL (not run; see the w7g lines and swrumd.log)' }
  # 0.21.0 (W8a): a shared texture's contents on a second device and in another process (switchgpu 0.23.0 tokens).
  if ($txt -match 'D3D W8A RESULT PASS') { Sum 'W8A SHARE RESULT PASS (the green shared texture is seen by a second device and by another process)' }
  elseif ($txt -match 'D3D W8A RESULT FAIL') { Sum ('W8A SHARE RESULT FAIL (' + ([regex]::Match($txt, 'D3D W8A RESULT FAIL \(([^)]*)\)').Groups[1].Value) + '; see the w8a lines; needs switchgpu 0.23.0)') }
  else { Sum 'W8A SHARE RESULT FAIL (not run; see the w8a lines and swrumd.log)' }
  # 0.13.0 (W7b): d3dh6w -blt = blt-model swap chain, shown by the UMD's CPU present.
  # 0.12.0 (W7a): the H6 tests through the D3D11 runtime + swrumd.dll (-swr = switchrender adapter).
  # d3dh6 draws offscreen and reads back; d3dh6w presents a swap chain in a window and then reads
  # its window back from the screen ("H6W SCREEN ... VISIBLE" = the frames really reached the screen).
  $h6 = @(
    @{ Exe = 'd3dh6.exe'; Args = '-swr'; Tag = 'W7A H6 OFFSCREEN'; Ok = 'H6 RESULT PASS' },
    @{ Exe = 'd3dh6w.exe'; Args = '-swr'; Tag = 'W7C H6W FLIP WINDOW'; Ok = 'H6W RESULT PASS' },
    @{ Exe = 'd3dh6w.exe'; Args = '-swr -blt'; Tag = 'W7B H6W BLT WINDOW'; Ok = 'H6W RESULT PASS' }
  )
  foreach ($h in $h6) {
    $p = Join-Path $Here $h.Exe
    Log ''
    Log ('--- ' + $h.Exe + ' ' + $h.Args)
    if (-not (Test-Path $p)) { Sum ($h.Tag + ' RESULT FAIL (' + $h.Exe + ' missing from the kit)'); continue }
    $o = Join-Path $env:TEMP ($h.Exe + '.out.txt')
    Remove-Item $o, ($o + '.err') -Force -ErrorAction SilentlyContinue
    $pr = Start-Process -FilePath $p -ArgumentList $h.Args -WorkingDirectory $Here -RedirectStandardOutput $o -RedirectStandardError ($o + '.err') -PassThru
    $killed = $false
    if (-not $pr.WaitForExit(90000)) { try { $pr.Kill() } catch { }; $killed = $true }
    $lines = @(Get-Content $o -ErrorAction SilentlyContinue) + @(Get-Content ($o + '.err') -ErrorAction SilentlyContinue)
    foreach ($l in $lines) { Log "  $l"; if ("$l" -match 'RESULT|SCREEN|failed|adapter|fps|not on the screen') { $Summary.Add(('{0} {1}: {2}' -f $h.Exe, $h.Args, $l)) } }
    $t = ($lines | ForEach-Object { "$_" }) -join "`n"
    if ($killed) { Sum ($h.Tag + ' RESULT FAIL (no exit after 90 s, stopped)') }
    elseif ($t -match [regex]::Escape($h.Ok)) {
      if ($h.Exe -eq 'd3dh6w.exe' -and $t -notmatch 'SCREEN .*: VISIBLE') { Sum ($h.Tag + ' RESULT PARTIAL (every Present returned OK, nothing on the screen yet)') }
      else { Sum ($h.Tag + ' RESULT PASS') }
    }
    else { Sum ($h.Tag + ' RESULT FAIL (see the lines above and the dxgi lines in swrumd.log)') }
  }
  foreach ($dl in @(Get-ChildItem 'C:\Users\Public' -Filter 'd3dprobe_*.log' -ErrorAction SilentlyContinue)) {
    Log ''
    Log ('--- DXVK log ' + $dl.FullName)
    foreach ($l in @(Get-Content $dl.FullName -TotalCount 200)) { Log "  $l"; if ($l -match '^err:') { $Summary.Add("dxvk: $l") } }
  }
  foreach ($tf in @(Get-ChildItem 'C:\Users\Public' -Filter 'swgpu-*.txt' -ErrorAction SilentlyContinue)) {
    $tl = @(Get-Content $tf.FullName)
    Log ''
    Log ('--- NVK trace ' + $tf.FullName + ' (' + $tl.Count + ' lines, first 150 and last 50)')
    if ($tl.Count -le 200) { foreach ($l in $tl) { Log "  $l" } }
    else { foreach ($l in $tl[0..149]) { Log "  $l" }; Log '  ...'; foreach ($l in $tl[($tl.Count - 50)..($tl.Count - 1)]) { Log "  $l" } }
  }
  Log ''
  Log ('--- ' + $UmdLog)
  if (Test-Path $UmdLog) {
    $lines = @(Get-Content $UmdLog)
    foreach ($l in $lines) { Log "  $l" }
    $opened = @($lines | Where-Object { $_ -match 'OpenAdapter' }).Count
    $calc = @($lines | Where-Object { $_ -match 'CalcPrivateDeviceSize' }).Count
    $created = @($lines | Where-Object { $_ -match ': CreateDevice' }).Count
    Sum ("W6A UMD RESULT: swrumd.dll was loaded ({0} log lines, OpenAdapter {1}x, CreateDevice {2}x)" -f $lines.Count, $opened, $created)
    foreach ($l in $lines) { if ($l -match 'kmt .* -> 0x(?!00000000)' -or $l -match 'CalcPrivateDeviceSize|: CreateDevice|dxvk|bridge|: dxgi: |refused' -or ($l -match ': (dev|dxgi) \w+ #1$' -and $l -notmatch ': dev Calc')) { $Summary.Add("umd: $l") } }
    if ($calc -gt 0) { Sum ("W6B DEVICE RESULT PASS (the runtime went on to CalcPrivateDeviceSize {0}x / CreateDevice {1}x)" -f $calc, $created) }
    else { Sum 'W6B DEVICE RESULT FAIL (the runtime closed the adapter before CalcPrivateDeviceSize with every version list)' }
  } else {
    Sum 'W6A UMD RESULT: swrumd.dll wrote no log (the D3D runtime did not load it)'
  }
}

# W7f (0.19.0): real programs on swrumd.dll, one at a time. Only the program under
# test is listed in swrumd-allow.txt; programs that are already running are skipped
# (never touched). The program is started, given 15 s, its window is captured to a
# PNG, then it is closed (only the process this mode started).
$AppCapSrc = @'
using System;
using System.Collections.Generic;
using System.Drawing;
using System.Runtime.InteropServices;
public static class SwrCap {
  [StructLayout(LayoutKind.Sequential)] public struct RECT { public int L, T, R, B; }
  [DllImport("user32.dll")] public static extern bool GetWindowRect(IntPtr h, out RECT r);
  [DllImport("user32.dll")] public static extern bool SetForegroundWindow(IntPtr h);
  [DllImport("user32.dll")] public static extern bool SetProcessDPIAware();
  public static string Grab(IntPtr h, string path) {
    RECT r;
    if (!GetWindowRect(h, out r)) return "no window rectangle";
    int w = r.R - r.L, hh = r.B - r.T;
    if (w <= 0 || hh <= 0) return "empty window rectangle";
    using (Bitmap bmp = new Bitmap(w, hh)) {
      using (Graphics g = Graphics.FromImage(bmp)) g.CopyFromScreen(r.L, r.T, 0, 0, new Size(w, hh));
      bmp.Save(path, System.Drawing.Imaging.ImageFormat.Png);
      HashSet<int> set = new HashSet<int>();
      for (int y = 0; y < hh; y += 4) for (int x = 0; x < w; x += 4) set.Add(bmp.GetPixel(x, y).ToArgb());
      return string.Format("{0}x{1} at {2},{3}, {4} colors", w, hh, r.L, r.T, set.Count);
    }
  }
}
'@
$AllowFile = 'C:\Users\Public\swrumd-allow.txt'

function Invoke-OneApp([string]$Label, [string]$Start, [string]$Proc) {
  Log ''
  Log ("--- app {0}: start {1}, process {2}.exe" -f $Label, $Start, $Proc)
  $before = @(Get-Process -Name $Proc -ErrorAction SilentlyContinue)
  if ($before.Count -gt 0) {
    Sum ("W7F APP {0} SKIPPED ({1}.exe is already running; close it and run App.cmd again to include it)" -f $Label, $Proc)
    return
  }
  Set-Content -Path $AllowFile -Value ($Proc + '.exe') -Encoding ascii
  $mark = 0
  if (Test-Path $UmdLog) { $mark = @(Get-Content $UmdLog).Count }
  try { Start-Process -FilePath $Start | Out-Null } catch { Sum ("W7F APP {0} FAIL (could not start: {1})" -f $Label, $_.Exception.Message); return }
  $p = $null
  for ($i = 0; $i -lt 40 -and -not $p; $i++) {
    Start-Sleep -Milliseconds 500
    $p = Get-Process -Name $Proc -ErrorAction SilentlyContinue | Where-Object { $_.MainWindowHandle -ne [IntPtr]::Zero } | Select-Object -First 1
  }
  if (-not $p) {
    Sum ("W7F APP {0} FAIL (no window within 20 s)" -f $Label)
  } else {
    Log ("  window '{0}' pid {1}; waiting 15 s" -f $p.MainWindowTitle, $p.Id)
    [void][SwrCap]::SetForegroundWindow($p.MainWindowHandle)
    Start-Sleep -Seconds 15
    $p.Refresh()
    $png = 'C:\Users\Public\swr-app-' + $Label + '.png'
    $cap = 'not captured'
    try { if (-not $p.HasExited) { [void][SwrCap]::SetForegroundWindow($p.MainWindowHandle); Start-Sleep -Milliseconds 500; $cap = [SwrCap]::Grab($p.MainWindowHandle, $png) } else { $cap = 'the program exited' } } catch { $cap = 'capture failed: ' + $_.Exception.Message }
    Sum ("W7F APP {0} WINDOW: {1}" -f $Label, $cap)
  }
  # swrumd.log lines written by this program.
  $lines = @()
  if (Test-Path $UmdLog) { $all = @(Get-Content $UmdLog); if ($all.Count -gt $mark) { $lines = @($all[$mark..($all.Count - 1)] | Where-Object { $_ -match (' ' + [regex]::Escape($Proc) + '\.exe: ') }) } }
  $open = @($lines | Where-Object { $_ -match 'OpenAdapter' }).Count
  $dev = @($lines | Where-Object { $_ -match ': CreateDevice ->' }).Count
  $pres = @($lines | Where-Object { $_ -match 'Present' }).Count
  $stubs = @($lines | Where-Object { $_ -match ': (dev|dxgi) \w+ #1$' -and $_ -notmatch ': dev Calc' } | ForEach-Object { ($_ -split ': ')[-1] -replace ' #1$', '' })
  Sum ("W7F APP {0} UMD: {1} log lines, OpenAdapter {2}x, CreateDevice {3}x, present lines {4}" -f $Label, $lines.Count, $open, $dev, $pres)
  if ($stubs.Count -gt 0) { Sum ("W7F APP {0} STUBS CALLED: {1}" -f $Label, ($stubs -join ', ')) }
  foreach ($l in $lines) { if ($l -match 'hr=0x[89A-F]|-> 0x[89A-F]|fail|error|refused|E_') { $Summary.Add(("app {0}: {1}" -f $Label, $l)) } }
  Log ("  swrumd.log lines from {0}.exe: {1} (first 400 below)" -f $Proc, $lines.Count)
  foreach ($l in @($lines | Select-Object -First 400)) { Log "  $l" }
  foreach ($dl in @(Get-ChildItem 'C:\Users\Public' -Filter ($Proc + '_*.log') -ErrorAction SilentlyContinue)) {
    Log ('  --- DXVK log ' + $dl.FullName)
    foreach ($l in @(Get-Content $dl.FullName -TotalCount 120)) { Log "    $l"; if ($l -match '^err:') { $Summary.Add(("app {0} dxvk: {1}" -f $Label, $l)) } }
  }
  # Close only what this mode started.
  foreach ($q in @(Get-Process -Name $Proc -ErrorAction SilentlyContinue)) {
    try { [void]$q.CloseMainWindow() } catch { }
  }
  Start-Sleep -Seconds 3
  foreach ($q in @(Get-Process -Name $Proc -ErrorAction SilentlyContinue)) {
    try { Stop-Process -Id $q.Id -Force -ErrorAction Stop; Log ("  stopped {0}.exe pid {1}" -f $Proc, $q.Id) } catch { }
  }
  Remove-Item $AllowFile -Force -ErrorAction SilentlyContinue
}

function Invoke-App {
  $umd = Join-Path $Sys 'swrumd.dll'
  if (-not (Test-Path $umd)) { Sum 'swrumd.dll is NOT in System32 (run Install.cmd first)'; return }
  try { Add-Type -TypeDefinition $AppCapSrc -ReferencedAssemblies System.Drawing; [void][SwrCap]::SetProcessDPIAware() } catch { Sum ('window capture unavailable: ' + $_.Exception.Message) }
  Remove-Item $UmdLog -Force -ErrorAction SilentlyContinue
  Remove-Item 'C:\Users\Public\swr-app-*.png' -Force -ErrorAction SilentlyContinue
  foreach ($n in 'WindowsTerminal', 'Notepad', 'mspaint') { Remove-Item ('C:\Users\Public\' + $n + '_*.log') -Force -ErrorAction SilentlyContinue }
  try {
    Invoke-OneApp 'terminal' 'wt.exe' 'WindowsTerminal'
    Invoke-OneApp 'notepad' 'notepad.exe' 'Notepad'
    Invoke-OneApp 'paint' 'mspaint.exe' 'mspaint'
  } finally {
    Remove-Item $AllowFile -Force -ErrorAction SilentlyContinue
    Log ('swrumd-allow.txt removed: ' + (-not (Test-Path $AllowFile)))
  }
}

# ---------------- W8b1: indirect display rendered on switchrender
function Get-IddDevices {
  if ($script:FastPnp) { return @(Find-EnumDevice 'ROOT' $IddHwId) }
  @(Get-PnpDevice -ErrorAction SilentlyContinue | Where-Object { $_.HardwareID -and (@($_.HardwareID) -contains $IddHwId) })
}

function Remove-Idd {
  foreach ($d in Get-IddDevices) {
    Log "pnputil /remove-device $($d.InstanceId)"
    (& $Pnputil /remove-device $d.InstanceId 2>&1) | ForEach-Object { Log "  $_" }
  }
}

function Remove-IddPackages {
  $oem = & $Pnputil /enum-drivers 2>&1 | Out-String
  foreach ($x in [regex]::Matches($oem, '(oem\d+\.inf)\s*\r?\n[^\r\n]*:\s*switchidd\.inf')) {
    $name = $x.Groups[1].Value
    Log "pnputil /delete-driver $name /uninstall /force"
    (& $Pnputil /delete-driver $name /uninstall /force 2>&1) | ForEach-Object { Log "  $_" }
  }
}

# Everyone may modify: dwm.exe (DWM-n account) and WUDFHost.exe (LOCAL SERVICE) write here.
function Grant-Everyone([string]$Path, [switch]$Dir) {
  $perm = if ($Dir) { '(OI)(CI)M' } else { 'M' }
  (& icacls $Path /grant ('*S-1-1-0:' + $perm) 2>&1) | Out-Null
}

# ---------------- W8b2: how fast and how steady DWM composes on switchrender
function Get-SysTimes {
  if (-not ('SwoaPerf.Native' -as [type])) {
    Add-Type -Namespace SwoaPerf -Name Native -MemberDefinition @'
[DllImport("kernel32.dll")] public static extern bool GetSystemTimes(out long idle, out long kernel, out long user);
'@
  }
  $i = 0L; $k = 0L; $u = 0L
  [void][SwoaPerf.Native]::GetSystemTimes([ref]$i, [ref]$k, [ref]$u)
  return @($i, ($k + $u))   # kernel time includes idle time
}

function Get-DwmCpu {
  # One dwm.exe per session; the kit runs elevated, so its CPU time is readable.
  $p = @(Get-Process -Name dwm -ErrorAction SilentlyContinue | Select-Object -First 1)
  if ($p.Count -eq 0) { return $null }
  try { return @{ Id = $p[0].Id; Cpu = $p[0].TotalProcessorTime.TotalMilliseconds; Ws = $p[0].WorkingSet64 } } catch { return $null }
}

# 0.24.1: switchgpu keeps its recovery record (H2c) under its Parameters key.
function Get-GpuRecovery {
  $k = 'HKLM:\SYSTEM\CurrentControlSet\Services\switchgpu\Parameters'
  $g = Get-ItemProperty -LiteralPath $k -ErrorAction SilentlyContinue
  $h = [ordered]@{}
  # 0.26.7: G1* too (idle power-off counters), to see if the GPU was powered off during a run.
  if ($g) { foreach ($p in $g.PSObject.Properties) { if ($p.Name -like 'H2*' -or $p.Name -like 'G1*' -or $p.Name -eq 'IdlePowerOffMs') { $h[$p.Name] = $p.Value } } }
  return $h
}

function Show-GpuRecovery([string]$Label, $Before) {
  $now = Get-GpuRecovery
  $n0 = if ($Before -and $Before.Contains('H2Recoveries')) { [uint32]$Before['H2Recoveries'] } else { 0 }
  $n1 = if ($now.Contains('H2Recoveries')) { [uint32]$now['H2Recoveries'] } else { 0 }
  Sum ("W8B2 {0} GPU RECOVERIES (switchgpu H2c): {1} -> {2}" -f $Label, $n0, $n1)
  # 0.26.8: the count restarts at 0 after a reboot, so the first recovery after a reboot can
  # write the same number that was already stored. Any change of an H2Last* value counts too.
  $diff = $false
  if ($Before) { foreach ($n in $now.Keys) { if ($n -like 'H2Last*' -and (-not $Before.Contains($n) -or [uint32]$Before[$n] -ne [uint32]$now[$n])) { $diff = $true } } }
  if ($Before -and ($n1 -ne $n0 -or $diff)) { Sum ("W8B3 {0} GPU FAULTED: yes (switchgpu recovered the GPU during this phase)" -f $Label) }
  elseif ($Before) { Sum ("W8B3 {0} GPU FAULTED: no" -f $Label) }
  if ($n1 -ne $n0 -or $diff) {
    foreach ($n in $now.Keys) { if ($n -like 'H2Last*') { $Summary.Add(("gpu {0}: {1} = 0x{2:X8}" -f $Label, $n, [uint32]$now[$n])) } }
  }
  foreach ($n in $now.Keys) { Log ("  switchgpu {0} = 0x{1:X8}" -f $n, [uint32]$now[$n]) }
  # 0.26.7: idle power-off (G1) before -> after. G1 keeps the GPU on while any user channel
  # (DWM) is open, so the counters should not move during Panel.
  $iv = if ($now.Contains('IdlePowerOffMs')) { [string][uint32]$now['IdlePowerOffMs'] } else { 'default 10000' }
  $parts = @()
  foreach ($n in 'G1PowerOffs', 'G1PowerOns', 'G1Policy', 'G1Disabled') {
    $a = if ($Before -and $Before.Contains($n)) { [string][uint32]$Before[$n] } else { '-' }
    $b = if ($now.Contains($n)) { [string][uint32]$now[$n] } else { '-' }
    $parts += ('{0} {1} -> {2}' -f $n, $a, $b)
  }
  Sum ('W8B3 {0} GPU IDLE POWER-OFF (G1): IdlePowerOffMs {1}; {2}' -f $Label, $iv, ($parts -join '; '))
  if ($Before -and $Before.Contains('G1PowerOffs') -and $now.Contains('G1PowerOffs') -and [uint32]$now['G1PowerOffs'] -ne [uint32]$Before['G1PowerOffs']) {
    Sum ('W8B3 {0}: the GPU WAS powered off during this run' -f $Label)
  }
  return $now
}

# 0.24.2: is the slow first half (pfnPresentCb 45-60 ms) caused by the Switch panel being on?
# In 0.24.1 it turned fast exactly 5 min after "extend" (Windows' display-off timeout?).
function Use-Panel {
  if (-not ('SwoaDisp.Native' -as [type])) {
    Add-Type -Namespace SwoaDisp -Name Native -MemberDefinition @'
[DllImport("kernel32.dll")] public static extern uint SetThreadExecutionState(uint f);
[DllImport("user32.dll")] public static extern bool PostMessage(IntPtr h, uint m, IntPtr w, IntPtr l);
[DllImport("user32.dll")] public static extern void mouse_event(uint f, int dx, int dy, uint d, IntPtr e);
'@
  }
}
function Set-PanelOn {
  Use-Panel
  [void][SwoaDisp.Native]::SetThreadExecutionState([uint32]'0x80000003')   # CONTINUOUS | SYSTEM | DISPLAY required
  [void][SwoaDisp.Native]::PostMessage([IntPtr]0xFFFF, 0x0112, [IntPtr]0xF170, [IntPtr](-1))   # SC_MONITORPOWER on
  [SwoaDisp.Native]::mouse_event(1, 0, 1, 0, [IntPtr]::Zero); [SwoaDisp.Native]::mouse_event(1, 0, -1, 0, [IntPtr]::Zero)
  Log 'panel: kept on (SetThreadExecutionState DISPLAY_REQUIRED, monitor power on)'
}
function Set-PanelOff {
  Use-Panel
  [void][SwoaDisp.Native]::SetThreadExecutionState([uint32]'0x80000000')
  [void][SwoaDisp.Native]::PostMessage([IntPtr]0xFFFF, 0x0112, [IntPtr]0xF170, [IntPtr]2)    # SC_MONITORPOWER off
  Log 'panel: turned off (SC_MONITORPOWER 2)'
}
function Clear-PanelHold {
  Use-Panel
  [void][SwoaDisp.Native]::SetThreadExecutionState([uint32]'0x80000000')
}

function Save-DxgSnap([string]$Name, [int]$Seconds = 4) {
  $etl = Join-Path $IddDir ("dxg-{0}.etl" -f $Name)
  (& logman stop SwoaDxgSnap -ets 2>&1) | Out-Null
  Remove-Item $etl -ErrorAction SilentlyContinue
  (& logman start SwoaDxgSnap -p 'Microsoft-Windows-DxgKrnl' 0xFFFFFFFFFFFFFFFF 0x5 -o $etl -ets 2>&1) | Out-Null
  Start-Sleep -Seconds $Seconds
  (& logman stop SwoaDxgSnap -ets 2>&1) | Out-Null
  $sz = if (Test-Path $etl) { (Get-Item $etl).Length } else { 0 }
  Log ("  DxgKrnl ETW snapshot {0}: {1} s, {2} bytes" -f $Name, $Seconds, $sz)
}

function Invoke-PanelExperiment([string]$Tag, [string]$IddLog, [string]$Exclude) {
  $vi = (& powercfg /q SCHEME_CURRENT SUB_VIDEO VIDEOIDLE 2>&1) | Where-Object { $_ -match '0x' }
  foreach ($l in $vi) { Log ('powercfg VIDEOIDLE: ' + ($l -replace '\s+', ' ').Trim()) }
  # 0.24.3: 0.24.2 disproved the panel idea (panel kept on: 47 fps from the start) and
  # SC_MONITORPOWER off put the Switch into modern standby. 0.24.2 moved the mouse at the
  # start of A1, so the slow start of 0.24.1 may end at the first input: A1 has no
  # input at all, then one 1-pixel mouse move, then A2.
  Use-Panel
  Sum "W8B2 ${Tag}1: no input"
  Invoke-PerfRun "${Tag}1" 180 'new' $IddLog $Exclude 'no-input'
  [SwoaDisp.Native]::mouse_event(1, 0, 1, 0, [IntPtr]::Zero); [SwoaDisp.Native]::mouse_event(1, 0, -1, 0, [IntPtr]::Zero)
  Sum ("W8B2 {0}2: after one mouse move at {1:HH:mm:ss}" -f $Tag, (Get-Date))
  Invoke-PerfRun "${Tag}2" 180 'new' $IddLog $Exclude 'after-input'
}

# 0.25.0 (W8b2 fault test): signs that a GPU channel of dwm.exe or the IDD host died:
# swrumd "GPU wait gave up", switchgpu errors in the NVK traces, DXVK DEVICE_LOST.
function Get-FaultMarks {
  $gu = 0; $ge = 0; $dl = 0
  if (Test-Path $UmdLog) { $gu = @(Select-String -Path $UmdLog -Pattern 'GPU wait gave up' -SimpleMatch -ErrorAction SilentlyContinue).Count }
  $tr = @(Get-ChildItem $IddDir -Filter 'swgpu-trace-*.txt' -ErrorAction SilentlyContinue)
  if ($tr.Count) { $ge = @(Select-String -Path ($tr | ForEach-Object { $_.FullName }) -Pattern '0xc0000185|0xc00002b6' -ErrorAction SilentlyContinue).Count }
  $dx = @(Get-ChildItem $IddDir -Filter '*_d3d11.log' -ErrorAction SilentlyContinue)
  if ($dx.Count) { $dl = @(Select-String -Path ($dx | ForEach-Object { $_.FullName }) -Pattern 'DEVICE_LOST' -SimpleMatch -ErrorAction SilentlyContinue).Count }
  return @($gu, $ge, $dl)
}

function Invoke-FaultTest([string]$Luid, [string]$Exclude) {
  $first = ''
  for ($i = 1; $i -le 6; $i++) {
    $save = if ($i % 2 -eq 1) { 0 } else { 1 }
    $m0 = Get-FaultMarks
    $t0 = Get-Date
    Invoke-IddPhase ("R$i") ("render=1 edid=1 type=hdmi save={0} luid={1}" -f $save, $Luid) 100 60 $Exclude -Plain
    $m1 = Get-FaultMarks
    $d = @(($m1[0] - $m0[0]), ($m1[1] - $m0[1]), ($m1[2] - $m0[2]))
    $n = $d[0] + $d[1] + $d[2]
    $what = if ($save -eq 1) { 'BMP saved at 8 s and every 15 s' } else { 'no BMP saved' }
    Sum ("W8B2 FAULT R{0} ({1}): {2} (GPU wait gave up +{3}, switchgpu errors +{4}, DXVK device lost +{5}), {6:N0} s" -f $i, $what, $(if ($n -gt 0) { 'FAULT' } else { 'ok' }), $d[0], $d[1], $d[2], ((Get-Date) - $t0).TotalSeconds)
    if ($n -gt 0) { $first = "R$i ($what)"; break }
  }
  if ($first) { Sum ("W8B2 FAULT RESULT: the first fault came in {0}; the runs after it were skipped (DWM keeps the lost device)" -f $first) }
  else { Sum 'W8B2 FAULT RESULT: no fault in 6 runs (3 with BMP saves, 3 without)' }
}

function Get-ScreenNames {
  Add-Type -AssemblyName System.Windows.Forms
  return @([System.Windows.Forms.Screen]::AllScreens | ForEach-Object { $_.DeviceName })
}

# Runs anim.ps1 on the given screen for $Seconds and logs, every 30 s: the IDD fps (last
# "stat" line of swidd.log), DWM and whole-system CPU, the animated window's own fps.
# 0.26.1 (W8b3a v2): when DWM loses the GPU (swrumd "GPU wait gave up") the desktop
# freezes. In Panel mode the kit stops early, removes the IDD and restarts dwm.exe so
# the Switch's screen comes back without a reboot.
$script:GuardOn = $false
$script:GuardBase = 0
$script:GuardNoted = 0
$script:GuardHit = $false
function Get-GaveUpCount {
  if (Test-Path $UmdLog) { return @(Select-String -Path $UmdLog -Pattern 'GPU wait gave up' -SimpleMatch -ErrorAction SilentlyContinue).Count }
  return 0
}
function Test-Guard {
  if (-not $script:GuardOn) { return $false }
  if ($script:GuardHit) { return $true }
  $n = Get-GaveUpCount
  # 0.26.31: one 2 s GPU wait that gave up is not a lost GPU (chan-0288: DWM went on drawing
  # at 56 fps after one, while the kit killed explorer and the shell apps). Stop at 3.
  if ($n -gt $script:GuardNoted) {
    $script:GuardNoted = $n
    Sum ("W8B3 GUARD note: GPU wait gave up {0} time(s) so far (stop at 3)" -f ($n - $script:GuardBase))
  }
  if ($n -ge $script:GuardBase + 3) {
    $script:GuardHit = $true
    Sum ("W8B3 GUARD: DWM lost the GPU (GPU wait gave up +{0}); stopping early, the screen will come back" -f ($n - $script:GuardBase))
    return $true
  }
  return $false
}
function Wait-Guarded([int]$Seconds) {
  for ($w = 0; $w -lt $Seconds; $w += 5) {
    Start-Sleep -Seconds 5
    if (Test-Guard) { return $true }
  }
  return $false
}
# 0.26.24: a line in <share>\ctl\live.txt right away (the watcher's status comes only after the step)
function Send-Live([string]$s) {
  foreach ($share in '\\DESKTOP-9Q9MN0V\D\SwitchShare\gpu', '\\192.168.11.27\D\SwitchShare\gpu') {
    try { Add-Content -Path (Join-Path $share 'ctl\live.txt') -Value ((Get-Date -Format 'yyyy-MM-dd HH:mm:ss') + '  ' + $s) -ErrorAction Stop; return } catch { }
  }
}

$ProfGo = 'C:\Users\Public\swgpu-prof-go.txt'
# 0.26.79 (flicker): swrumd-noanim.txt turns Windows animations off for the run (menus appear
# without the open animation) and restores them when the IDD is removed.
function Set-UiAnimations([bool]$On) {
  if (-not ('SwoaAnim.Native' -as [type])) {
    Add-Type -Namespace SwoaAnim -Name Native -MemberDefinition @'
[DllImport("user32.dll", SetLastError = true)] public static extern bool SystemParametersInfo(uint a, uint b, IntPtr c, uint f);
[DllImport("user32.dll", SetLastError = true)] public static extern bool SystemParametersInfo(uint a, uint b, ref int c, uint f);
'@
  }
  $v = 0
  [void][SwoaAnim.Native]::SystemParametersInfo(0x1042, 0, [ref]$v, 0)   # SPI_GETCLIENTAREAANIMATION
  $before = $v
  $p = $(if ($On) { [IntPtr]1 } else { [IntPtr]0 })
  $r1 = [SwoaAnim.Native]::SystemParametersInfo(0x1043, 0, $p, 3)        # SPI_SETCLIENTAREAANIMATION, update + send
  $r2 = [SwoaAnim.Native]::SystemParametersInfo(0x103F, 0, $p, 3)        # SPI_SETUIEFFECTS
  Log ("W8B3 ANIM: client area animation {0} -> {1} (set {2}/{3})" -f $before, $On, $r1, $r2)
  return $before
}

function Start-AppProfile {
  if (Test-Path 'C:\Users\Public\swrumd-noanim.txt') {
    $b = Set-UiAnimations $false
    Set-Content 'C:\Users\Public\swgpu-anim-restore.txt' ([string]$b) -Encoding ascii
  }
  Get-ChildItem 'C:\Users\Public' -Filter 'swgpu-prof-*.txt' -ErrorAction SilentlyContinue | Remove-Item -Force -ErrorAction SilentlyContinue
  # 0.26.25: explorer.exe and mspaint.exe draw on GM20B (swrumd-allow.txt) for the hands-on time
  # 0.26.29 (blur): the Start menu, the shell flyouts and Search on GM20B too
  $allowApps = @('explorer.exe', 'mspaint.exe', 'StartMenuExperienceHost.exe', 'ShellExperienceHost.exe', 'SearchHost.exe')
  # 0.26.68 (flicker bisect): swrumd-paintwarp.txt keeps Paint on WARP (DWM and the shell stay on GM20B)
  if (Test-Path 'C:\Users\Public\swrumd-paintwarp.txt') { $allowApps = @($allowApps | Where-Object { $_ -ne 'mspaint.exe' }); Log 'W8B3 APPS: swrumd-paintwarp.txt: mspaint.exe stays on WARP' }
  # 0.26.75 (flicker bisect): swrumd-appswarp.txt keeps every app on WARP (only DWM on GM20B)
  if (Test-Path 'C:\Users\Public\swrumd-appswarp.txt') { $allowApps = @('none-swrumd-appswarp.exe'); Log 'W8B3 APPS: swrumd-appswarp.txt: every app stays on WARP' }
  Set-Content -Path $AllowFile -Value $allowApps -Encoding ascii
  # 0.26.42: StartMenuExperienceHost runs in an AppContainer: it could not read swrumd-allow.txt
  # (so swrumd refused it and it stayed on WARP) nor write swrumd.log. ALL APPLICATION PACKAGES
  # (S-1-15-2-1) and ALL RESTRICTED APPLICATION PACKAGES (S-1-15-2-2) may read the list and
  # write the log now (switchgpu 0.23.6 lets them open the GPU device too).
  foreach ($sid in 'S-1-15-2-1', 'S-1-15-2-2') { (& icacls $AllowFile /grant ('*' + $sid + ':R') 2>&1) | Out-Null }
  # 0.26.44: and every swrumd flag file (an AppContainer cannot read them otherwise)
  Get-ChildItem 'C:\Users\Public' -Filter 'swrumd-*.txt' -ErrorAction SilentlyContinue | ForEach-Object { foreach ($sid in 'S-1-15-2-1', 'S-1-15-2-2') { (& icacls $_.FullName /grant ('*' + $sid + ':R') 2>&1) | Out-Null } }
  if (-not (Test-Path $UmdLog)) { Set-Content -Path $UmdLog -Value '' -Encoding ascii }
  foreach ($sid in 'S-1-1-0', 'S-1-15-2-1', 'S-1-15-2-2') { (& icacls $UmdLog /grant ('*' + $sid + ':M') 2>&1) | Out-Null }
  Log ('swrumd-allow.txt / swrumd.log ACL for AppContainers: ' + ((& icacls $AllowFile 2>&1) -join ' ') )
  Get-Process mspaint, StartMenuExperienceHost, ShellExperienceHost, SearchHost -ErrorAction SilentlyContinue | Stop-Process -Force -ErrorAction SilentlyContinue
  # explorer.exe must load the new swrumd.dll: restart it (Windows starts it again)
  $ex = @(Get-Process explorer -ErrorAction SilentlyContinue)
  if ($ex.Count) {
    $ex | Stop-Process -Force -ErrorAction SilentlyContinue
    Start-Sleep -Seconds 4
    if (-not (Get-Process explorer -ErrorAction SilentlyContinue)) { Start-Process explorer.exe }
    Start-Sleep -Seconds 6
  }
  # 0.26.26: guard - if explorer.exe restarts 3 times, take the apps off the GPU (apps-0283 crash loop;
  # touch goes to the hidden screen, so the user cannot fix it by hand)
  $g = 'C:\Users\Public\swgpu-apps-guard.ps1'
  Set-Content -Path $g -Encoding ascii -Value @(
    '$seen = @{}; foreach ($p in @(Get-Process explorer -ErrorAction SilentlyContinue)) { $seen[$p.Id] = 1 }',
    '$new = 0; $t0 = Get-Date',
    'while (((Get-Date) - $t0).TotalSeconds -lt 600 -and (Test-Path ''C:\Users\Public\swrumd-allow.txt'')) {',
    '  foreach ($p in @(Get-Process explorer -ErrorAction SilentlyContinue)) { if (-not $seen.ContainsKey($p.Id)) { $seen[$p.Id] = 1; $new++ } }',
    '  if ($new -ge 3) { Remove-Item ''C:\Users\Public\swrumd-allow.txt'' -Force; Set-Content ''C:\Users\Public\swgpu-apps-guard.txt'' (''explorer restarted '' + $new + '' times at '' + (Get-Date)); Get-Process explorer -ErrorAction SilentlyContinue | Stop-Process -Force; break }',
    '  Start-Sleep -Seconds 2',
    '}')
  Remove-Item 'C:\Users\Public\swgpu-apps-guard.txt' -Force -ErrorAction SilentlyContinue
  Start-Process powershell.exe -ArgumentList @('-NoProfile', '-ExecutionPolicy', 'Bypass', '-WindowStyle', 'Hidden', '-File', $g) -WindowStyle Hidden
  Set-Content -Path $ProfGo -Value 'go' -Encoding ascii
  Sum ('W8B3 APPS: explorer.exe and mspaint.exe on GM20B (allow list: {0}); profiling for 240 s (scroll in File Explorer, draw in Paint)' -f ((Get-Content $AllowFile) -join ','))
  Send-Live 'APPS GO: profiling explorer.exe / mspaint.exe for 240 s'
  if ($script:Auto) { Start-AutoInput }
}
# 0.26.48 (flicker, no hands needed): the kit opens the Start menu, scrolls it, closes it and
# opens the desktop context menu again and again for 225 s, the same way every run, so the flash
# catcher counts can be compared between builds. Runs as a hidden PowerShell in this session.
function Start-AutoInput {
  $a = 'C:\Users\Public\swgpu-autoinput.ps1'
  Set-Content -Path $a -Encoding ascii -Value @'
$ErrorActionPreference = 'Continue'
$out = 'C:\Users\Public\swidd\autoinput.txt'
function Note([string]$t) { Add-Content -Path $out -Value ((Get-Date).ToString('HH:mm:ss.fff') + ' ' + $t) -Encoding ascii }
Add-Type -Namespace SwoaAuto -Name In -MemberDefinition @"
[DllImport("user32.dll")] public static extern bool SetProcessDPIAware();
[DllImport("user32.dll")] public static extern bool SetCursorPos(int x, int y);
[DllImport("user32.dll", CharSet = CharSet.Unicode)] public static extern System.IntPtr FindWindowEx(System.IntPtr parent, System.IntPtr after, string cls, string title);
[DllImport("user32.dll")] public static extern void keybd_event(byte vk, byte scan, uint flags, System.UIntPtr extra);
[DllImport("user32.dll")] public static extern void mouse_event(uint flags, int dx, int dy, int data, System.UIntPtr extra);
"@
[void][SwoaAuto.In]::SetProcessDPIAware()
Add-Type -AssemblyName System.Windows.Forms
$scr = [System.Windows.Forms.Screen]::AllScreens
foreach ($s in $scr) { Note ('screen ' + $s.DeviceName + ' ' + $s.Bounds + ' primary ' + $s.Primary) }
# 0.26.49: the Switch screen is the IDD monitor, which is NOT the primary one (DISPLAY1, the
# hidden panel output, is); use the last non-primary screen and start every cycle with a click on
# its desktop so the Start menu opens there
$p = [System.Windows.Forms.Screen]::PrimaryScreen.Bounds
$np = @($scr | Where-Object { -not $_.Primary })
if ($np.Count) { $p = $np[-1].Bounds }
# 0.26.111: with idd-primary the IDD screen is the primary one; the kit names it here
$isf = 'C:\Users\Public\swidd\iddscreen.txt'
if (Test-Path $isf) { $nm = (Get-Content $isf -TotalCount 1).Trim(); $m = @($scr | Where-Object { $_.DeviceName -eq $nm }); if ($m.Count) { $p = $m[0].Bounds } }
Note ('target screen ' + $p)
# 0.26.51: the Win key opens the Start menu on the primary (hidden) screen; click the Start
# button of the taskbar on the target screen instead (UI Automation finds it)
Add-Type -AssemblyName UIAutomationClient, UIAutomationTypes
$startPt = $null
$h = [System.IntPtr]::Zero
while ($true) {
  $h = [SwoaAuto.In]::FindWindowEx([System.IntPtr]::Zero, $h, 'Shell_SecondaryTrayWnd', $null)
  if ($h -eq [System.IntPtr]::Zero) { break }
  try {
    $el = [System.Windows.Automation.AutomationElement]::FromHandle($h)
    $c = New-Object System.Windows.Automation.PropertyCondition([System.Windows.Automation.AutomationElement]::AutomationIdProperty, 'StartButton')
    $sb = $el.FindFirst([System.Windows.Automation.TreeScope]::Descendants, $c)
    if ($sb) {
      $r = $sb.Current.BoundingRectangle
      Note ('secondary taskbar ' + $h + ' Start button ' + $r)
      if ($r.X -ge $p.X -and $r.X -lt $p.X + $p.Width) { $startPt = @([int]($r.X + $r.Width / 2), [int]($r.Y + $r.Height / 2)) }
    } else { Note ('secondary taskbar ' + $h + ': no StartButton') }
  } catch { Note ('UI Automation: ' + $_.Exception.Message) }
}
if ($startPt) { Note ('Start button at ' + $startPt[0] + ',' + $startPt[1]) } else { Note 'Start button not found: Win key' }
function OpenStart {
  if ($startPt) {
    [void][SwoaAuto.In]::SetCursorPos($startPt[0], $startPt[1])
    [SwoaAuto.In]::mouse_event(0x2, 0, 0, 0, [System.UIntPtr]::Zero); Start-Sleep -Milliseconds 50; [SwoaAuto.In]::mouse_event(0x4, 0, 0, 0, [System.UIntPtr]::Zero)
  } else { Key 0x5B }
}
$cx = [int]($p.X + $p.Width / 2)
function Key([byte]$vk) { [SwoaAuto.In]::keybd_event($vk, 0, 0, [System.UIntPtr]::Zero); Start-Sleep -Milliseconds 60; [SwoaAuto.In]::keybd_event($vk, 0, 2, [System.UIntPtr]::Zero) }
function Wheel([int]$d) { [SwoaAuto.In]::mouse_event(0x800, 0, 0, $d, [System.UIntPtr]::Zero) }
function Click([int]$x, [int]$y, [int]$dn, [int]$up) { [void][SwoaAuto.In]::SetCursorPos($x, $y); [SwoaAuto.In]::mouse_event($dn, 0, 0, 0, [System.UIntPtr]::Zero); Start-Sleep -Milliseconds 50; [SwoaAuto.In]::mouse_event($up, 0, 0, 0, [System.UIntPtr]::Zero) }
# 0.26.56 (idle windows): a frame that differs once is not proof of a flicker (DWM presents only
# when something changes, so a menu that opens and closes looks the same). Instead the menus are
# held still for some seconds while a small ticker window in the top right corner makes DWM
# compose every refresh; swrumd (swrumd-dwmsrc.txt) then counts tiles that change anyway.
# C:\Users\Public\swgpu-idle.txt exists while the screen should not change (outside the ticker).
$idle = 'C:\Users\Public\swgpu-idle.txt'
$tk = 'C:\Users\Public\swgpu-ticker.ps1'
Set-Content -Path $tk -Encoding ascii -Value @"
Add-Type -Namespace SwoaTick -Name N -MemberDefinition '[DllImport("user32.dll")] public static extern bool SetProcessDPIAware();'
[void][SwoaTick.N]::SetProcessDPIAware()
Add-Type -AssemblyName System.Windows.Forms, System.Drawing
Add-Type -ReferencedAssemblies System.Windows.Forms, System.Drawing -TypeDefinition '
public class SwoaTickForm : System.Windows.Forms.Form {
  public int K;
  public SwoaTickForm() { DoubleBuffered = true; }
  protected override bool ShowWithoutActivation { get { return true; } }
  protected override System.Windows.Forms.CreateParams CreateParams { get { var c = base.CreateParams; c.ExStyle |= 0x08000088; return c; } }
  protected override void OnPaint(System.Windows.Forms.PaintEventArgs e) {
    e.Graphics.Clear(System.Drawing.Color.Black);
    e.Graphics.FillRectangle(System.Drawing.Brushes.Lime, (K * 4) % 100, 10, 20, 80);
  }
}'
`$f = New-Object SwoaTickForm
`$f.FormBorderStyle = 'None'; `$f.StartPosition = 'Manual'; `$f.TopMost = `$true; `$f.ShowInTaskbar = `$false
`$f.Bounds = New-Object System.Drawing.Rectangle($($p.X + $p.Width - 150), $($p.Y + 30), 120, 100)
`$t = New-Object System.Windows.Forms.Timer
`$t.Interval = 16
`$t.Add_Tick({ `$f.K++; `$f.Invalidate(); if (Test-Path 'C:\Users\Public\swgpu-ticker-stop.txt') { `$f.Close() } })
`$t.Start()
`$f.Add_Shown({ })
[System.Windows.Forms.Application]::Run(`$f)
"@
Remove-Item $idle, 'C:\Users\Public\swgpu-ticker-stop.txt' -Force -ErrorAction SilentlyContinue
Start-Process powershell.exe -ArgumentList @('-NoProfile', '-ExecutionPolicy', 'Bypass', '-WindowStyle', 'Hidden', '-File', $tk) -WindowStyle Hidden
Start-Sleep -Seconds 4
$rest = @([int]($p.X + $p.Width * 0.93), [int]($p.Y + $p.Height * 0.62))   # the pointer waits here (no menu, no ticker)
function Hold([string]$what, [int]$ms) {
  [void][SwoaAuto.In]::SetCursorPos($rest[0], $rest[1])
  Start-Sleep -Milliseconds 900
  Set-Content -Path $idle -Value $what -Encoding ascii
  Note ('IDLE start ' + $what)
  Start-Sleep -Milliseconds $ms
  Remove-Item $idle -Force -ErrorAction SilentlyContinue
  Note ('IDLE end ' + $what)
  Start-Sleep -Milliseconds 200
}
$t0 = Get-Date
$n = 0
# 0.26.57: "mono" windows: everything only moves one way (the Start menu opens, its list goes
# down step by step, it closes; the desktop menu opens and closes), so a tile that shows the
# content of two frames ago again is an old frame (swrumd counts OLD CONTENT events).
function Mono-On([string]$what) { [void][SwoaAuto.In]::SetCursorPos($rest[0], $rest[1]); Start-Sleep -Milliseconds 300; Set-Content -Path $idle -Value ('mono:' + $what) -Encoding ascii; Note ('MONO start ' + $what); Start-Sleep -Milliseconds 1800 }
function Mono-Off([string]$what) { Remove-Item $idle -Force -ErrorAction SilentlyContinue; Note ('MONO end ' + $what); Start-Sleep -Milliseconds 300 }
# 0.26.60: All apps button by name prefix + UIA dump, Paint looked up every cycle
# 0.26.59: what the user did when it flickered (mouse): scroll the Start menu's All apps list,
# right-click an app there, and in Paint select all and right-click the selection.
Add-Type -Namespace SwoaAuto -Name W -MemberDefinition @"
[DllImport("user32.dll")] public static extern bool SetForegroundWindow(System.IntPtr h);
[DllImport("user32.dll")] public static extern bool MoveWindow(System.IntPtr h, int x, int y, int w, int hh, bool r);
[DllImport("user32.dll")] public static extern bool ShowWindow(System.IntPtr h, int c);
[DllImport("user32.dll", CharSet = CharSet.Unicode)] public static extern System.IntPtr FindWindow(string c, string n);
"@
$allName = [string][char]0x3059 + [char]0x3079 + [char]0x3066   # "all" in the Japanese Start menu
function Find-AllButton($w) {
  # 0.26.60: Win11 23H2 names it "All apps" / Japanese "subete no apuri"; match AutomationId or a name that starts with "subete"/"All"
  $c = New-Object System.Windows.Automation.PropertyCondition([System.Windows.Automation.AutomationElement]::AutomationIdProperty, 'AllAppsButton')
  $b = $w.FindFirst([System.Windows.Automation.TreeScope]::Descendants, $c)
  if ($b) { return $b }
  $all = $w.FindAll([System.Windows.Automation.TreeScope]::Descendants, [System.Windows.Automation.Condition]::TrueCondition)
  foreach ($e in $all) {
    $nm = $e.Current.Name
    if ($nm -and ($nm.StartsWith($allName) -or $nm -like 'All apps*') -and $e.Current.BoundingRectangle.Width -gt 0) { return $e }
  }
  if ($script:allDumped -lt 1) {
    $script:allDumped++
    $k = 0
    foreach ($e in $all) {
      if ($k -ge 60) { break }
      $nm = $e.Current.Name; $id = $e.Current.AutomationId
      if (-not $nm -and -not $id) { continue }
      $k++
      $u = ($nm.ToCharArray() | ForEach-Object { if ([int]$_ -lt 128) { [string]$_ } else { '\u{0:x4}' -f [int]$_ } }) -join ''
      Note ('  uia ' + $e.Current.ControlType.ProgrammaticName + ' id=' + $id + ' name=' + $u + ' ' + $e.Current.BoundingRectangle)
    }
    Note ('  uia total ' + $all.Count)
  }
  return $null
}
function AllApps {
  try {
    $root = [System.Windows.Automation.AutomationElement]::RootElement
    $sp = @(Get-Process StartMenuExperienceHost -ErrorAction SilentlyContinue | ForEach-Object { $_.Id })
    $wins = $root.FindAll([System.Windows.Automation.TreeScope]::Children, [System.Windows.Automation.Condition]::TrueCondition)
    $seen = 0
    foreach ($w in $wins) {
      if ($sp -notcontains $w.Current.ProcessId) { continue }
      $seen++
      if ($script:allNoted -lt 2) { Note ('  start window class=' + $w.Current.ClassName + ' ' + $w.Current.BoundingRectangle) }
      $b = Find-AllButton $w
      if ($b) {
        $r = $b.Current.BoundingRectangle
        Click ([int]($r.X + $r.Width / 2)) ([int]($r.Y + $r.Height / 2)) 0x2 0x4
        if ($script:allNoted -lt 2) { $script:allNoted++; Note ('All apps button ' + $r) }
        $script:allFound++
        return $true
      }
    }
    if ($script:allNoted -lt 2) { Note ('  start windows seen: ' + $seen + ' (pids ' + ($sp -join ',') + ')') }
  } catch { Note ('All apps: ' + $_.Exception.Message) }
  if ($script:allNoted -lt 2) { $script:allNoted++; Note 'All apps button not found' }
  return $false
}
function Find-Paint {
  $pp = Get-Process mspaint -ErrorAction SilentlyContinue | Where-Object { $_.MainWindowHandle -ne [System.IntPtr]::Zero } | Select-Object -First 1
  if ($pp) { return $pp.MainWindowHandle }
  $h = [SwoaAuto.W]::FindWindow('MSPaintApp', $null)   # 0.26.60: the packaged Paint may not report MainWindowHandle
  if ($h -ne [System.IntPtr]::Zero -and -not $script:pwByClass) { $script:pwByClass = $true; Note 'Paint found by window class' }
  return $h
}
function Place-Paint {
  if ($script:pw -eq [System.IntPtr]::Zero) { $script:pw = Find-Paint; if ($script:pw -ne [System.IntPtr]::Zero) { $script:pwPlaced = $false } }
  if ($script:pw -ne [System.IntPtr]::Zero -and -not $script:pwPlaced) {
    [void][SwoaAuto.W]::ShowWindow($script:pw, 1); [void][SwoaAuto.W]::MoveWindow($script:pw, $pr[0], $pr[1], $pr[2], $pr[3], $true)
    $script:pwPlaced = $true
    Note ('Paint window ' + $script:pw + ' at ' + ($pr -join ','))
  }
}
$script:allDumped = 0
$script:allFound = 0
$script:pwPlaced = $false
$script:allNoted = 0
Start-Process mspaint.exe
$pr = @([int]($p.X + 60), [int]($p.Y + 160), [int]($p.Width - 260), [int]($p.Height - 260))   # Paint window, left of the ticker
$script:pw = [System.IntPtr]::Zero
for ($i = 0; $i -lt 30 -and $script:pw -eq [System.IntPtr]::Zero; $i++) { Start-Sleep -Seconds 1; $script:pw = Find-Paint }
if ($script:pw -ne [System.IntPtr]::Zero) { Start-Sleep -Seconds 2; Place-Paint } else { Note 'Paint window not found yet (retried each cycle)' }
$pc = @([int]($pr[0] + $pr[2] * 0.45), [int]($pr[1] + $pr[3] * 0.6))   # inside the canvas
$t0 = Get-Date
$n = 0
Note 'auto input start (user steps: All apps scroll, right-click, Paint selection)'
while (((Get-Date) - $t0).TotalSeconds -lt 110) {
  $n++
  Click $cx ([int]($p.Y + $p.Height * 0.12)) 0x2 0x4
  Start-Sleep -Milliseconds 600
  Note 'step start menu'
  OpenStart
  Start-Sleep -Milliseconds 1500
  [void](AllApps)
  Start-Sleep -Milliseconds 1500
  [void][SwoaAuto.In]::SetCursorPos($cx, [int]($p.Y + $p.Height * 0.5))
  for ($i = 0; $i -lt 6; $i++) { Wheel -120; Start-Sleep -Milliseconds 350 }
  for ($i = 0; $i -lt 3; $i++) { Wheel 120; Start-Sleep -Milliseconds 350 }
  Note 'step right-click app'
  Click $cx ([int]($p.Y + $p.Height * 0.5)) 0x8 0x10
  Start-Sleep -Milliseconds 1500
  Key 0x1B
  Start-Sleep -Milliseconds 500
  Key 0x1B
  Start-Sleep -Milliseconds 1000
  Place-Paint
  if ($script:pw -ne [System.IntPtr]::Zero) {
    Note 'step paint'
    [void][SwoaAuto.W]::SetForegroundWindow($script:pw)
    Start-Sleep -Milliseconds 500
    [SwoaAuto.In]::keybd_event(0x11, 0, 0, [System.UIntPtr]::Zero); Key 0x41; [SwoaAuto.In]::keybd_event(0x11, 0, 2, [System.UIntPtr]::Zero)
    Start-Sleep -Milliseconds 700
    Click $pc[0] $pc[1] 0x8 0x10
    Start-Sleep -Milliseconds 1500
    Key 0x1B
    Start-Sleep -Milliseconds 500
    Key 0x1B
    Start-Sleep -Milliseconds 800
  }
  Note ('cycle ' + $n)
}
Note ('All apps opened ' + $script:allFound + ' of ' + $n + ' cycles; Paint ' + $(if ($script:pwPlaced) { 'placed' } else { 'never found' }))
Remove-Item $idle -Force -ErrorAction SilentlyContinue
Set-Content -Path 'C:\Users\Public\swgpu-ticker-stop.txt' -Value 'stop' -Encoding ascii
Note ('auto input end after ' + $n + ' cycles')
'@
  Start-Process powershell.exe -ArgumentList @('-NoProfile', '-ExecutionPolicy', 'Bypass', '-WindowStyle', 'Hidden', '-File', $a) -WindowStyle Hidden
  Sum 'W8B3 AUTO: the kit opens / scrolls / closes the Start menu and the desktop menu for 110 s (no hands needed)'
}

# 0.26.31: read swrumd.log once (chan-0289: 8 MB, Get-Content five times took 11 minutes)
function Read-UmdLog {
  if (-not (Test-Path $UmdLog)) { return @() }
  try {
    $fs = New-Object System.IO.FileStream($UmdLog, [System.IO.FileMode]::Open, [System.IO.FileAccess]::Read, ([System.IO.FileShare]::ReadWrite -bor [System.IO.FileShare]::Delete))
    $sr = New-Object System.IO.StreamReader($fs)
    $t = $sr.ReadToEnd(); $sr.Close()
    return ,($t -split "`r?`n")
  } catch { return @() }
}
function Stop-AppProfile {
  Remove-Item $ProfGo -Force -ErrorAction SilentlyContinue
  Start-Sleep -Seconds 8
  $umd = Read-UmdLog
  # summary of what the apps did on the UMD
  foreach ($n in 'explorer.exe', 'mspaint.exe', 'StartMenuExperienceHost.exe', 'ShellExperienceHost.exe', 'SearchHost.exe') {
    $ul = @($umd -match (' ' + [regex]::Escape($n) + ': '))
    $err = @($ul | Where-Object { $_ -match 'refused|fail|FAIL|error|lost|removed' })
    Sum ('W8B3 APPS {0}: {1} swrumd lines, {2} with refused/fail/error/lost' -f $n, $ul.Count, $err.Count)
    foreach ($l in ($err | Select-Object -First 6)) { Sum ('    ' + $l) }
  }
  # 0.26.28 (blur): swrumd 0.28.0 stats and resources DWM could not really share
  foreach ($l in @($umd -match 'bridge stats:' | Group-Object { ($_ -split ' +')[2] } | ForEach-Object { $_.Group[-1] })) { Sum ('W8B3 BLUR ' + $l) }
  $ns = @($umd -match 'OpenResource NOT SHARED')
  Sum ('W8B3 BLUR: {0} OpenResource without shared contents' -f $ns.Count)
  foreach ($l in ($ns | Select-Object -First 8)) { Sum ('    ' + $l) }
  if (Test-Path 'C:\Users\Public\swgpu-apps-guard.txt') { Sum ('W8B3 APPS GUARD: ' + (Get-Content 'C:\Users\Public\swgpu-apps-guard.txt' -Raw).Trim()); Send-Live 'APPS GUARD fired' }
  foreach ($l in @($umd -match 'switchgpu: this process cannot open' | Select-Object -First 3)) { Sum ('    ' + $l) }
  # back to WARP for the apps before the IDD goes away
  Remove-Item $AllowFile -Force -ErrorAction SilentlyContinue
  Get-Process mspaint, StartMenuExperienceHost, ShellExperienceHost, SearchHost -ErrorAction SilentlyContinue | Stop-Process -Force -ErrorAction SilentlyContinue
  Get-Process explorer -ErrorAction SilentlyContinue | Stop-Process -Force -ErrorAction SilentlyContinue
  Start-Sleep -Seconds 4
  if (-not (Get-Process explorer -ErrorAction SilentlyContinue)) { Start-Process explorer.exe }
  Start-Sleep -Seconds 4
  foreach ($f in Get-ChildItem 'C:\Users\Public' -Filter 'swgpu-prof-*.txt' -ErrorAction SilentlyContinue) {
    Sum ('W8B3 APPS profile ' + $f.Name + ':')
    foreach ($l in @(Get-Content $f.FullName -TotalCount 40 | Where-Object { $_ -match '^(module|thread)' })) { Sum ('  ' + $l) }
  }
  Send-Live 'APPS DONE'
}

function Restart-Dwm {
  $d = @(Get-Process dwm -ErrorAction SilentlyContinue)
  foreach ($q in $d) {
    try { Stop-Process -Id $q.Id -Force -ErrorAction Stop; Log ("  stopped dwm.exe pid {0} (Windows starts it again)" -f $q.Id) } catch { Log ("  could not stop dwm.exe: {0}" -f $_.Exception.Message) }
  }
  for ($i = 0; $i -lt 20; $i++) {
    Start-Sleep -Seconds 1
    $n = @(Get-Process dwm -ErrorAction SilentlyContinue | Where-Object { $d.Id -notcontains $_.Id })
    if ($n.Count) { Sum ("W8B3 GUARD: dwm.exe restarted (pid {0})" -f $n[0].Id); return }
  }
  Sum 'W8B3 GUARD: dwm.exe did not come back in 20 s'
}

# 0.26.5 (W8b3 speed): Windows timer resolution. W8b2 saw DWM's kernel present (pfnPresentCb)
# take 45-65 ms (about 4 x 15.6 ms) and then, minutes later, suddenly 0.3 ms. The Panel test
# raises the timer to 1 ms half way through the load window to see if that is the cause.
# Windows 11 ignores the request of a process with no visible window unless the process opts out
# (PROCESS_POWER_THROTTLING_IGNORE_TIMER_RESOLUTION), so this does that first.
$script:TimerAt = 0
$script:TimerOn = $false
function Initialize-TimerApi {
  if ('SwoaTimer.Native' -as [type]) { return }
  Add-Type -Namespace SwoaTimer -Name Native -MemberDefinition @'
[DllImport("winmm.dll")] public static extern uint timeBeginPeriod(uint p);
[DllImport("winmm.dll")] public static extern uint timeEndPeriod(uint p);
[DllImport("ntdll.dll")] public static extern int NtQueryTimerResolution(out uint min, out uint max, out uint cur);
[DllImport("kernel32.dll")] public static extern IntPtr GetCurrentProcess();
[DllImport("kernel32.dll", SetLastError = true)] public static extern bool SetProcessInformation(IntPtr h, int cls, uint[] info, uint size);
'@
}
function Get-TimerMs {
  try {
    Initialize-TimerApi
    $mn = 0; $mx = 0; $cur = 0
    [void][SwoaTimer.Native]::NtQueryTimerResolution([ref]$mn, [ref]$mx, [ref]$cur)
    return ('{0:N2}' -f ($cur / 10000.0))
  } catch { return '?' }
}
function Set-Timer1ms {
  try {
    Initialize-TimerApi
    # ProcessPowerThrottling = 4; {Version 1, ControlMask IGNORE_TIMER_RESOLUTION (4), StateMask 0}
    $ok = [SwoaTimer.Native]::SetProcessInformation([SwoaTimer.Native]::GetCurrentProcess(), 4, [uint32[]]@(1, 4, 0), 12)
    $r = [SwoaTimer.Native]::timeBeginPeriod(1)
    $script:TimerOn = ($r -eq 0)
    Sum ("W8B3 TIMER: timeBeginPeriod(1) -> {0}, keep-resolution opt-out {1}; timer now {2} ms" -f $r, $ok, (Get-TimerMs))
  } catch { Sum ('W8B3 TIMER: could not raise the timer: ' + $_.Exception.Message) }
}
function Clear-Timer1ms {
  if (-not $script:TimerOn) { return }
  try { [void][SwoaTimer.Native]::timeEndPeriod(1) } catch { }
  $script:TimerOn = $false
  Log ("W8B3 TIMER: timeEndPeriod(1); timer now {0} ms" -f (Get-TimerMs))
}

# 2026-12-16: switchgpu 0.23.10 wait statistics (Parameters\H3Stats, totals since the driver loaded)
function Get-GpuStats {
  $b = (Get-ItemProperty -LiteralPath 'HKLM:\SYSTEM\CurrentControlSet\Services\switchgpu\Parameters' -ErrorAction SilentlyContinue).H3Stats
  if ($null -eq $b -or $b.Length -lt 1120 -or [BitConverter]::ToUInt32($b, 0) -ne 0x53334831) { return $null }
  $v = New-Object 'uint32[]' ([int]($b.Length / 4))
  [Buffer]::BlockCopy($b, 0, $v, 0, $v.Length * 4)
  return ,$v
}

function Show-GpuStats([string]$Label, $A, $B, [switch]$Short) {
  if ($null -eq $A -or $null -eq $B) { if (-not $Short) { Sum "W8B3 $Label GPU WAIT: no statistics (switchgpu 0.23.10 or newer is needed)" }; return }
  $d = { param($i) $x = [int64]$B[$i] - [int64]$A[$i]; if ($x -lt 0) { $x += 4294967296 }; [double]$x }
  $per = { param($t, $n) if ($n -gt 0) { $t / $n } else { 0.0 } }
  $sec = (& $d 3) / 1000.0
  if ($sec -le 0) { if (-not $Short) { Sum "W8B3 $Label GPU WAIT: the statistics did not move" }; return }
  for ($r = 0; $r -lt 16; $r++) {
    $o = 24 + 16 * $r
    $waits = & $d ($o + 1)
    if ($waits -le 0) { continue }
    $id = [int]$B[$o]
    $nm = (Get-Process -Id $id -ErrorAction SilentlyContinue).ProcessName
    if (-not $nm) { $nm = 'ended' }
    $loops = & $d ($o + 3); $fl = & $d ($o + 6); $ex = & $d ($o + 10); $tc = & $d ($o + 12)
    $line = 'W8B3 {0} GPU WAIT ch{1} {2}({3}): submit->seen done avg {4:N0} us ({5:N1} submits/s); waits {6:N0}/s, {7:N2} polls each, {8:N0} us each, {9:N0} % done at once; L2 flush {10:N0}/s avg {11:N0} us max {12} us = {13:N1} % of the time; second flush {14:N0}/s; gate missed {15:N1} % of polls; lock wait avg {16:N0} us; submit flush avg {17:N0} us' -f `
      $Label, $r, $nm, $id, (& $per (& $d ($o + 13)) $tc), ($ex / $sec), ($waits / $sec), (& $per $loops $waits), (& $per (& $d ($o + 2)) $waits), (100.0 * (& $d ($o + 15)) / $waits), `
      ($fl / $sec), (& $per (& $d ($o + 7)) $fl), $B[$o + 8], ((& $d ($o + 7)) / $sec / 10000.0), ((& $d ($o + 9)) / $sec), (100.0 * (& $per (& $d ($o + 5)) $loops)), (& $per (& $d ($o + 4)) $loops), (& $per (& $d ($o + 11)) $ex)
    if ($Short) { Log $line } else { Sum $line }
  }
  $gw = & $d 4; $pr = & $d 7
  $l2 = 'W8B3 {0} GPU GATE: requests that waited {1:N0}/s avg {2:N0} us (max {3} us since start); panel copies {4:N1}/s hold it {5:N0} us avg (max {6}), refused {7:N0}; over {8:N0} s' -f $Label, ($gw / $sec), (& $per (& $d 5) $gw), $B[6], ($pr / $sec), (& $per (& $d 8) $pr), $B[9], (& $d 10), $sec
  $l3 = 'W8B3 {0} GPU CLOCK: PLL {1} kHz (lowest {2}), measured {3} kHz (lowest {4}), slowdown 0x{5:X8}, bypass 0x{6:X8}, sel 0x{7:X8}, coeff 0x{8:X8}, reads {9}' -f $Label, $B[20], $B[22], $B[21], $B[23], $B[18], $B[16], $B[15], $B[14], $B[12]
  if ($Short) { Log $l2; Log $l3 } else { Sum $l2; Sum $l3 }
  if ($B.Length -ge 284 -and $A.Length -ge 284) {
    $sl = & $d 280
    $l4 = 'W8B3 {0} GPU PAUSE: {1:N0}/s, avg {2:N0} us (max {3} since start), asked for {4}' -f $Label, ($sl / $sec), (& $per (& $d 281) $sl), $B[282], $(if ($B[283] -eq 0) { '1000 us (old way)' } else { [string]$B[283] + ' us' })
    if ($Short) { Log $l4 } else { Sum $l4 }
  }
}

function Invoke-PerfRun([string]$Tag, [int]$Seconds, [string]$Target, [string]$IddLog, [string]$Exclude = '', [string]$Snap = '') {
  $animOut = Join-Path $IddDir ("anim-{0}.txt" -f $Tag)
  Remove-Item $animOut -Force -ErrorAction SilentlyContinue
  $ps = Join-Path $PSHOME 'powershell.exe'
  $ap = Start-Process -FilePath $ps -ArgumentList @('-NoProfile', '-ExecutionPolicy', 'Bypass', '-File', ('"' + (Join-Path $Here 'anim.ps1') + '"'), '-Target', $Target, '-Exclude', ('"' + $Exclude + '"'), '-Seconds', ($Seconds + 5), '-Out', ('"' + $animOut + '"')) -PassThru
  Log ("W8B2 {0}: load window started (pid {1}, {2} screen, {3} s)" -f $Tag, $ap.Id, $Target, $Seconds)
  Start-Sleep -Seconds 5
  $cores = [Environment]::ProcessorCount
  $cpuLog = $false
  try { Initialize-CpuApi; [SwoaCpu]::Start(); $cpuLog = $true } catch { }
  $s0 = Get-SysTimes; $d0 = Get-DwmCpu; $t0 = Get-Date
  $sA = $s0; $dA = $d0; $tA = $t0
  $restarts = 0
  $gs0 = Get-GpuStats; $gsA = $gs0
  $rows = New-Object System.Collections.Generic.List[object]
  for ($e = 30; $e -le $Seconds; $e += 30) {
    if ($script:GuardOn) { if (Wait-Guarded 30) { break } } else { Start-Sleep -Seconds 30 }
    $s1 = Get-SysTimes; $d1 = Get-DwmCpu; $t1 = Get-Date
    $ms = ($t1 - $tA).TotalMilliseconds
    $busy = 0.0
    $tot = $s1[1] - $sA[1]
    if ($tot -gt 0) { $busy = 100.0 * (1.0 - ($s1[0] - $sA[0]) / $tot) }
    $dwm = -1.0
    if ($d1 -and $dA -and $d1.Id -eq $dA.Id) { $dwm = 100.0 * ($d1.Cpu - $dA.Cpu) / ($ms * $cores) }
    elseif ($d1) { $restarts++; Sum ("W8B2 {0}: DWM RESTARTED (pid {1} -> {2})" -f $Tag, $(if ($dA) { $dA.Id } else { '-' }), $d1.Id) }
    $st = @(Get-Content $IddLog -ErrorAction SilentlyContinue | Where-Object { $_ -match 'stat \d+ s:' } | Select-Object -Last 6)
    $fps = @($st | ForEach-Object { if ($_ -match '= (\d+\.\d) fps') { [double]$Matches[1] } })
    $gap = @($st | ForEach-Object { if ($_ -match 'max gap (\d+) ms') { [int]$Matches[1] } })
    $iddFps = if ($fps.Count) { ($fps | Measure-Object -Average).Average } else { -1 }
    $iddGap = if ($gap.Count) { ($gap | Measure-Object -Maximum).Maximum } else { -1 }
    $an = @(Get-Content $animOut -ErrorAction SilentlyContinue | Where-Object { $_ -match '^anim \d+ s:' } | Select-Object -Last 6)
    $af = @($an | ForEach-Object { if ($_ -match '= (\d+(\.\d+)?) fps') { [double]$Matches[1] } })
    $animFps = if ($af.Count) { ($af | Measure-Object -Average).Average } else { -1 }
    $mb = if ($d1) { [int]($d1.Ws / 1MB) } else { -1 }
    $rc = Get-GpuRecovery
    $rcn = if ($rc.Contains('H2Recoveries')) { [uint32]$rc['H2Recoveries'] } else { 0 }
    $line = "W8B2 {0} {1,3} s: idd {2,5:N1} fps (max gap {3} ms), load window {4,5:N1} fps, DWM CPU {5,5:N1} %, all CPU {6,5:N1} %, DWM {7} MB, GPU recoveries {8}, timer {9} ms" -f $Tag, $e, $iddFps, $iddGap, $animFps, $dwm, $busy, $mb, $rcn, (Get-TimerMs)
    Log $line
    # 0.26.9: switchrender 0.7.3 packet timing (last window of 300 packets, microseconds)
    $pk = Get-ItemProperty -Path $Key -ErrorAction SilentlyContinue
    if ($pk -and $null -ne $pk.PktWindows) {
      Log ("W8B3 {0} {1,3} s: KMD packets window {2}: gap avg {3} max {4} us, queue avg {5} max {6} us, run avg {7} max {8} us, DPC avg {9} max {10} us, no-GPU {11}/300, flags 0x{12:X}" -f $Tag, $e, $pk.PktWindows, $pk.PktGapAvgUs, $pk.PktGapMaxUs, $pk.PktQueueAvgUs, $pk.PktQueueMaxUs, $pk.PktRunAvgUs, $pk.PktRunMaxUs, $pk.PktDpcAvgUs, $pk.PktDpcMaxUs, $pk.PktNoGpu, [uint32]$pk.PktFlagsOr)
    }
    $rows.Add(@{ Idd = $iddFps; Gap = $iddGap; Anim = $animFps; Dwm = $dwm; All = $busy; Mb = $mb; T1 = $script:TimerOn })
    if ($script:TimerAt -gt 0 -and $e -eq $script:TimerAt -and -not $script:TimerOn) { Set-Timer1ms }
    $gs1 = Get-GpuStats
    Show-GpuStats ('{0} {1,3} s' -f $Tag, $e) $gsA $gs1 -Short
    $gsA = $gs1
    $sA = $s1; $dA = $d1; $tA = $t1
    if ($Snap -and $e -eq 60) { Save-DxgSnap $Snap; $sA = Get-SysTimes; $dA = Get-DwmCpu; $tA = Get-Date }
  }
  Show-GpuStats $Tag $gs0 $gsA
  if ($cpuLog) { Sum ("W8B3 {0} CPU clock: {1}" -f $Tag, [SwoaCpu]::Stop()) }
  try { if (-not $ap.HasExited) { $ap.WaitForExit(15000) | Out-Null } } catch { }
  try { if (-not $ap.HasExited) { Stop-Process -Id $ap.Id -Force } } catch { }
  foreach ($l in @(Get-Content $animOut -ErrorAction SilentlyContinue | Where-Object { $_ -match 'screens|target|RESULT|end' })) { Log "  $l" }
  if ($rows.Count -eq 0) { Sum "W8B2 $Tag RESULT FAIL (nothing measured)"; return }
  $avg = { param($k) $v = @($rows | ForEach-Object { $_[$k] } | Where-Object { $_ -ge 0 }); if ($v.Count) { ($v | Measure-Object -Average).Average } else { -1 } }
  $mx = { param($k) $v = @($rows | ForEach-Object { $_[$k] } | Where-Object { $_ -ge 0 }); if ($v.Count) { ($v | Measure-Object -Maximum).Maximum } else { -1 } }
  $mn = { param($k) $v = @($rows | ForEach-Object { $_[$k] } | Where-Object { $_ -ge 0 }); if ($v.Count) { ($v | Measure-Object -Minimum).Minimum } else { -1 } }
  if ($script:TimerAt -gt 0) {
    foreach ($half in @($false, $true)) {
      $v = @($rows | Where-Object { [bool]$_.T1 -eq $half } | ForEach-Object { $_.Idd } | Where-Object { $_ -ge 0 })
      $a = if ($v.Count) { ($v | Measure-Object -Average).Average } else { -1 }
      Sum ("W8B3 TIMER {0}: idd {1:N1} fps over {2} s" -f $(if ($half) { '1 ms   ' } else { 'default' }), $a, ($v.Count * 30))
    }
  }
  Sum ("W8B2 {0} AVERAGE over {1} s: idd {2:N1} fps (lowest 30 s {3:N1}, max gap {4} ms), load window {5:N1} fps, DWM CPU {6:N1} %, all CPU {7:N1} %, DWM memory {8}..{9} MB, DWM restarts {10}" -f $Tag, ($rows.Count * 30), (& $avg 'Idd'), (& $mn 'Idd'), (& $mx 'Gap'), (& $avg 'Anim'), (& $avg 'Dwm'), (& $avg 'All'), (& $mn 'Mb'), (& $mx 'Mb'), $restarts)
}

# 0.26.111 (W8b3 touch): the touch screen is mapped to DISPLAY1 (switchdisplay's own output, hidden
# while the IDD frames are on the panel), so taps land on the hidden screen. touch-map (autoflags)
# maps it to the IDD screen through HKLM\SOFTWARE\Microsoft\Wisp\Pen\Digimon (the map Tablet PC
# Settings > Setup writes; value '20-' + the touch device path = the monitor interface path) and
# restarts the touch device if Windows did not pick it up; idd-primary makes the IDD screen the
# main one. Both are undone when the IDD goes away. GetPointerDevices shows the result.
$DigimonKey = 'HKLM:\SOFTWARE\Microsoft\Wisp\Pen\Digimon'
function Show-Pointers([string]$When) { foreach ($l in [SwoaRender]::Pointers()) { Sum ("W8B3 TOUCH $When" + ': ' + $l) } }
function Get-TouchDevice {
  if ($script:FastPnp) { return @(Find-EnumDevice 'ACPI' 'ACPI\SWOA0501') | Select-Object -First 1 }
  @(Get-PnpDevice -ErrorAction SilentlyContinue | Where-Object { $_.HardwareID -and (@($_.HardwareID) -contains 'ACPI\SWOA0501') }) | Select-Object -First 1
}
function Restart-Touch {
  $d = Get-TouchDevice
  if (-not $d) { Sum 'W8B3 TOUCH: switchtouch device not found'; return }
  $t = (& $Pnputil /restart-device $d.InstanceId 2>&1) -join ' '
  Sum ('W8B3 TOUCH: restart ' + $d.InstanceId + ': ' + $t)
}
function Get-TouchPaths {
  $r = New-Object System.Collections.Generic.List[string]
  foreach ($n in [SwoaRender]::TouchRawNames()) { if (-not ($r | Where-Object { $_ -eq $n })) { $r.Add($n) } }
  # the raw input names are the HID paths already; the slow child scan only when there are none
  if ($script:FastPnp -and $r.Count) { return $r.ToArray() }
  # also the HID children of switchtouch, written as interface paths
  $t = Get-TouchDevice
  if ($t) {
    foreach ($h in @(Get-PnpDevice -PresentOnly -ErrorAction SilentlyContinue | Where-Object { $_.InstanceId -like 'HID\*' })) {
      $par = (Get-PnpDeviceProperty -InstanceId $h.InstanceId -KeyName 'DEVPKEY_Device_Parent' -ErrorAction SilentlyContinue).Data
      if ($par -ne $t.InstanceId) { continue }
      $pth = '\\?\' + ($h.InstanceId -replace '\\', '#') + '#{4d1e55b2-f16f-11cf-88cb-001111000030}'
      if (-not ($r | Where-Object { $_ -eq $pth })) { $r.Add($pth) }
    }
  }
  return $r.ToArray()
}
function Set-TouchToIdd {
  $script:TouchSaved = $null
  if (-not ($script:TouchMap -or $script:IddPrimary)) { return }
  $idd = [SwoaRender]::IddScreen()
  Sum ('W8B3 TOUCH: IDD screen ' + $(if ($idd) { $idd } else { 'not found' }))
  if (-not $idd) { return }
  Set-Content -Path (Join-Path $IddDir 'iddscreen.txt') -Value $idd -Encoding ascii
  Show-Pointers 'before'
  if ($script:IddPrimary) {
    Sum ('W8B3 TOUCH: primary screen -> ' + $idd + ': ' + [SwoaRender]::SetPrimary($idd))
    Start-Sleep -Milliseconds $(if ($script:FastPnp) { 1000 } else { 3000 })
  }
  if ($script:TouchMap) {
    $mon = [SwoaRender]::MonitorInterface($idd)
    Sum ('W8B3 TOUCH: IDD monitor ' + $mon)
    if (-not $mon) { return }
    $old = Get-Item -LiteralPath $DigimonKey -ErrorAction SilentlyContinue
    $saved = @{}
    if ($old) { foreach ($n in $old.GetValueNames()) { $saved[$n] = $old.GetValue($n); Sum ('W8B3 TOUCH: Digimon had ' + $n + ' = ' + $saved[$n]) } }
    else { New-Item -Path $DigimonKey -Force | Out-Null }
    $set = @()
    foreach ($p in Get-TouchPaths) {
      $n = '20-' + $p
      Set-ItemProperty -LiteralPath $DigimonKey -Name $n -Value $mon -Type String
      $set += $n
      Sum ('W8B3 TOUCH: Digimon ' + $n + ' = ' + $mon)
    }
    if (-not $set.Count) { Sum 'W8B3 TOUCH: no touch device path found'; return }
    $script:TouchSaved = @{ Saved = $saved; Set = $set; KeyExisted = [bool]$old }
    if ($script:FastPnp) {
      # the map is read only when the device starts (touch-0427): restart it at once, then poll
      Restart-Touch
      for ($w = 0; $w -lt 40; $w++) {
        if (@([SwoaRender]::Pointers()) | Where-Object { $_ -match '^type 3 .*-> ' + [regex]::Escape($idd) + ' ' }) { break }
        Start-Sleep -Milliseconds 250
      }
      Show-Pointers 'after restart'
    } else {
    Start-Sleep -Seconds 2
    Show-Pointers 'after map'
    if (-not (@([SwoaRender]::Pointers()) | Where-Object { $_ -match '^type 3 .*-> ' + [regex]::Escape($idd) + ' ' })) {
      Restart-Touch
      Start-Sleep -Seconds 5
      Show-Pointers 'after restart'
    }
    }
  }
  $ok = @([SwoaRender]::Pointers()) | Where-Object { $_ -match '^type 3 .*-> ' + [regex]::Escape($idd) + ' ' }
  if ($script:Apps -and $script:TouchMap) { Start-TouchLog }
  Sum ('W8B3 TOUCH RESULT ' + $(if ($ok) { 'PASS (the touch screen is mapped to the IDD screen ' + $idd + ')' } else { 'FAIL (the touch screen is not mapped to the IDD screen)' }))
}
# 0.26.111: during the hands-on test, where each tap lands (the cursor follows the finger), every
# 100 ms while it moves, for 300 s: C:\Users\Public\swidd\touchlog.txt
function Start-TouchLog {
  $tl = 'C:\Users\Public\swgpu-touchlog.ps1'
  Set-Content -Path $tl -Encoding ascii -Value @'
Add-Type -Namespace SwoaTl -Name In -MemberDefinition @"
[DllImport("user32.dll")] public static extern bool SetProcessDPIAware();
[DllImport("user32.dll")] public static extern bool GetCursorPos(out System.Drawing.Point p);
[DllImport("user32.dll")] public static extern short GetAsyncKeyState(int vk);
"@ -ReferencedAssemblies System.Drawing
[void][SwoaTl.In]::SetProcessDPIAware()
$out = 'C:\Users\Public\swidd\touchlog.txt'
$t0 = Get-Date; $last = ''
while (((Get-Date) - $t0).TotalSeconds -lt 300) {
  $p = New-Object System.Drawing.Point
  [void][SwoaTl.In]::GetCursorPos([ref]$p)
  $dn = ([SwoaTl.In]::GetAsyncKeyState(1) -band 0x8000) -ne 0
  $now = '{0},{1}{2}' -f $p.X, $p.Y, $(if ($dn) { ' down' } else { '' })
  if ($now -ne $last) { Add-Content -Path $out -Value ((Get-Date).ToString('HH:mm:ss.fff') + ' ' + $now) -Encoding ascii; $last = $now }
  Start-Sleep -Milliseconds 100
}
'@
  Start-Process powershell.exe -ArgumentList @('-NoProfile', '-ExecutionPolicy', 'Bypass', '-WindowStyle', 'Hidden', '-File', $tl) -WindowStyle Hidden
  Sum 'W8B3 TOUCH: tap log on (swidd\touchlog.txt, 300 s)'
}
function Undo-TouchMap {
  $s = $script:TouchSaved
  $script:TouchSaved = $null
  Remove-Item -Path (Join-Path $IddDir 'iddscreen.txt') -Force -ErrorAction SilentlyContinue
  if (-not $s) { return }
  foreach ($n in $s.Set) {
    if ($s.Saved.ContainsKey($n)) { Set-ItemProperty -LiteralPath $DigimonKey -Name $n -Value $s.Saved[$n] -Type String }
    else { Remove-ItemProperty -LiteralPath $DigimonKey -Name $n -ErrorAction SilentlyContinue }
  }
  if (-not $s.KeyExisted) { Remove-Item -LiteralPath $DigimonKey -ErrorAction SilentlyContinue }
  Restart-Touch
  Start-Sleep -Seconds 3
  Show-Pointers 'undone'
}

function Invoke-IddPhase([string]$Tag, [string]$Cfg, [int]$Seconds, [int]$PerfSeconds = 0, [string]$Exclude = '', [switch]$Plain, [int]$HoldSeconds = 0) {
  Log ''
  Log ("=== IDD phase {0}: {1}" -f $Tag, $Cfg)
  $logFile = Join-Path $IddDir 'swidd.log'
  Remove-Item $logFile, (Join-Path $IddDir 'frame.bmp') -Force -ErrorAction SilentlyContinue
  Set-Content -Path (Join-Path $IddDir 'config.txt') -Value $Cfg -Encoding ascii
  $t0 = Get-Date
  $script:GuardOn = $HoldSeconds -gt 0
  $script:GuardBase = Get-GaveUpCount
  $script:GuardNoted = $script:GuardBase
  $script:GuardHit = $false
  try {
    Remove-Idd
    $r = [SwoaRender]::CreateRootDevice($IddHwId)
    Log "IDD create device: $r"
    if ($r -eq 'ok') {
      $r = [SwoaRender]::InstallDriver($IddHwId, (Join-Path $Here 'switchidd.inf'))
      Log "IDD install driver: $r"
    }
    foreach ($d in Get-IddDevices) { Log ("IDD device {0}: status {1}, problem {2}" -f $d.InstanceId, $d.Status, (Get-Problem $d.InstanceId)) }
    Log ("waiting {0} s (a second, virtual 1280x720 screen may appear; do not touch it)" -f $Seconds)
    for ($i = 5; $i -le $Seconds; $i += 5) {
      Start-Sleep -Seconds 5
      $n = 0
      if (Test-Path $logFile) { $n = @(Get-Content $logFile).Count }
      Log ("  {0,2} s: swidd.log {1} lines" -f $i, $n)
      if ($i -eq 5) {
        # 0.22.5: 0.22.4 showed the monitor arrives but Windows never turns it on.
        Log '  WDDM adapters now (D3DKMTEnumAdapters2):'
        foreach ($a in [SwoaRender]::Adapters()) { Log "    $a" }
        Log '  display paths now:'
        foreach ($l in [SwoaRender]::Paths()) { Log "    $l" }
        $idd = @(Get-CimInstance Win32_VideoController -ErrorAction SilentlyContinue | ForEach-Object { '{0} ({1}x{2})' -f $_.Name, $_.CurrentHorizontalResolution, $_.CurrentVerticalResolution })
        Log ('  video controllers: ' + ($idd -join '; '))
        $cm = @(Get-Content $logFile -ErrorAction SilentlyContinue | Where-Object { $_ -match 'CommitModes' })
        if ($cm.Count -eq 0) {
          $etl = $null
          if ($Tag -eq 'A') { $etl = Start-DxgEtw }
          $x = [SwoaRender]::Extend()
          Sum ("W8B1 $Tag EXTEND: SetDisplayConfig(SDC_TOPOLOGY_EXTEND) -> {0}" -f $x)
          Start-Sleep -Seconds 3
          if ($etl) { Stop-DxgEtw $etl }
          Log '  display paths after extend:'
          foreach ($l in [SwoaRender]::Paths()) { Log "    $l" }
        }
        if ($Cfg -match 'portrait=1') {
          # 0.26.11: SwitchIdd reports 720x1280 like the panel; turn it to landscape.
          Sum ("W8B3 $Tag PORTRAIT: " + [SwoaRender]::Orient('IddCx', 1))
          Start-Sleep -Seconds 3
        }
        if ($Plain) { Set-TouchToIdd }
        if ($PerfSeconds -gt 0 -and $Plain) {
          Invoke-PerfRun $Tag $PerfSeconds 'new' $logFile $Exclude
          # 0.26.0 (W8b3a): time to look at the Switch's screen and try the desktop.
          if ($HoldSeconds -gt 0) {
            if ($script:Apps) { Start-AppProfile }
            Log ("  the GPU desktop stays on the Switch's screen for {0} s more (try it: mouse, windows, Start menu)" -f $HoldSeconds)
            for ($h = 30; $h -le $HoldSeconds -and -not $script:GuardHit; $h += 30) {
              if (Wait-Guarded 30) { break }
              $pl = @(Get-Content $logFile -ErrorAction SilentlyContinue | Where-Object { $_ -match 'panel \d+ s:' } | Select-Object -Last 1)
              Log ("  hold {0,3} s: {1}" -f $h, ($pl -join ''))
              if ($script:Apps) { Send-Live ("hold {0} of {1} s" -f $h, $HoldSeconds) }
            }
            if ($script:Apps) { Stop-AppProfile }
          }
          break
        }
        if ($PerfSeconds -gt 0) { Invoke-PanelExperiment $Tag $logFile $Exclude; break }
      }
    }
    foreach ($d in Get-IddDevices) { Log ("IDD device {0}: status {1}, problem {2}" -f $d.InstanceId, $d.Status, (Get-Problem $d.InstanceId)) }
  } finally {
    Remove-Idd
    Undo-TouchMap
    if ($script:GuardOn -and (Test-Guard)) { Restart-Dwm }
    $script:GuardOn = $false
  }
  $il = @()
  if (Test-Path $logFile) { $il = @(Get-Content $logFile) }
  Copy-Item $logFile (Join-Path $IddDir ("swidd-{0}.log" -f $Tag)) -Force -ErrorAction SilentlyContinue
  if (Test-Path (Join-Path $IddDir 'frame.bmp')) { Move-Item (Join-Path $IddDir 'frame.bmp') (Join-Path $IddDir ("frame-{0}.bmp" -f $Tag)) -Force }
  Log ("--- swidd.log phase {0} ({1} lines)" -f $Tag, $il.Count)
  foreach ($l in @($il | Where-Object { $_ -notmatch 'stat \d+ s:' -or $PerfSeconds -eq 0 } | Select-Object -First 200)) { Log "  $l" }
  if ($PerfSeconds -gt 0) { foreach ($l in @($il | Where-Object { $_ -match 'stat \d+ s:' })) { Log "  $l" } }
  $P = "W8B1 $Tag"
  $arr = @($il | Where-Object { $_ -match 'IddCxMonitorArrival: 0x' })
  $assign = @($il | Where-Object { $_ -match 'AssignSwapChain: render adapter' })
  foreach ($l in @($arr | Select-Object -First 1)) { $Summary.Add(("idd {0}: {1}" -f $Tag, $l)) }
  if ($il.Count -eq 0) { Sum "$P RESULT FAIL (the IDD wrote no log: the driver did not load)" }
  elseif (@($arr | Where-Object { $_ -match 'Arrival: 0x00000000' }).Count -eq 0) { Sum "$P RESULT FAIL (the monitor did not arrive; see the Arrival line)" }
  elseif ($assign.Count -eq 0) { Sum "$P RESULT FAIL (monitor arrived, but Windows never gave it a swap chain)" }
  else {
    foreach ($a in @($assign | Select-Object -First 3)) { $Summary.Add(("idd {0}: {1}" -f $Tag, $a)) }
    if (@($assign | Where-Object { $_ -match '\(switchrender\)' }).Count -gt 0) { Sum "$P ADAPTER RESULT PASS (the swap chain is rendered on switchrender)" }
    else { Sum "$P ADAPTER RESULT INFO (Windows picked another render adapter)" }
    $fr = @($il | ForEach-Object { if ($_ -match 'frames (\d+)') { [int]$Matches[1] } })
    $maxf = (@($fr + 0) | Measure-Object -Maximum).Maximum
    $saved = @($il | Where-Object { $_ -match 'saved to' })
    if ($maxf -gt 0 -and $saved.Count -gt 0) { Sum ("$P FRAMES RESULT PASS ({0} frames; {1})" -f $maxf, (($saved[-1] -split 'frame.bmp ')[-1])) }
    elseif ($maxf -gt 0) { Sum ("$P FRAMES RESULT PARTIAL ({0} frames, none saved)" -f $maxf) }
    else { Sum "$P FRAMES RESULT FAIL (no frame arrived)" }
  }
  foreach ($l in @($il | Where-Object { $_ -match 'hr=0x[89A-F]|: 0x[C8]|not found' } | Select-Object -First 6)) { $Summary.Add(("idd {0}: {1}" -f $Tag, $l)) }
  try {
    $ev = @(Get-WinEvent -FilterHashtable @{ LogName = 'System'; StartTime = $t0 } -ErrorAction SilentlyContinue | Where-Object { $_.ProviderName -match 'DriverFrameworks' })
    if ($ev.Count -gt 0) { Sum ("$P UMDF events: {0} (host crashes {1})" -f $ev.Count, @($ev | Where-Object { $_.Id -eq 10110 }).Count) }
  } catch { }
}

function Invoke-Idd([switch]$Perf, [switch]$Fault, [switch]$Panel) {
  if ($Fault -or $Panel) { $Perf = [switch]$true }
  if ($Panel) {
    # 0.26.0 (W8b3a): switchdisplay 1.11.0 takes the IDD frames (escape 'SWDF').
    $dv = (Get-ItemProperty -Path 'HKLM:\SYSTEM\CurrentControlSet\Services\switchdisplay\Parameters' -ErrorAction SilentlyContinue).Version
    Sum ('switchdisplay version 0x{0:X}' -f [uint32]$dv)
    if ($null -eq $dv -or [uint32]$dv -lt 0x10B03) {
      Sum 'W8B3 STOPPED: switchdisplay is older than 1.11.3. Install the Switch-Display 1.11.3 kit (Install.cmd there), restart, then Install.cmd and Panel.cmd here.'
      return
    }
    # 0.26.11: switchdisplay 1.11.4 copies an unrotated frame without the CPU rotate.
    $script:Portrait = [uint32]$dv -ge 0x10B04
    Sum ('W8B3 portrait IDD monitor (Windows rotates, no CPU rotate): {0}' -f $script:Portrait)
    # 0.26.16: dwm.exe keeps the swrumd.dll it loaded in an earlier test; a new one is used
    # only after dwm.exe starts again.
    $old = @(Get-Process dwm -ErrorAction SilentlyContinue | ForEach-Object { try { $_.Modules } catch { } } | Where-Object { $_.ModuleName -eq 'swrumd.dll' })
    if ($old.Count -gt 0) {
      Sum ('W8B3 dwm.exe has swrumd.dll {0} loaded from an earlier test; restarting dwm.exe so it loads the installed one' -f $old[0].FileVersion)
      Restart-Dwm
      Start-Sleep -Seconds 5
    }
  }
  $umd = Join-Path $Sys 'swrumd.dll'
  if (-not (Test-Path $umd)) { Sum 'swrumd.dll is NOT in System32 (run Install.cmd first)'; return }
  # 0.24.1: the kit's swrumd.dll must be the one installed (0.24.0 ran with the old one).
  $kumd = Join-Path $Here 'swrumd.dll'
  if ((Test-Path $kumd) -and ((Get-FileHash $kumd).Hash -ne (Get-FileHash $umd).Hash)) {
    Sum 'swrumd.dll in System32 is NOT the one in this kit: restart Windows, run Install.cmd, then run this again.'
    return
  }
  $inf = Join-Path $Here 'switchidd.inf'
  if (-not (Test-Path $inf)) { Sum "missing: $inf"; return }
  $gk = 'HKLM:\SYSTEM\CurrentControlSet\Services\switchgpu\Parameters'
  $g = Get-ItemProperty -LiteralPath $gk -ErrorAction SilentlyContinue
  if ($g) { Sum ('switchgpu version 0x{0:X}' -f [uint32]$g.Version) }
  $sec = (Get-PnpDevice -ErrorAction SilentlyContinue | Where-Object { $_.Service -eq 'switchgpu' } | Select-Object -First 1)
  if ($sec) {
    $sd = (Get-PnpDeviceProperty -InstanceId $sec.InstanceId -KeyName 'DEVPKEY_Device_SecuritySDS' -ErrorAction SilentlyContinue).Data
    Log ('switchgpu device access: ' + $sd)
    if ($sd -notmatch 'S-1-5-90-0') { Sum 'GPU CHECK: switchgpu only lets administrators in; dwm.exe and the IDD host cannot use the GPU. Install the switchgpu 0.23.1 kit first.' }
  }
  $dwmBefore = @(Get-Process -Name dwm -ErrorAction SilentlyContinue | ForEach-Object { '{0}@{1:HH:mm:ss}' -f $_.Id, $_.StartTime })
  Log ('dwm.exe before: ' + ($dwmBefore -join ', '))
  $t0 = Get-Date
  if (-not (Test-Path $IddDir)) { New-Item -ItemType Directory -Force $IddDir | Out-Null }
  Get-ChildItem $IddDir -ErrorAction SilentlyContinue | Remove-Item -Force -ErrorAction SilentlyContinue
  Grant-Everyone $IddDir -Dir
  Remove-Item $UmdLog -Force -ErrorAction SilentlyContinue
  Start-Sleep -Milliseconds 800   # 0.26.23: swrumd 0.25.0 keeps the log open up to 500 ms
  Set-Content -Path $UmdLog -Value '' -Encoding ascii
  Grant-Everyone $UmdLog
  Set-Content -Path $DwmFile -Value '8' -Encoding ascii
  # 0.26.76 (flicker bisect): swrumd-dwmwarp.txt = DWM may not open GM20B (composes on WARP)
  if (Test-Path 'C:\Users\Public\swrumd-dwmwarp.txt') { Set-Content -Path $DwmFile -Value '0' -Encoding ascii; Log 'W8B3 DWM: swrumd-dwmwarp.txt: dwm.exe stays on WARP' }
  Grant-Everyone $DwmFile
  # 0.26.4: NVK fault diag (Mesa nvkmd/swgpu): with this file, dwm.exe and the IDD host keep
  # their last pushbuffers and VM_BINDs and write fault-<exe>-<pid>-<n>.txt here when the GPU
  # reports their context lost. Must exist before dwm.exe opens the GPU.
  # 0.26.5: only with -Diag (PanelDiag.cmd): two 0.26.4 runs with it never faulted.
  if ($Diag) { Set-Content -Path (Join-Path $IddDir 'swgpu-diag.txt') -Value 'on' -Encoding ascii; Sum 'W8B3 NVK FAULT DIAG: on' }
  Set-Content -Path $AllowFile -Value 'WUDFHost.exe' -Encoding ascii
  try {
    # 0.22.1: A = what we want (switchrender asked for, with EDID); B = the OS picks the
    # render adapter. If only B works, Windows refuses switchrender as an IDD render adapter.
    # 0.22.6: the switchrender LUID from D3DKMT (DXGI in the IDD host shows the IDD adapter under switchrender's name).
    $swl = ''
    foreach ($a in [SwoaRender]::Adapters()) { if ($a -match 'luid ([0-9A-F]{8}):([0-9A-F]{8}) .*SWITCHRENDER') { $swl = $Matches[1] + ':' + $Matches[2] } }
    Sum ('switchrender LUID (D3DKMT): ' + $(if ($swl) { $swl } else { 'not found' }))
    if ($Perf -and -not $swl) {
      # 0.24.4: 0.24.3 measured Microsoft Basic Render instead (the boot guard had blocked switchrender after a restart).
      Sum 'W8B2 STOPPED: switchrender is not running (after a restart run Install.cmd first, then Perf.cmd).'
      return
    }
    foreach ($n in 'FastPresents', 'FastFlags', 'Jobs', 'SubmitFlagsOr') { Remove-ItemProperty -Path $Key -Name $n -ErrorAction SilentlyContinue }
    if ($Panel) {
      $rc0 = Show-GpuRecovery 'start' $null
      $scr = (Get-ScreenNames) -join ','
      Log ('screens before the IDD: ' + $scr)
      Log ''
      Log '=== W8B3 phase P: the desktop composed on GM20B goes to the Switch screen (120 s load window, timer 1 ms from 60 s; then 240 s to try it)'
      # 0.26.74 (flicker): swidd-hz60.txt = the IDD monitor at 60 Hz (DWM's animation clock)
      $hzP = $(if (Test-Path 'C:\Users\Public\swidd-hz60.txt') { 'hz=60 ' } else { 'hz=120 ' })
      # 0.26.77: with swrumd-dwmwarp.txt the IDD asks for no render adapter (DWM composes it on WARP)
      $rP = $(if (Test-Path 'C:\Users\Public\swrumd-dwmwarp.txt') { 'render=0 ' } else { 'render=1 ' })
      $cfgP = $rP + "edid=1 type=hdmi save=0 panel=1 " + $hzP + $(if ($script:Portrait) { 'portrait=1 ' } else { '' }) + "luid=" + $swl
      if ($script:Quick) {
        # 0.26.19: PanelQuick - timer 1 ms from the start, 120 s measured, no 240 s hold (about 4 min instead of 10)
        Log '    (PanelQuick: timer 1 ms from the start, no hold time)'
        $script:TimerAt = 0
        Set-Timer1ms
        # 0.26.50: the automatic run is shorter (120 s of input, 5 s perf) - same input every time
        if ($script:Auto) { Invoke-IddPhase 'P' $cfgP 380 5 $scr -Plain -HoldSeconds 120 }
        elseif ($script:Apps) { Invoke-IddPhase 'P' $cfgP 380 30 $scr -Plain -HoldSeconds 240 }
        else { Invoke-IddPhase 'P' $cfgP 380 120 $scr -Plain -HoldSeconds 0 }
      } else {
        $script:TimerAt = 60
        Invoke-IddPhase 'P' $cfgP 380 120 $scr -Plain -HoldSeconds 240
      }
      Clear-Timer1ms
      $script:TimerAt = 0
      foreach ($l in @(Get-Content $UmdLog -ErrorAction SilentlyContinue | Where-Object { $_ -match 'dwm.exe: dxgi: kernel present #\d+ timing' })) { Sum ('W8B3 dwm ' + ($l -replace '^.*kernel present ', 'present ')) }
      # 0.26.18: swrumd 0.23.0 makes the kernel present on its own thread after a fence.
      foreach ($l in @(Get-Content $UmdLog -ErrorAction SilentlyContinue | Where-Object { $_ -match 'dwm.exe: dxgi: present thread' } | Select-Object -Last 12)) { Sum ('W8B3 dwm ' + ($l -replace '^.*dxgi: ', '')) }
      [void](Show-GpuRecovery 'P' $rc0)
      $dk = Get-ItemProperty -Path 'HKLM:\SYSTEM\CurrentControlSet\Services\switchdisplay\Parameters' -ErrorAction SilentlyContinue
      Sum ('W8B3 switchdisplay: IDD frames shown {0}, skipped {1}, errors {2} (last 0x{3:X8}), copy avg {4} us (lock {5}, rotate {6}, flip {7} us avg); GPU copy engine frames {8}, fails {9} (last 0x{10:X8})' -f $dk.IddFrames, $dk.IddSkipped, $dk.IddErrors, [uint32]$dk.IddLastStatus, $dk.IddCopyUsAvg, $dk.IddLockUsAvg, $dk.IddRotUsAvg, $dk.IddFlipUsAvg, $dk.IddGpuFrames, $dk.IddGpuFails, [uint32]$dk.IddGpuLastStatus)
      if ($null -ne $dk.FlipPauses) { Sum ('W8B3 switchdisplay: FLIP WAIT {0}: {1} flips, {2} pauses, avg {3} us each' -f $(if ($dk.FlipOldWait -eq 1) { 'old way' } else { 'new way' }), $dk.FlipWaits, $dk.FlipPauses, $dk.FlipPauseUsAvg) }
      if ($null -ne $dk.IddGpuBusyWaits) { Sum ('W8B3 switchdisplay: GPU gate busy: {0} frames waited, avg {1} us, {2} gave up' -f $dk.IddGpuBusyWaits, $dk.IddGpuBusyUsAvg, $dk.IddGpuBusyLost) }
      $pl = @(Get-Content (Join-Path $IddDir 'swidd-P.log') -ErrorAction SilentlyContinue | Where-Object { $_ -match 'panel' })
      foreach ($l in @($pl | Select-Object -First 6)) { Sum ('W8B3 idd ' + $l) }
      foreach ($l in @($pl | Select-Object -Last 2)) { Sum ('W8B3 idd ' + $l) }
      foreach ($l in @($pl | Where-Object { $_ -match 'race check' } | Select-Object -Last 4)) { Sum ('W8B3 RACE ' + $l) }
      foreach ($l in @($pl | Where-Object { $_ -match 'flash' } | Select-Object -Last 12)) { Sum ('W8B3 FLASH ' + $l) }
      foreach ($l in @($pl | Where-Object { $_ -match 'flash catcher:' } | Select-Object -Last 1)) { Sum ('W8B3 FLASH ' + $l) }
      if ([int]$dk.IddFrames -gt 0) { Sum 'W8B3 PANEL RESULT PASS (frames from the GPU desktop reached the Switch screen; check what you saw)' }
      else { Sum 'W8B3 PANEL RESULT FAIL (no IDD frame reached the Switch screen)' }
    } elseif ($Fault) {
      Set-Content -Path $DwmFile -Value '40' -Encoding ascii
      $rc0 = Show-GpuRecovery 'start' $null
      $scr = (Get-ScreenNames) -join ','
      Log ('screens before the IDD: ' + $scr)
      Invoke-FaultTest $swl $scr
      [void](Show-GpuRecovery 'end' $rc0)
    } elseif ($Perf) {
      # 0.24.0 (W8b2): M = the main screen as today (DWM on the CPU, WARP), no IDD;
      # A = the IDD composed on switchrender for 10 min.
      # 0.24.1: phase B (dwm.exe refused) removed: DWM crashed again and again
      # (dwmcore 0x8898008d) instead of falling back to WARP. The load window goes on
      # the NEW screen (0.24.0 picked "not primary", but Windows made the IDD primary).
      $rc0 = Show-GpuRecovery 'start' $null
      Log ''
      Log '=== W8B2 phase M: load window on the main screen (DWM composes it on the CPU)'
      $mlog = Join-Path $IddDir 'swidd-none.log'
      Invoke-PerfRun 'M' 60 'primary' $mlog
      $scr = (Get-ScreenNames) -join ','
      Log ('screens before the IDD: ' + $scr)
      # 0.25.2: no BMP saves while measuring (3 of 3 MMU faults came right after one).
      Invoke-IddPhase 'A' ("render=1 edid=1 type=hdmi save=0 luid=" + $swl) 620 360 $scr
      [void](Show-GpuRecovery 'A' $rc0)
    } else {
      Invoke-IddPhase 'A' ("render=1 edid=1 type=hdmi luid=" + $swl) 40
      Invoke-IddPhase 'B' 'render=0 edid=1 type=hdmi' 30
    }
  } finally {
    Clear-Timer1ms
    Remove-Idd
    Remove-Item (Join-Path $IddDir 'swgpu-diag.txt') -Force -ErrorAction SilentlyContinue
    $ff = @(Get-ChildItem $IddDir -Filter 'fault-*.txt' -ErrorAction SilentlyContinue)
    if ($Diag -and $ff.Count -eq 0) { Sum 'W8B3 NVK FAULT DIAG: no fault file (no context was lost, or the diag did not run)' }
    foreach ($f in $ff) {
      Sum ('W8B3 NVK FAULT DIAG: {0} ({1} KB), sent as swidd-{0}' -f $f.Name, [int]($f.Length / 1024))
      foreach ($l in @(Get-Content $f.FullName -TotalCount 2)) { Sum ('  ' + $l) }
    }
    Remove-Item $AllowFile -Force -ErrorAction SilentlyContinue
    if (Test-Path 'C:\Users\Public\swgpu-anim-restore.txt') {
      $rb = (Get-Content 'C:\Users\Public\swgpu-anim-restore.txt' -TotalCount 1)
      [void](Set-UiAnimations ($rb -ne '0'))
      Remove-Item 'C:\Users\Public\swgpu-anim-restore.txt' -Force -ErrorAction SilentlyContinue
    }
    $left = if (Test-Path $DwmFile) { (Get-Content $DwmFile -TotalCount 1) } else { '?' }
    Remove-Item $DwmFile -Force -ErrorAction SilentlyContinue
    Log ("IDD removed; swrumd-allow.txt removed: {0}; swrumd-dwm.txt removed: {1} (dwm opens left: {2})" -f (-not (Test-Path $AllowFile)), (-not (Test-Path $DwmFile)), $left)
  }
  Start-Sleep -Seconds 3
  $dwmAfter = @(Get-Process -Name dwm -ErrorAction SilentlyContinue | ForEach-Object { '{0}@{1:HH:mm:ss}' -f $_.Id, $_.StartTime })
  Log ('dwm.exe after: ' + ($dwmAfter -join ', '))
  # 0.25.1/0.25.2: switchrender 0.7.2 completes empty packets (presents) without a GPU job.
  $rp = Get-ItemProperty -Path $Key -ErrorAction SilentlyContinue
  $fp = $rp.FastPresents
  if ($null -ne $fp) { Sum ("W8B2 switchrender: empty packets completed without a GPU job: about {0} (written every 300), flags 0x{1:X8}" -f $fp, [uint32]$rp.FastFlags) }
  else { Sum 'W8B2 switchrender: no packet was completed without a GPU job (switchrender older than 0.7.2, or none)' }
  if ($null -ne $rp.Jobs) { Sum ("W8B2 switchrender: jobs about {0}, submit flags seen (OR) 0x{1:X8}" -f $rp.Jobs, [uint32]$rp.SubmitFlagsOr) }
  if (($dwmAfter -join ',') -ne ($dwmBefore -join ',')) { Sum ('DWM RESTARTED during the test (before ' + ($dwmBefore -join ', ') + ', after ' + ($dwmAfter -join ', ') + ')') }

  # swrumd.log: what dwm.exe and the IDD host did.
  $ul = @()
  if (Test-Path $UmdLog) { $ul = @(Get-Content $UmdLog | Where-Object { $_ -match ' (dwm|WUDFHost)\.exe: ' }) }
  foreach ($pn in 'dwm', 'WUDFHost') {
    $lines = @($ul | Where-Object { $_ -match (' ' + $pn + '\.exe: ') })
    $open = @($lines | Where-Object { $_ -match 'OpenAdapter' }).Count
    $dev = @($lines | Where-Object { $_ -match ': CreateDevice ->' }).Count
    $refused = @($lines | Where-Object { $_ -match 'refused' }).Count
    Sum ("W8B1 UMD {0}.exe: {1} log lines, OpenAdapter {2}x, CreateDevice {3}x, refused {4}x" -f $pn, $lines.Count, $open, $dev, $refused)
    $stubs = @($lines | Where-Object { $_ -match ': (dev|dxgi) \w+ #1$' -and $_ -notmatch ': dev Calc' } | ForEach-Object { ($_ -split ': ')[-1] -replace ' #1$', '' })
    if ($stubs.Count -gt 0) { Sum ("W8B1 UMD {0}.exe STUBS CALLED: {1}" -f $pn, ($stubs -join ', ')) }
    # 0.23.0: dwm.exe presents the IDD frame through the kernel (pfnPresentCb).
    $kp = @($lines | Where-Object { $_ -match 'kernel present|CreateContextCb|hang watchdog' })
    # 0.24.0 (W8b2): the per-300-presents timing lines of dwm.exe.
    $tm = @($lines | Where-Object { $_ -match 'kernel present #\d+ timing' })
    if ($tm.Count -gt 0) {
      Sum ("W8B2 UMD {0}.exe present timing: {1} lines (first and last below)" -f $pn, $tm.Count)
      foreach ($l in @(@($tm | Select-Object -First 1) + @($tm | Select-Object -Last 2))) { $Summary.Add(("umd {0}: {1}" -f $pn, ($l -replace '^.*timing', 'timing'))) }
    }
    if ($kp.Count -gt 0) {
      $kok = @($kp | Where-Object { $_ -match 'kernel present #\d+ alloc .* -> 0x00000000' }).Count
      Sum ("W8B1 UMD {0}.exe KERNEL PRESENT: {1} lines, {2} logged presents OK" -f $pn, $kp.Count, $kok)
      foreach ($l in @($kp | Select-Object -First 6)) { $Summary.Add(("umd {0}: {1}" -f $pn, $l)) }
    }
    foreach ($l in $lines) { if ($l -match 'hr=0x[89A-F]|-> 0x[89A-F]|fail|error|E_') { $Summary.Add(("umd {0}: {1}" -f $pn, $l)) } }
  }
  Log ("--- swrumd.log lines from dwm.exe / WUDFHost.exe: {0} (first 400 below)" -f $ul.Count)
  foreach ($l in @($ul | Select-Object -First 400)) { Log "  $l" }
  try {
    $ev = @(Get-WinEvent -FilterHashtable @{ LogName = 'Application'; StartTime = $t0 } -ErrorAction SilentlyContinue | Where-Object { $_.Id -in 1000, 1001, 1002 -and $_.Message -match 'dwm\.exe|WUDFHost\.exe|switchidd|swrumd' })
    foreach ($e in $ev) { Sum ('event ' + $e.Id + ' ' + $e.ProviderName + ': ' + (($e.Message -split "`n")[0..3] -join ' | ')) }
    $ev = @(Get-WinEvent -FilterHashtable @{ LogName = 'System'; StartTime = $t0 } -ErrorAction SilentlyContinue | Where-Object { $_.ProviderName -match 'DriverFrameworks|Display|dxgkrnl' -or $_.Message -match 'switchidd|WUDF' })
    foreach ($e in @($ev | Select-Object -First 20)) { Log ('system event ' + $e.Id + ' ' + $e.ProviderName + ': ' + (($e.Message -split "`n")[0])) }
  } catch { }
}

function Get-KmtResult([string]$Text) {
  if ($Text -match 'KMTTEST RESULT (\d+)/(\d+) passed') { return @([int]$Matches[1], [int]$Matches[2]) }
  return @(0, -1)
}

# ---------------- 0.26.112: the GPU desktop at every sign-in (SwitchCenter "GPU desktop" switch).
# SwitchCenter registers a task that runs "Render.ps1 -Mode Desktop" at sign-in from $DeskDir
# (Install copies the kit there). Desktop does what PanelQuick does without the measuring:
# switchrender loads once (boot guard kept), SwitchIdd shows the desktop composed on GM20B on the
# panel, touch and the primary screen follow it, and the run stays to watch: if DWM loses the GPU
# the IDD is removed and the screen goes back to the CPU. A crash or an unfinished start turns it
# off until the switch is turned on again (state.txt).
$DeskDir = 'C:\ProgramData\SwitchWOA\GpuDesktop'
$DeskState = Join-Path $DeskDir 'state.txt'
$DeskStop = Join-Path $DeskDir 'stop.txt'
function Copy-DesktopFiles {
  if (-not (Test-Path $DeskDir)) { New-Item -ItemType Directory -Force $DeskDir | Out-Null }
  foreach ($f in 'Render.ps1', 'switchidd.inf', 'switchidd.dll', 'switchidd.cat') {
    $src = Join-Path $Here $f
    if (Test-Path $src) { Copy-Item $src (Join-Path $DeskDir $f) -Force }
  }
  Log ('GPU desktop files copied to ' + $DeskDir)
}
function Set-DeskState([string]$s) {
  if (-not (Test-Path $DeskDir)) { New-Item -ItemType Directory -Force $DeskDir | Out-Null }
  Set-Content -Path $DeskState -Value ((Get-Date -Format 'yyyy-MM-dd HH:mm:ss') + ' ' + $s) -Encoding ascii
  Log ('state: ' + $s)
}
function Get-DeskState { if (Test-Path $DeskState) { return (Get-Content $DeskState -TotalCount 1) } return '' }
# removes the touch maps to SwitchIdd's monitor (EDID SSO0001) left by a run that did not undo them
function Clear-StaleTouchMap {
  $k = Get-Item -LiteralPath $DigimonKey -ErrorAction SilentlyContinue
  if (-not $k) { return $false }
  $n = 0
  foreach ($v in $k.GetValueNames()) {
    if ([string]$k.GetValue($v) -like '*DISPLAY#SSO0001#*') { Remove-ItemProperty -LiteralPath $DigimonKey -Name $v -ErrorAction SilentlyContinue; $n++ }
  }
  if ($n) { Log ("removed {0} old touch map(s) to the IDD screen" -f $n) }
  return ($n -gt 0)
}
function Clear-DesktopFiles {
  Remove-Item $AllowFile, $DwmFile -Force -ErrorAction SilentlyContinue
  Remove-Item (Join-Path $IddDir 'config.txt') -Force -ErrorAction SilentlyContinue
}
function Invoke-Desktop {
  if (-not (Test-Path $DeskDir)) { New-Item -ItemType Directory -Force $DeskDir | Out-Null }
  $script:Log = Join-Path $DeskDir 'desktop.log'
  $script:FastPnp = $true
  if ((Test-Path $script:Log) -and (Get-Item $script:Log).Length -gt 1MB) { Move-Item $script:Log (Join-Path $DeskDir 'desktop-old.log') -Force }
  Log ''
  Log ("=== GPU desktop start {0:yyyy-MM-dd HH:mm:ss} (Render.ps1 0.26.116)" -f (Get-Date))
  $mx = New-Object System.Threading.Mutex($false, 'Global\SwitchWOA-GpuDesktop')
  $got = $false
  try { $got = $mx.WaitOne(0) } catch [System.Threading.AbandonedMutexException] { $got = $true }
  if (-not $got) { Log 'already running'; return }
  Remove-Item $DeskStop -Force -ErrorAction SilentlyContinue
  $prev = Get-DeskState
  Log ('previous state: ' + $prev)
  if ($prev -match ' failed') { Log 'off after a failure; turn the switch on again in SwitchCenter'; return }
  if ($prev -match ' off$') { Log 'switched off'; return }
  if ($prev -match '^(\S+ \S+) (starting|running)') {
    $since = [datetime]$Matches[1]
    $crash = @(Get-WinEvent -FilterHashtable @{ LogName = 'System'; StartTime = $since; Id = 41, 1001 } -ErrorAction SilentlyContinue |
               Where-Object { $_.ProviderName -match 'Kernel-Power|WER-SystemErrorReporting|BugCheck' })
    if ($crash.Count) { Set-DeskState ('failed: Windows stopped unexpectedly at ' + $crash[0].TimeCreated.ToString('yyyy-MM-dd HH:mm:ss') + ' while the GPU desktop was on'); return }
    if ($Matches[2] -eq 'starting') { Set-DeskState 'failed: the last start did not finish'; return }
  }
  $script:Stamp = $true
  # let the shell settle after sign-in: explorer.exe running for 8 s (no wait when switched on later)
  for ($w = 0; $w -lt 60; $w++) {
    $ex = @(Get-Process -Name explorer -ErrorAction SilentlyContinue | Where-Object { $_.SessionId -eq (Get-Process -Id $PID).SessionId })
    if ($ex.Count -and ((Get-Date) - ($ex | Sort-Object StartTime | Select-Object -First 1).StartTime).TotalSeconds -ge 8) { break }
    Start-Sleep -Seconds 1
  }
  Log ('waited for the shell: ' + $w + ' s')
  Set-DeskState 'starting'
  $dv = (Get-ItemProperty -Path 'HKLM:\SYSTEM\CurrentControlSet\Services\switchdisplay\Parameters' -ErrorAction SilentlyContinue).Version
  if ($null -eq $dv -or [uint32]$dv -lt 0x10B07) { Set-DeskState ('failed: switchdisplay 1.11.7 or newer is needed (now 0x{0:X})' -f [uint32]$dv); return }
  if (-not (Test-Path (Join-Path $Sys 'swrumd.dll'))) { Set-DeskState 'failed: swrumd.dll is not installed (run the render kit Install.cmd)'; return }
  if (-not (Test-Path (Join-Path $DeskDir 'switchidd.inf'))) { Set-DeskState 'failed: switchidd.inf is missing in the GPU desktop folder (run the render kit Install.cmd)'; return }
  $rd = @(Get-RenderDevices)
  if (-not $rd.Count) { Set-DeskState 'failed: switchrender is not installed (run the render kit Install.cmd)'; return }
  $swl = ''
  foreach ($a in [SwoaRender]::Adapters()) { if ($a -match 'luid ([0-9A-F]{8}):([0-9A-F]{8}) .*SWITCHRENDER') { $swl = $Matches[1] + ':' + $Matches[2] } }
  if (-not $swl) {
    Log ('switchrender not running; loading it once (' + $rd[0].InstanceId + ')')
    $r = Restart-Render $rd[0].InstanceId
    Log ("  status {0}, problem {1}, listed {2}" -f $r.Status, $r.Problem, $r.Listed)
    foreach ($a in [SwoaRender]::Adapters()) { if ($a -match 'luid ([0-9A-F]{8}):([0-9A-F]{8}) .*SWITCHRENDER') { $swl = $Matches[1] + ':' + $Matches[2] } }
  }
  if (-not $swl) { Set-DeskState 'failed: switchrender did not start'; return }
  Log ('switchrender LUID ' + $swl)
  if (-not (Test-Path $IddDir)) { New-Item -ItemType Directory -Force $IddDir | Out-Null }
  Grant-Everyone $IddDir -Dir
  Remove-Item $UmdLog -Force -ErrorAction SilentlyContinue
  Set-Content -Path $UmdLog -Value '' -Encoding ascii
  Grant-Everyone $UmdLog
  Set-Content -Path $DwmFile -Value '8' -Encoding ascii
  Grant-Everyone $DwmFile
  # 0.26.115: Explorer draws on GM20B too. On WARP its XAML parts (top bar, Home) stayed blank on
  # the GPU desktop: the in-process composition (dwmcorei.dll) wants DWM's adapter and never falls back.
  Set-Content -Path $AllowFile -Value @('WUDFHost.exe', 'explorer.exe') -Encoding ascii
  if (Clear-StaleTouchMap) { Restart-Touch; Start-Sleep -Seconds 3 }
  Set-Timer1ms
  $cfg = 'render=1 edid=1 type=hdmi save=0 panel=1 hz=120 portrait=1 desktop=1 boot={0} luid={1}' -f [SwoaRender]::BootStamp(), $swl
  Set-Content -Path (Join-Path $IddDir 'config.txt') -Value $cfg -Encoding ascii
  Log ('IDD config: ' + $cfg)
  $logFile = Join-Path $IddDir 'swidd.log'
  Remove-Item $logFile -Force -ErrorAction SilentlyContinue
  Remove-Idd
  $r = [SwoaRender]::CreateRootDevice($IddHwId)
  Log "IDD create device: $r"
  if ($r -eq 'ok') { $r = [SwoaRender]::InstallDriver($IddHwId, (Join-Path $DeskDir 'switchidd.inf')); Log "IDD install driver: $r" }
  $dk0 = [int](Get-ItemProperty -Path 'HKLM:\SYSTEM\CurrentControlSet\Services\switchdisplay\Parameters' -ErrorAction SilentlyContinue).IddFrames
  $arrived = $false
  for ($i = 0; $i -lt 120 -and -not $arrived; $i++) {
    Start-Sleep -Milliseconds 250
    $arrived = @(Get-Content $logFile -ErrorAction SilentlyContinue | Where-Object { $_ -match 'IddCxMonitorArrival: 0x00000000' }).Count -gt 0
  }
  if (-not $arrived) { Remove-Idd; Clear-DesktopFiles; Set-DeskState 'failed: the IDD monitor did not arrive'; return }
  Log 'IDD monitor arrived'
  $cm = $false
  for ($i = 0; $i -lt 12 -and -not $cm; $i++) {
    $cm = @(Get-Content $logFile -ErrorAction SilentlyContinue | Where-Object { $_ -match 'CommitModes' }).Count -gt 0
    if (-not $cm) { Start-Sleep -Milliseconds 250 }
  }
  if (-not $cm) {
    Log ('extend: ' + [SwoaRender]::Extend())
    Start-Sleep -Seconds 3
  }
  Log ('portrait: ' + [SwoaRender]::Orient('IddCx', 1))
  Start-Sleep -Seconds 1
  $script:TouchMap = $true
  $script:IddPrimary = $true
  Set-TouchToIdd
  # the panel must be getting frames from the IDD within 30 s
  $ok = $false
  for ($i = 0; $i -lt 60 -and -not $ok; $i++) {
    Start-Sleep -Milliseconds 500
    $dk = [int](Get-ItemProperty -Path 'HKLM:\SYSTEM\CurrentControlSet\Services\switchdisplay\Parameters' -ErrorAction SilentlyContinue).IddFrames
    $ok = $dk -ne $dk0
  }
  if (-not $ok) { Log 'no IDD frame reached the panel'; Stop-DesktopNow; Set-DeskState 'failed: no frame reached the Switch screen'; return }
  # Explorer started before the GPU desktop: start it again so it loads swrumd on switchrender
  Restart-UserExplorer
  $script:ExplorerOnGpu = $true
  $script:ExSeen = @{}
  foreach ($p in @(Get-Process explorer -ErrorAction SilentlyContinue)) { $script:ExSeen[$p.Id] = 1 }
  $script:ExNew = 0
  Set-DeskState 'running'
  $script:GuardOn = $true
  $script:GuardBase = Get-GaveUpCount
  $script:GuardNoted = $script:GuardBase
  $script:GuardHit = $false
  $tick = 0
  $proof = $null
  while ($true) {
    Start-Sleep -Seconds 5
    $tick++
    if ($tick % 6 -eq 1) { $proof = Write-GpuCheck $proof ($tick % 60 -eq 7) }
    # apps-0283 guard: Explorer that keeps restarting goes back to WARP
    if ($script:ExplorerOnGpu) {
      foreach ($p in @(Get-Process explorer -ErrorAction SilentlyContinue)) { if (-not $script:ExSeen.ContainsKey($p.Id)) { $script:ExSeen[$p.Id] = 1; $script:ExNew++ } }
      if ($script:ExNew -ge 3) {
        Log ('Explorer started again ' + $script:ExNew + ' times: it goes back to the CPU (WARP)')
        Set-Content -Path $AllowFile -Value 'WUDFHost.exe' -Encoding ascii
        $script:ExplorerOnGpu = $false
        Restart-UserExplorer
      }
    }
    if (Test-Path $DeskStop) { Log 'stop requested'; Remove-Item $DeskStop -Force -ErrorAction SilentlyContinue; Stop-DesktopNow; Set-DeskState 'off'; break }
    if (-not @(Get-IddDevices).Count) { Log 'the IDD was removed by something else (a test kit?); not watching any more'; Undo-TouchMap; Set-DeskState 'stopped: the IDD was removed by something else'; break }
    if (Test-Guard) { Stop-DesktopNow; Restart-Dwm; Set-DeskState 'failed: DWM lost the GPU, the screen went back to the CPU'; break }
  }
  Clear-Timer1ms
}
# 0.26.113: proof that the GM20B draws the desktop, every 30 s in gpu-check.txt (and every 5 min in
# desktop.log): GPU command submissions per second that switchgpu took (H3Stats, per process; DWM
# draws through DXVK/NVK straight into switchgpu), frames/s that reached the panel from the IDD
# (switchdisplay IddFrames) and whether dwm.exe opened switchrender.
function Get-GpuExecs {
  $v = Get-GpuStats
  $r = @{ All = [int64]0; Dwm = [int64]0; Ok = ($null -ne $v) }
  if ($null -eq $v) { return $r }
  $dwmIds = @(Get-Process -Name dwm -ErrorAction SilentlyContinue | ForEach-Object { $_.Id })
  for ($k = 0; $k -lt 16; $k++) {
    $o = 24 + 16 * $k
    if ($o + 10 -ge $v.Length) { break }
    $n = [int64]$v[$o + 10]
    $r.All += $n
    if ($dwmIds -contains [int]$v[$o]) { $r.Dwm += $n }
  }
  return $r
}
function Write-GpuCheck($Prev, [bool]$ToLog) {
  $now = Get-Date
  $ex = Get-GpuExecs
  $fr = [int64](Get-ItemProperty -Path 'HKLM:\SYSTEM\CurrentControlSet\Services\switchdisplay\Parameters' -ErrorAction SilentlyContinue).IddFrames
  $dwm = @(Select-String -Path $UmdLog -Pattern 'dwm.exe:' -SimpleMatch -ErrorAction SilentlyContinue | Select-Object -First 1).Count -gt 0
  $cur = @{ T = $now; All = $ex.All; Dwm = $ex.Dwm; Frames = $fr }
  if ($Prev) {
    $dt = ($now - $Prev.T).TotalSeconds
    if ($dt -gt 0) {
      $as = [math]::Max(0, ($ex.All - $Prev.All)) / $dt
      $ds = [math]::Max(0, ($ex.Dwm - $Prev.Dwm)) / $dt
      $fs = [math]::Max(0, ($fr - $Prev.Frames)) / $dt
      $verdict = if (-not $ex.Ok) { 'UNKNOWN: switchgpu gives no statistics (0.23.10 or newer is needed)' } elseif ($dwm -and $ds -gt 0) { 'YES: the GM20B GPU is drawing the desktop' } elseif ($dwm -and $fs -eq 0) { 'IDLE: nothing on the screen changed in the last 30 s' } else { 'NO: DWM sent no work to the GPU in the last 30 s' }
      $t = @(
        ('GPU check {0:yyyy-MM-dd HH:mm:ss} (every 30 s)' -f $now),
        ('GPU drawing: ' + $verdict),
        ('GPU command submissions from dwm.exe: {0:N1} per second ({1:N1} from all programs)' -f $ds, $as),
        ('frames sent to the Switch screen: {0:N1} per second' -f $fs),
        ('dwm.exe uses the switchrender GPU driver: ' + $(if ($dwm) { 'yes' } else { 'no' }))
      )
      Set-Content -Path (Join-Path $DeskDir 'gpu-check.txt') -Value $t -Encoding ascii
      if ($ToLog) { Log ('GPU check: dwm submissions {0:N1}/s (all {1:N1}/s), panel frames {2:N1}/s, dwm on switchrender {3}' -f $ds, $as, $fs, $dwm) }
    }
  }
  return $cur
}
function Stop-DesktopNow {
  Remove-Idd
  Undo-TouchMap
  if (Clear-StaleTouchMap) { Restart-Touch }
  Clear-DesktopFiles
  # Explorer on switchrender would keep drawing for a DWM that is no longer there
  if ($script:ExplorerOnGpu) { $script:ExplorerOnGpu = $false; Restart-UserExplorer }
}
# 0.26.115: Explorer again, as the signed-in user without elevation (this script runs elevated, and
# Windows does not start Explorer again by itself after it was stopped): a one-time interactive task.
function Restart-UserExplorer {
  $user = [Security.Principal.WindowsIdentity]::GetCurrent().Name
  $old = @(Get-Process explorer -ErrorAction SilentlyContinue)
  $old | Stop-Process -Force -ErrorAction SilentlyContinue
  Start-Sleep -Seconds 2
  if (Get-Process explorer -ErrorAction SilentlyContinue) { Log 'Explorer: Windows started it again'; return }
  $tn = 'SwitchWOA-ExplorerAgain'
  try {
    $act = New-ScheduledTaskAction -Execute (Join-Path $env:WINDIR 'explorer.exe')
    $pr = New-ScheduledTaskPrincipal -UserId $user -LogonType Interactive -RunLevel Limited
    Register-ScheduledTask -TaskName $tn -Action $act -Principal $pr -Force -ErrorAction Stop | Out-Null
    Start-ScheduledTask -TaskName $tn -ErrorAction Stop
    $up = $false
    for ($i = 0; $i -lt 20 -and -not $up; $i++) { Start-Sleep -Milliseconds 500; $up = [bool](Get-Process explorer -ErrorAction SilentlyContinue) }
    Unregister-ScheduledTask -TaskName $tn -Confirm:$false -ErrorAction SilentlyContinue
    Log ('Explorer: started again for ' + $user + ' (' + $(if ($up) { 'running' } else { 'NOT running' }) + ')')
    if ($up) { return }
  } catch { Log ('Explorer: the task failed: ' + $_.Exception.Message) }
  Start-Process (Join-Path $env:WINDIR 'explorer.exe')
  Log 'Explorer: started directly (fallback)'
}
function Stop-Desktop {
  if (-not (Test-Path $DeskDir)) { New-Item -ItemType Directory -Force $DeskDir | Out-Null }
  $script:Log = Join-Path $DeskDir 'desktop.log'
  Log ("=== GPU desktop stop {0:yyyy-MM-dd HH:mm:ss}" -f (Get-Date))
  $mx = New-Object System.Threading.Mutex($false, 'Global\SwitchWOA-GpuDesktop')
  $got = $false
  try { $got = $mx.WaitOne(0) } catch [System.Threading.AbandonedMutexException] { $got = $true }
  if (-not $got) {
    # a Desktop run is watching: ask it to stop and wait
    Set-Content -Path $DeskStop -Value 'stop' -Encoding ascii
    try { $got = $mx.WaitOne(30000) } catch [System.Threading.AbandonedMutexException] { $got = $true }
  }
  if ($got) { $mx.ReleaseMutex() }
  if (@(Get-IddDevices).Count) { Stop-DesktopNow }
  else { if (Clear-StaleTouchMap) { Restart-Touch } ; Clear-DesktopFiles }
  Set-DeskState 'off'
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
    if (Set-TdrDelay) {
      Sum 'TDR wait raised to 10 s (TdrDelay). Restart Windows, then run Install.cmd again. Nothing was installed this time.'
      break
    }
    Remove-Old
    Remove-Item $SeqFile -Force -ErrorAction SilentlyContinue
    if (Test-Path $Key) { Remove-Item -Path $Key -Recurse -Force -ErrorAction SilentlyContinue }
    # Boot guard (0.3.3+): the driver loads only while LoadsLeft > 0 and uses one per load.
    New-Item -Path $Key -Force | Out-Null
    Set-ItemProperty -Path $Key -Name LoadsLeft -Value 1 -Type DWord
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
    Copy-DesktopFiles
  }
  'Status' { Show-Status }
  'Desktop' { Invoke-Desktop }
  'DesktopStop' { Stop-Desktop }
  'Kmt' {
    Show-Status
    $t = Invoke-Kmt @('-v') 'kmt'
    if ($t -match 'STEP render_fence_complete: PASS') { Sum 'W5A SUBMIT RESULT PASS (3 renders reached SubmitCommand and their fences completed)' }
    elseif ($t -match 'STEP render') { Sum 'W5A SUBMIT RESULT FAIL (see the render steps above)' }
    if ($t -match 'STEP render_on_gpu: PASS') { Sum 'W5B GPU RESULT PASS (the jobs ran on the GM20B through switchgpu and the GPU wrote the results)' }
    elseif ($t -match 'STEP render_on_gpu: FAIL') { Sum 'W5B GPU RESULT FAIL (see gpu_state / gpu_status above; switchgpu 0.22.0 or newer is needed)' }
  }
  'Tdr' {
    # T1 (user approved 2026-12-06): show the 4 stop code parameters on the blue screen.
    $cck = 'HKLM:\SYSTEM\CurrentControlSet\Control\CrashControl'
    $old = (Get-ItemProperty $cck -ErrorAction SilentlyContinue).DisplayParameters
    Set-ItemProperty -Path $cck -Name DisplayParameters -Value 1 -Type DWord
    Log ("CrashControl DisplayParameters: {0} -> 1 (the blue screen shows the stop code parameters)" -f $(if ($null -eq $old) { 'not set' } else { $old }))
    Show-Status
    $t1 = Invoke-Kmt @('-v', '-tdr') 'tdr'
    Start-Sleep -Seconds 3
    $t2 = Invoke-Kmt @('-v') 'after'
    Show-TdrEvents
    $r2 = Get-KmtResult $t2
    $again = ($r2[1] -gt 0) -and ($r2[0] -eq $r2[1]) -and ($t2 -match 'STEP render_fence_complete: PASS')
    if ($t1 -match 'STEP self_reset:') {
      # 0.18.0 (T2): the driver handles the hang itself.
      $self = $t1 -match 'STEP self_reset: PASS'
      $next = ($t1 -match 'STEP after_hang_fence_complete: PASS') -and ($t1 -match 'STEP after_hang_on_gpu: PASS')
      if ($self -and $next -and $again) { Sum 'T2 HANG RESULT PASS (the driver cleaned up the hang itself, the same context and new work run again on the GPU)' }
      elseif ($self) { Sum 'T2 HANG RESULT PARTIAL (self reset seen, but the work after it did not fully pass)' }
      elseif ($t1 -match 'Windows reset the adapter') { Sum 'T2 HANG RESULT FAIL (Windows reset the adapter before the driver did)' }
      else { Sum 'T2 HANG RESULT FAIL (no self reset seen)' }
    } else {
      $reset = $t1 -match 'STEP tdr_reset: PASS'
      if ($reset -and $again) { Sum 'W5A TDR RESULT PASS (the hang was reset by Windows and new work runs again)' }
      elseif ($reset) { Sum 'W5A TDR RESULT PARTIAL (reset seen, but the run after it did not fully pass)' }
      else { Sum 'W5A TDR RESULT FAIL (no TDR reset seen)' }
    }
    Show-Status
  }
  'D3D' {
    Show-Status
    Invoke-D3D
    Show-Status
  }
  'App' {
    Show-Status
    Invoke-App
  }
  'Idd' {
    Show-Status
    Invoke-Idd
  }
  'Perf' {
    Show-Status
    Invoke-Idd -Perf
  }
  'Fault' {
    Show-Status
    Invoke-Idd -Fault
  }
  'Panel' {
    Show-Status
    Invoke-Idd -Panel
  }
  'PanelApps' {
    # 0.26.24: hands-on profile of explorer.exe / mspaint.exe (swrumd 0.26.0 sampler)
    $script:Quick = $true
    $script:Apps = $true
    # 0.26.111: touch-map / idd-primary from autoflags.txt (the swidd/swrumd file flags are ignored here)
    [void]@(Get-AutoFlags)
    Sum ('W8B3 APPS: touch-map ' + [bool]$script:TouchMap + ', idd-primary ' + [bool]$script:IddPrimary)
    Remove-Item 'C:\Users\Public\swrumd-nodiscard.txt' -Force -ErrorAction SilentlyContinue
    Show-Status
    Invoke-Idd -Panel
  }
  'PanelAppsND' {
    # 0.26.28 (blur): the same with D3D11 Discard ignored in every process (swrumd 0.28.0)
    $script:Quick = $true
    $script:Apps = $true
    Set-Content -Path 'C:\Users\Public\swrumd-nodiscard.txt' -Value 'on' -Encoding ascii
    Sum 'W8B3 BLUR: Discard ignored (swrumd-nodiscard.txt)'
    # 0.26.40: with the flash catcher, to count one-frame flashes (upd-0301: 60 in 843 frames)
    Set-Content -Path 'C:\Users\Public\swidd-flash.txt' -Value 'on' -Encoding ascii
    Show-Status
    try { Invoke-Idd -Panel } finally { Remove-Item 'C:\Users\Public\swrumd-nodiscard.txt', 'C:\Users\Public\swidd-flash.txt' -Force -ErrorAction SilentlyContinue }
  }
  'PanelAppsDS' {
    # 0.26.32 (flicker): dwm.exe also waits for the GPU at every Flush (swrumd 0.30.0)
    $script:Quick = $true
    $script:Apps = $true
    Remove-Item 'C:\Users\Public\swrumd-nodiscard.txt' -Force -ErrorAction SilentlyContinue
    Set-Content -Path 'C:\Users\Public\swrumd-dwmsync.txt' -Value 'on' -Encoding ascii
    Sum 'W8B3 FLICKER: dwm.exe waits for the GPU at Flush (swrumd-dwmsync.txt)'
    Show-Status
    try { Invoke-Idd -Panel } finally { Remove-Item 'C:\Users\Public\swrumd-dwmsync.txt' -Force -ErrorAction SilentlyContinue }
  }
  'PanelAppsRC' {
    # 0.26.33 (flicker): SwitchIdd 0.1.18 copies every 2nd frame twice, 20 ms apart, and counts
    # frames that changed while the IDD held them (DWM drawing into a buffer it does not own)
    $script:Quick = $true
    $script:Apps = $true
    Remove-Item 'C:\Users\Public\swrumd-nodiscard.txt' -Force -ErrorAction SilentlyContinue
    Set-Content -Path 'C:\Users\Public\swidd-racecheck.txt' -Value 'on' -Encoding ascii
    Sum 'W8B3 FLICKER: IDD race check on (swidd-racecheck.txt)'
    Show-Status
    try { Invoke-Idd -Panel } finally { Remove-Item 'C:\Users\Public\swidd-racecheck.txt' -Force -ErrorAction SilentlyContinue }
  }
  'PanelAppsFL' {
    # 0.26.35 (flicker): SwitchIdd 0.1.20 hashes every panel frame in 64x64 tiles and saves
    # one-frame flashes (tile same in n-2 and n, different in n-1) as swidd\flash-NN-a/b.bmp
    $script:Quick = $true
    $script:Apps = $true
    Remove-Item 'C:\Users\Public\swrumd-nodiscard.txt' -Force -ErrorAction SilentlyContinue
    Set-Content -Path 'C:\Users\Public\swidd-flash.txt' -Value 'on' -Encoding ascii
    Sum 'W8B3 FLICKER: IDD flash catcher on (swidd-flash.txt)'
    Show-Status
    try { Invoke-Idd -Panel } finally { Remove-Item 'C:\Users\Public\swidd-flash.txt' -Force -ErrorAction SilentlyContinue }
  }
  'PanelAppsMS' {
    # 0.26.38 (flicker): dwm.exe waits for the GPU before every texture Map (swrumd 0.31.0),
    # with the flash catcher on to count one-frame flashes against flash-0299 (77 in 867 frames)
    $script:Quick = $true
    $script:Apps = $true
    Remove-Item 'C:\Users\Public\swrumd-nodiscard.txt' -Force -ErrorAction SilentlyContinue
    Set-Content -Path 'C:\Users\Public\swrumd-dwmmapsync.txt' -Value 'on' -Encoding ascii
    Set-Content -Path 'C:\Users\Public\swidd-flash.txt' -Value 'on' -Encoding ascii
    Sum 'W8B3 FLICKER: dwm.exe waits before texture Map (swrumd-dwmmapsync.txt) + flash catcher'
    Show-Status
    try { Invoke-Idd -Panel } finally { Remove-Item 'C:\Users\Public\swrumd-dwmmapsync.txt', 'C:\Users\Public\swidd-flash.txt' -Force -ErrorAction SilentlyContinue }
  }
  'PanelAppsSB' {
    # 0.26.41 (flicker): dwm.exe draws into one texture that is never rotated, copied into the
    # rotated swap chain allocation at each present (swrumd 0.33.0), with the flash catcher on
    $script:Quick = $true
    $script:Apps = $true
    Remove-Item 'C:\Users\Public\swrumd-nodiscard.txt' -Force -ErrorAction SilentlyContinue
    Set-Content -Path 'C:\Users\Public\swrumd-dwmsinglebuf.txt' -Value 'on' -Encoding ascii
    Set-Content -Path 'C:\Users\Public\swidd-flash.txt' -Value 'on' -Encoding ascii
    Sum 'W8B3 FLICKER: dwm.exe single draw buffer (swrumd-dwmsinglebuf.txt) + flash catcher'
    Show-Status
    try { Invoke-Idd -Panel } finally { Remove-Item 'C:\Users\Public\swrumd-dwmsinglebuf.txt', 'C:\Users\Public\swidd-flash.txt' -Force -ErrorAction SilentlyContinue }
  }
  'PanelAppsNC' {
    # 0.26.43 (flicker): apps do not read back their swap chain and paint the previous frame into
    # their biggest window with GDI any more (swrumd 0.34.0 swrumd-nocpupresent.txt); flash catcher on
    $script:Quick = $true
    $script:Apps = $true
    Remove-Item 'C:\Users\Public\swrumd-nodiscard.txt' -Force -ErrorAction SilentlyContinue
    Set-Content -Path 'C:\Users\Public\swrumd-nocpupresent.txt' -Value 'on' -Encoding ascii
    Set-Content -Path 'C:\Users\Public\swidd-flash.txt' -Value 'on' -Encoding ascii
    Sum 'W8B3 FLICKER: apps without CPU present (swrumd-nocpupresent.txt) + flash catcher'
    Show-Status
    try { Invoke-Idd -Panel } finally { Remove-Item 'C:\Users\Public\swrumd-nocpupresent.txt', 'C:\Users\Public\swidd-flash.txt' -Force -ErrorAction SilentlyContinue }
  }
  'PanelAppsCL' {
    # 0.26.47 (flicker): dwm.exe and the apps share a lock so an app never copies its frame into
    # the shared swap chain buffer while dwm composes (swrumd 0.37.0 swrumd-composelock.txt)
    $script:Quick = $true
    $script:Apps = $true
    Remove-Item 'C:\Users\Public\swrumd-nodiscard.txt' -Force -ErrorAction SilentlyContinue
    Set-Content -Path 'C:\Users\Public\swrumd-composelock.txt' -Value 'on' -Encoding ascii
    Set-Content -Path 'C:\Users\Public\swidd-flash.txt' -Value 'on' -Encoding ascii
    Sum 'W8B3 FLICKER: compose lock between dwm and apps (swrumd-composelock.txt) + flash catcher'
    Show-Status
    try { Invoke-Idd -Panel } finally { Remove-Item 'C:\Users\Public\swrumd-composelock.txt', 'C:\Users\Public\swidd-flash.txt' -Force -ErrorAction SilentlyContinue }
  }
  'PanelAppsAuto' {
    # 0.26.48 (flicker): no hands needed: automatic Start menu / context menu input + flash catcher.
    # Extra flag files for the experiment come from autoflags.txt next to this script (one name a
    # line, swrumd-*.txt or swidd-*.txt), so the PC can change them without a new kit.
    $script:Quick = $true
    $script:Apps = $true
    $script:Auto = $true
    Remove-Item 'C:\Users\Public\swrumd-nodiscard.txt' -Force -ErrorAction SilentlyContinue
    # 0.26.52: one line per run (flag names separated by spaces, '-' = none); each PanelAppsAuto run
    # takes the next line (counter in swgpu-autorun.txt, reset when autoflags.txt changes)
    $flags = @('swidd-flash.txt') + @(Get-AutoFlags)
    Sum ('W8B3 FLICKER AUTO run ' + $script:AutoRunIdx)
    foreach ($f in $flags) { Set-Content -Path (Join-Path 'C:\Users\Public' $f) -Value 'on' -Encoding ascii }
    Sum ('W8B3 FLICKER AUTO: flags ' + ($flags -join ',') + $(if ($script:GpuOldWait) { ' + gpu-oldwait' } else { '' }))
    Show-Status
    $gkw = 'HKLM:\SYSTEM\CurrentControlSet\Services\switchgpu\Parameters'
    if ($script:GpuOldWait) { Set-ItemProperty -LiteralPath $gkw -Name 'H3WaitUs' -Value 0 -Type DWord }
    else { Remove-ItemProperty -LiteralPath $gkw -Name 'H3WaitUs' -ErrorAction SilentlyContinue }
    try { Invoke-Idd -Panel } finally { Remove-ItemProperty -LiteralPath $gkw -Name 'H3WaitUs' -ErrorAction SilentlyContinue; foreach ($f in $flags) { Remove-Item (Join-Path 'C:\Users\Public' $f) -Force -ErrorAction SilentlyContinue } }
  }
  'PanelQuick' {
    $script:Quick = $true
    # 0.26.110: flags from autoflags.txt like PanelAppsAuto (same counter, next line), no flash catcher:
    # its hashing cuts the panel to ~12 fps, so speed is measured here.
    $flags = @(Get-AutoFlags)
    Sum ('W8B3 SPEED AUTO run ' + $script:AutoRunIdx)
    foreach ($f in $flags) { Set-Content -Path (Join-Path 'C:\Users\Public' $f) -Value 'on' -Encoding ascii }
    Sum ('W8B3 SPEED AUTO: flags ' + $(if ($flags.Count) { $flags -join ',' } else { '(none)' }) + $(if ($script:CpuFixed) { ' + cpu-fixed' } else { '' }) + $(if ($script:GpuOldWait) { ' + gpu-oldwait' } else { '' }) + $(if ($script:TouchMap) { ' + touch-map' } else { '' }) + $(if ($script:IddPrimary) { ' + idd-primary' } else { '' }))
    Show-Status
    Set-CpuForTest
    # switchgpu reads H3WaitUs again every 5 s while something waits for the GPU
    $gkw = 'HKLM:\SYSTEM\CurrentControlSet\Services\switchgpu\Parameters'
    if ($script:GpuOldWait) { Set-ItemProperty -LiteralPath $gkw -Name 'H3WaitUs' -Value 0 -Type DWord }
    else { Remove-ItemProperty -LiteralPath $gkw -Name 'H3WaitUs' -ErrorAction SilentlyContinue }
    try { Invoke-Idd -Panel } finally { Restore-Cpu; Remove-ItemProperty -LiteralPath $gkw -Name 'H3WaitUs' -ErrorAction SilentlyContinue; foreach ($f in $flags) { Remove-Item (Join-Path 'C:\Users\Public' $f) -Force -ErrorAction SilentlyContinue } }
  }
  'Probe' {
    Invoke-Probe
    Show-Status
  }
  'Remove' {
    Remove-Idd
    Remove-IddPackages
    Remove-Old
    Sum 'switchrender removed. Restart Windows if the device is still listed.'
  }
}

Log ''
Log '=== SUMMARY'
foreach ($s in $Summary) { Write-Host $s }
[void](Send-Logs)
