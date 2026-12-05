<#
.SYNOPSIS
  GM20B resident test kit (Administrator).
  -Mode Install / Remove : install or remove the driver package.
  -Mode Status : show Windows device status and driver summaries.
  -Mode Resident  : PowerTest = 6; execute through D5 and leave the channel and
                    GPU resident. ResidentStatus/ResidentStop use IOCTLs, never
                    a PnP restart; stop resets the GPU and frees its mappings.
  -Mode ResidentStatus : query safe resident registers through a read-only IOCTL.
  -Mode ResidentStop : stop the channel and power down through a bounded IOCTL.
  -Mode Submit : submit repeated 3D clears on the resident channel (E2); no power-up.
  -Mode Irq    : run 64 interrupt-driven clears on the resident channel (E3);
                 requires UEFI R447H or later and does not power up the GPU.
  -Mode Copy   : run 16 CE2 buffer copies on the resident channel.
  -Mode Blit   : verify pitched rectangles and benchmark GPU vs CPU.
  -Mode InstallDisplay / F3On / F3Off / F3Status : optional display test.
  -Mode F4On / F4Off : choose display double buffering after restart.
  -Mode Cycle  : five Resident / 8-clear / Stop cycles using one DMA pool.
  -Mode VerboseOn / VerboseOff : change driver logging at the next device start.
  -Mode Mem    : H1 (0.16.0). Two processes allocate GPU memory in their own GPU VA
                 spaces, copy with CE2 and check; a third exits without FREE.
                 Needs the resident GPU (Resident.cmd, or F3On + restart).
  -Mode Chan   : H2a (0.17.0). Two processes each create a GPU channel in their own
                 VA space, submit their own CE2 pushbuffers and wait on fences.
  -Mode Fault  : H2c (0.18.0). One channel keeps copying while another causes an
                 MMU fault and a third hangs; both are blamed and the GPU recovers.
  -Mode H3     : H3a (0.19.0). The NVK kernel interface: one VM, two contexts,
                 bind/unbind, fences, a recovered fault, cleanup on exit.
  -Mode Vk     : H3b. vulkaninfo through Mesa NVK (kit folder 'vulkan').
  -Mode Cube   : H5. vkcube in a window (500x500 then 960x540, 300 frames each) through Mesa NVK.
  -Mode Tri    : H4. vkh4.exe: compute shader + triangle through Mesa NVK, PNG to C:\SwitchWOA-Tri.png.

  Log: C:\SwitchWOA-Gpu.txt
  This file must stay ASCII: Windows PowerShell 5.1 reads it as the ANSI code page.
#>
param(
  [Parameter(Mandatory = $true)]
  [ValidateSet('Install', 'Status', 'Resident', 'ResidentStatus', 'ResidentStop',
               'Submit', 'Irq', 'Copy', 'Blit', 'Cycle', 'InstallDisplay',
               'F3On', 'F3Off', 'F3Status', 'F4On', 'F4Off', 'Remove', 'VerboseOn', 'VerboseOff',
               'Mem', 'MemWorker', 'Chan', 'ChanWorker', 'Fault', 'FaultWorker', 'H3', 'H3Leak', 'Vk', 'Tri', 'Cube', 'CubeDump', 'Feat', 'D3D', 'VkInstall', 'VkRemove', 'VkMulti', 'GL', 'Present', 'Soak', 'GLLoop', 'SleepCheck', 'RecoverCheck', 'X64')]
  [string]$Mode,
  [switch]$Detail,
  [int]$Seed = 0,
  [switch]$Leak,
  [int]$Minutes = 30
)

$ErrorActionPreference = 'Continue'
$Sys = Join-Path $env:windir 'Sysnative'
if (-not (Test-Path (Join-Path $Sys 'pnputil.exe'))) { $Sys = Join-Path $env:windir 'System32' }
$Pnputil = Join-Path $Sys 'pnputil.exe'
$Here = Split-Path -Parent $MyInvocation.MyCommand.Path
$Log = 'C:\SwitchWOA-Gpu.txt'
$Key = 'HKLM:\SYSTEM\CurrentControlSet\Services\switchgpu\Parameters'
function Log([string]$s) { Write-Host $s; Add-Content -Path $Log -Value $s -Encoding UTF8 }
function Sum([string]$s) { Log $s }
$isAdmin = ([Security.Principal.WindowsPrincipal][Security.Principal.WindowsIdentity]::GetCurrent()).IsInRole([Security.Principal.WindowsBuiltInRole]::Administrator)
if (-not $isAdmin) { Write-Host 'Run this from an elevated (Administrator) prompt.'; exit 1 }
try { [Console]::OutputEncoding = [Text.Encoding]::UTF8 } catch { }
if ($Mode -notmatch 'Worker$' -and $Mode -ne 'H3Leak') {   # H1 workers print to stdout; the parent writes the log
  Log ''
  Log "=== Gpu $Mode  $(Get-Date -Format 'yyyy-MM-dd HH:mm:ss')"
}

function Hex($v) { if ($null -eq $v) { 'n/a' } else { '0x' + (Key32 $v) } }
function Key32($v) { if ($null -eq $v) { return '' }; $n = [long]$v; if ($n -lt 0) { $n += 4294967296 }; '{0:X8}' -f $n }
function Import-GpuFirmware {
  if (-not (Test-Path $Key)) { New-Item -Path $Key | Out-Null }  # 0.12.6: never -Force (it wipes an existing key)
  # The firmware is the user's own linux-firmware copy; the kit never ships it.
  # Where to look, in order: inside the kit, then fixed places on C:.
  # If none has it, reuse the firmware already in the registry.
  $fwPlaces = @((Join-Path $Here 'firmware\nvidia\gm20b'), (Join-Path $Here 'firmware\gm20b'), (Join-Path $Here 'firmware'),
                'C:\SwitchWOA\firmware\nvidia\gm20b', 'C:\firmware\nvidia\gm20b', 'C:\lib\firmware\nvidia\gm20b')
  $fwDir = $null
  foreach ($c in $fwPlaces) {
    if (Test-Path (Join-Path $c 'acr\bl.bin')) { $fwDir = $c; break }
  }
  $fwList = @(@('acr\bl.bin', 'FwAcrBl', 832), @('acr\ucode_load.bin', 'FwAcrUcodeLoad', 18592),
                   @('pmu\desc.bin', 'FwPmuDesc', 652), @('pmu\image.bin', 'FwPmuImage', 47872), @('pmu\sig.bin', 'FwPmuSig', 76),
                   @('gr\fecs_bl.bin', 'FwFecsBl', 576), @('gr\fecs_inst.bin', 'FwFecsInst', 17021), @('gr\fecs_data.bin', 'FwFecsData', 1964), @('gr\fecs_sig.bin', 'FwFecsSig', 76),
                   @('gr\gpccs_inst.bin', 'FwGpccsInst', 0), @('gr\gpccs_data.bin', 'FwGpccsData', 0),
                   @('gr\sw_ctx.bin', 'FwGrSwCtx', 0), @('gr\sw_nonctx.bin', 'FwGrSwNonctx', 0), @('gr\sw_bundle_init.bin', 'FwGrSwBundleInit', 0))
  $fwOk = $true
  if (-not $fwDir) {
    $have = Get-ItemProperty $Key -ErrorAction SilentlyContinue
    $missing = @($fwList | Where-Object { -not ($have -and ($have.PSObject.Properties.Name -contains $_[1])) })
    if ($missing.Count) {
      Sum ('firmware not found. Put your own linux-firmware nvidia\gm20b folder in one of: ' + ($fwPlaces -join ' ; '))
      return $false
    }
    Sum 'firmware folder not found: using the existing registry copy'
    if ($Detail) {
      foreach ($f in $fwList) {
        $bytes = [byte[]]$have.($f[1])
        $sha = [BitConverter]::ToString([Security.Cryptography.SHA256]::Create().ComputeHash($bytes)).Replace('-', '')
        Sum ('firmware {0} (registry): {1} bytes  SHA256 {2}' -f $f[0], $bytes.Length, $sha)
      }
    }
  }
  else { Sum "firmware folder: $fwDir" }
  if ($fwDir) {
    Remove-ItemProperty -Path $Key -Name FwGrSwCtx, FwGrSwNonctx, FwGrSwBundleInit -ErrorAction SilentlyContinue
  }
  foreach ($f in $fwList) {
    if (-not $fwDir) { break }
    $fp = Join-Path $fwDir $f[0]
    if (-not (Test-Path $fp)) { Sum "missing: $fp"; $fwOk = $false; break }
    $bytes = [IO.File]::ReadAllBytes($fp)
    if ($Detail) {
      $sha = (Get-FileHash $fp -Algorithm SHA256).Hash
      Sum ('firmware {0}: {1} bytes  SHA256 {2}' -f $f[0], $bytes.Length, $sha)
    }
    if ($f[2] -gt 0 -and $bytes.Length -ne $f[2]) {
      Sum ('firmware {0}: {1} bytes (expected {2})' -f $f[0], $bytes.Length, $f[2])
    }
    Set-ItemProperty -Path $Key -Name $f[1] -Value $bytes -Type Binary
  }
  return $fwOk
}

function Show-Device {
  $found = $false
  foreach ($i in @(Get-ChildItem 'HKLM:\SYSTEM\CurrentControlSet\Enum\ACPI\SWOA0F01' -ErrorAction SilentlyContinue)) {
    $found = $true
    $p = Get-ItemProperty $i.PSPath -ErrorAction SilentlyContinue
    Sum ("device: ACPI\SWOA0F01\{0}  service={1}" -f $i.PSChildName, $p.Service)
  }
  if (-not $found) { Sum 'device: ACPI\SWOA0F01 not found (boot UEFI R411)' }
  (& $Pnputil /enum-devices /instanceid 'ACPI\SWOA0F01\0' 2>&1) | ForEach-Object { Log "  $_" }
}

function Initialize-ResidentControl {
  $src = @'
using System;
using System.Runtime.InteropServices;
using Microsoft.Win32.SafeHandles;
public static class SwGpuResidentControl {
  [StructLayout(LayoutKind.Sequential)] public struct Status {
    public UInt32 Version, Resident, Boot0, PtimerLoBefore, PtimerHi, PtimerLoAfter, PtimerDelta;
    public UInt32 PmcEnable, PrivRingStatus0, PrivRingStatus1, FecsMailbox0, FecsCpuctl;
    public UInt32 FifoEngineStatus, CcsrChannel, PbdmaStatus, PbdmaIntr0, GrIntr, GrStatus, MmuFaultStatus, ShutdownResult;
  }
  [StructLayout(LayoutKind.Sequential)] struct IfData { public Int32 cbSize; public Guid guid; public Int32 flags; public IntPtr reserved; }
  [DllImport("setupapi.dll", CharSet=CharSet.Unicode, SetLastError=true)] static extern IntPtr SetupDiGetClassDevs(ref Guid g, IntPtr e, IntPtr w, UInt32 f);
  [DllImport("setupapi.dll", SetLastError=true)] static extern bool SetupDiEnumDeviceInterfaces(IntPtr s, IntPtr d, ref Guid g, UInt32 i, ref IfData data);
  [DllImport("setupapi.dll", CharSet=CharSet.Unicode, SetLastError=true)] static extern bool SetupDiGetDeviceInterfaceDetail(IntPtr s, ref IfData data, IntPtr detail, UInt32 size, out UInt32 required, IntPtr devinfo);
  [DllImport("setupapi.dll", SetLastError=true)] static extern bool SetupDiDestroyDeviceInfoList(IntPtr s);
  [DllImport("kernel32.dll", CharSet=CharSet.Unicode, SetLastError=true)] static extern SafeFileHandle CreateFile(string n, UInt32 a, UInt32 share, IntPtr sec, UInt32 disp, UInt32 flags, IntPtr template);
  [DllImport("kernel32.dll", SetLastError=true)] static extern bool DeviceIoControl(SafeFileHandle h, UInt32 code, IntPtr input, UInt32 inSize, out Status output, UInt32 outSize, out UInt32 returned, IntPtr overlapped);
  [StructLayout(LayoutKind.Sequential)] public struct CycleResult {
    public UInt32 Version, StartResult, SubmitResult, StopResult, Rounds, MaxPolls;
    public UInt32 E4PoolResult, E4PoolBytes, E4PoolUsedPeak, E4PoolFallbacks, E4PoolAllocs;
    public UInt32 E4PoolFrees, E4PoolFailures, E4PoolUsed;
  }
  [DllImport("kernel32.dll", EntryPoint="DeviceIoControl", SetLastError=true)]
  static extern bool DeviceIoControlCycle(SafeFileHandle h, UInt32 code, IntPtr input, UInt32 inSize, out CycleResult output, UInt32 outSize, out UInt32 returned, IntPtr overlapped);
  public static CycleResult RunCycle() {
    return WithDevice<CycleResult>(delegate(SafeFileHandle h) {
      CycleResult r; UInt32 got;
      UInt32 size = (UInt32)Marshal.SizeOf(typeof(CycleResult));
      if (!DeviceIoControlCycle(h, 0x22E010u, IntPtr.Zero, 0, out r, size, out got, IntPtr.Zero))
        throw new System.ComponentModel.Win32Exception(Marshal.GetLastWin32Error());
      if (got != size || ((r.Version & 0xFFFFFF00u) != 0xC00u && (r.Version & 0xFFFFFF00u) != 0xD00u))
        throw new InvalidOperationException("Unexpected SwitchGpu Cycle response");
      return r;
    });
  }
  [StructLayout(LayoutKind.Sequential)] public struct CopyResult {
    public UInt32 Version, Result, Rounds, BytesCopied, FailRound, LastSize;
    public UInt32 MismatchOffset, Expected, Actual, MaxWaitUs, MaxPolls, IrqWakes, IrqTimeouts;
    public UInt32 Pending, CeIntr, CeLaunchError, FifoIntr, FaultId, PbdmaIntr, GrIntr;
  }
  [DllImport("kernel32.dll", EntryPoint="DeviceIoControl", SetLastError=true)]
  static extern bool DeviceIoControlCopy(SafeFileHandle h, UInt32 code, IntPtr input, UInt32 inSize, out CopyResult output, UInt32 outSize, out UInt32 returned, IntPtr overlapped);
  public static CopyResult RunCopy() {
    return WithDevice<CopyResult>(delegate(SafeFileHandle h) {
      CopyResult r; UInt32 got;
      UInt32 size = (UInt32)Marshal.SizeOf(typeof(CopyResult));
      if (!DeviceIoControlCopy(h, 0x22E014u, IntPtr.Zero, 0, out r, size, out got, IntPtr.Zero))
        throw new System.ComponentModel.Win32Exception(Marshal.GetLastWin32Error());
      if (got != size || ((r.Version & 0xFFFFFF00u) != 0xC00u && (r.Version & 0xFFFFFF00u) != 0xD00u))
        throw new InvalidOperationException("Unexpected SwitchGpu Copy response");
      return r;
    });
  }
  [StructLayout(LayoutKind.Sequential)] public struct ClockStep {
    public UInt32 TargetKhz, M, N, Pl, CvbMv, LockPolls, RampPolls, MeasuredKhz;
    public UInt32 Result, Verified, CachedUs, WcUs, FailOffset, Stage;
  }
  [StructLayout(LayoutKind.Sequential)] public struct BlitResult {
    public UInt32 Version, Result, Verified, GpuRounds, CpuRounds, GpuMBps, CpuMBps;
    public UInt32 MaxWaitUs, MaxPolls, IrqWakes, MapPolls, UnmapPolls, AbortPolls;
    public UInt32 GpuUs, CpuUs, FailOffset;
    public UInt32 GpuBatchUs, GpuLinesUs, GpuWcUs, CpuWcUs, BenchStage;
    public UInt32 PllCfg, PllCoeff, SelVco, Gpc2Out, BypassCtrl, Slowdown, RampStatus;
    public UInt32 PllCfg2, Dvfs0, Dvfs1, CntrCfg, CntrValue;
    public UInt32 OscCtrl, CarClkX, CarRstX, CarPllpOutc, RefKhz, Gpc2Khz, GpcKhz;
    public UInt32 Bypass, VoutRaw, VoutMv, MeasuredKhz, CntrSamples, IdleSlowdown;
    public UInt32 ClockSteps, RestoreResult;
    [MarshalAs(UnmanagedType.ByValArray, SizeConst=5)] public ClockStep[] Clock;
  }
  [DllImport("kernel32.dll", EntryPoint="DeviceIoControl", SetLastError=true)]
  static extern bool DeviceIoControlBlit(SafeFileHandle h, UInt32 code, IntPtr input, UInt32 inSize, out BlitResult output, UInt32 outSize, out UInt32 returned, IntPtr overlapped);
  public static BlitResult RunBlit() {
    return WithDevice<BlitResult>(delegate(SafeFileHandle h) {
      BlitResult r; UInt32 got;
      UInt32 size = (UInt32)Marshal.SizeOf(typeof(BlitResult));
      if (!DeviceIoControlBlit(h, 0x22E018u, IntPtr.Zero, 0, out r, size, out got, IntPtr.Zero))
        throw new System.ComponentModel.Win32Exception(Marshal.GetLastWin32Error());
      if (got != size || ((r.Version & 0xFFFFFF00u) != 0xC00u && (r.Version & 0xFFFFFF00u) != 0xD00u))
        throw new InvalidOperationException("Unexpected SwitchGpu Blit response");
      return r;
    });
  }
  public static Status Run(bool stop) {
    return WithDevice<Status>(delegate(SafeFileHandle h) {
      Status s; UInt32 got;
      UInt32 code = stop ? 0x22E004u : 0x22E000u;
      if (!DeviceIoControl(h, code, IntPtr.Zero, 0, out s, (UInt32)Marshal.SizeOf(typeof(Status)), out got, IntPtr.Zero))
        throw new System.ComponentModel.Win32Exception(Marshal.GetLastWin32Error());
      return s;
    });
  }
  static T WithDevice<T>(Func<SafeFileHandle, T> action) {
    Guid g = new Guid("2cc9cb4d-6412-4f31-a781-5d781e094b63");
    IntPtr set = SetupDiGetClassDevs(ref g, IntPtr.Zero, IntPtr.Zero, 0x12);
    if (set == new IntPtr(-1)) throw new System.ComponentModel.Win32Exception(Marshal.GetLastWin32Error());
    try {
      for (UInt32 i=0; i<32; ++i) {
        IfData d = new IfData(); d.cbSize = Marshal.SizeOf(typeof(IfData));
        if (!SetupDiEnumDeviceInterfaces(set, IntPtr.Zero, ref g, i, ref d)) break;
        UInt32 need; SetupDiGetDeviceInterfaceDetail(set, ref d, IntPtr.Zero, 0, out need, IntPtr.Zero);
        if (need < 8) continue;
        IntPtr b = Marshal.AllocHGlobal((int)need);
        try {
          Marshal.WriteInt32(b, IntPtr.Size == 8 ? 8 : 6);
          if (!SetupDiGetDeviceInterfaceDetail(set, ref d, b, need, out need, IntPtr.Zero)) continue;
          string path = Marshal.PtrToStringUni(IntPtr.Add(b, 4));
          using (SafeFileHandle h = CreateFile(path, 0xC0000000, 3, IntPtr.Zero, 3, 0, IntPtr.Zero)) {
            if (h.IsInvalid) continue;
            return action(h);
          }
        } finally { Marshal.FreeHGlobal(b); }
      }
      throw new InvalidOperationException("SwitchGpu resident interface was not found");
    } finally { SetupDiDestroyDeviceInfoList(set); }
  }
}
'@
  if (-not ('SwGpuResidentControl' -as [type])) { Add-Type -TypeDefinition $src -Language CSharp }
}
function Invoke-ResidentControl([bool]$Stop) {
  Initialize-ResidentControl
  $s = [SwGpuResidentControl]::Run($Stop)
  $channelStatus = ([uint32]$s.CcsrChannel -shr 24) -band 0xF
  Sum ('resident {0}; PTIMER {1}:{2} -> {3} delta {4}; FECS mailbox0 {5}; channel raw/status {6}/{7}; PBDMA status/intr {8}/{9}; GR intr/status {10}/{11}; MMU fault {12}; shutdown {13}' -f `
    $s.Resident, (Hex $s.PtimerHi), (Hex $s.PtimerLoBefore), (Hex $s.PtimerLoAfter), (Hex $s.PtimerDelta), (Hex $s.FecsMailbox0), (Hex $s.CcsrChannel), (Hex $channelStatus), (Hex $s.PbdmaStatus), (Hex $s.PbdmaIntr0), (Hex $s.GrIntr), (Hex $s.GrStatus), (Hex $s.MmuFaultStatus), (Hex $s.ShutdownResult))
}

function Invoke-ResidentSubmit {
  $src = @'
using System;
using System.Runtime.InteropServices;
using Microsoft.Win32.SafeHandles;
public static class SwGpuSubmitControl {
  [StructLayout(LayoutKind.Sequential)] public struct Result {
    public UInt32 Version, ResultCode, Rounds, RingEntries, Wraps, FailRound, MaxPolls, TotalUs;
    public UInt32 FirstColor, LastColor, FirstSemaphore, LastSemaphore;
    public UInt32 GpGet, GpPut, Semaphore, Channel, PbdmaStatus, PbdmaIntr0, FifoIntr0;
    public UInt32 GrIntr, GrException, GrStatus, MmuFault, ClassError, TrappedAddr;
    public UInt32 TrappedDataLo, TrappedDataHi, PixelFirst, PixelMiddle, PixelLast;
  }
  [StructLayout(LayoutKind.Sequential)] struct IfData { public Int32 cbSize; public Guid guid; public Int32 flags; public IntPtr reserved; }
  [DllImport("setupapi.dll", CharSet=CharSet.Unicode, SetLastError=true)] static extern IntPtr SetupDiGetClassDevs(ref Guid g, IntPtr e, IntPtr w, UInt32 f);
  [DllImport("setupapi.dll", SetLastError=true)] static extern bool SetupDiEnumDeviceInterfaces(IntPtr s, IntPtr d, ref Guid g, UInt32 i, ref IfData data);
  [DllImport("setupapi.dll", CharSet=CharSet.Unicode, SetLastError=true)] static extern bool SetupDiGetDeviceInterfaceDetail(IntPtr s, ref IfData data, IntPtr detail, UInt32 size, out UInt32 required, IntPtr devinfo);
  [DllImport("setupapi.dll", SetLastError=true)] static extern bool SetupDiDestroyDeviceInfoList(IntPtr s);
  [DllImport("kernel32.dll", CharSet=CharSet.Unicode, SetLastError=true)] static extern SafeFileHandle CreateFile(string n, UInt32 a, UInt32 share, IntPtr sec, UInt32 disp, UInt32 flags, IntPtr template);
  [DllImport("kernel32.dll", SetLastError=true)] static extern bool DeviceIoControl(SafeFileHandle h, UInt32 code, IntPtr input, UInt32 inSize, out Result output, UInt32 outSize, out UInt32 returned, IntPtr overlapped);
  public static Result Run() {
    Guid g = new Guid("2cc9cb4d-6412-4f31-a781-5d781e094b63");
    IntPtr set = SetupDiGetClassDevs(ref g, IntPtr.Zero, IntPtr.Zero, 0x12);
    if (set == new IntPtr(-1)) throw new System.ComponentModel.Win32Exception(Marshal.GetLastWin32Error());
    try {
      for (UInt32 i=0; i<32; ++i) {
        IfData d = new IfData(); d.cbSize = Marshal.SizeOf(typeof(IfData));
        if (!SetupDiEnumDeviceInterfaces(set, IntPtr.Zero, ref g, i, ref d)) break;
        UInt32 need; SetupDiGetDeviceInterfaceDetail(set, ref d, IntPtr.Zero, 0, out need, IntPtr.Zero);
        if (need < 8) continue;
        IntPtr b = Marshal.AllocHGlobal((int)need);
        try {
          Marshal.WriteInt32(b, IntPtr.Size == 8 ? 8 : 6);
          if (!SetupDiGetDeviceInterfaceDetail(set, ref d, b, need, out need, IntPtr.Zero)) continue;
          string path = Marshal.PtrToStringUni(IntPtr.Add(b, 4));
          using (SafeFileHandle h = CreateFile(path, 0xC0000000, 3, IntPtr.Zero, 3, 0, IntPtr.Zero)) {
            if (h.IsInvalid) continue;
            Result r; UInt32 got;
            if (!DeviceIoControl(h, 0x22E008u, IntPtr.Zero, 0, out r, (UInt32)Marshal.SizeOf(typeof(Result)), out got, IntPtr.Zero))
              throw new System.ComponentModel.Win32Exception(Marshal.GetLastWin32Error());
            return r;
          }
        } finally { Marshal.FreeHGlobal(b); }
      }
      throw new InvalidOperationException("SwitchGpu resident interface was not found");
    } finally { SetupDiDestroyDeviceInfoList(set); }
  }
}
'@
  if (-not ('SwGpuSubmitControl' -as [type])) { Add-Type -TypeDefinition $src -Language CSharp }
  $r = [SwGpuSubmitControl]::Run()
  Sum ('E2 result {0}; rounds {1}; ring entries {2}; wraps {3}; fail round {4}; max polls {5}; total us {6}; colors {7}->{8}; semaphores {9}->{10}; GET/PUT {11}/{12}; pixels {13}/{14}/{15}' -f `
    (Hex $r.ResultCode), $r.Rounds, $r.RingEntries, $r.Wraps, $r.FailRound, $r.MaxPolls, $r.TotalUs, (Hex $r.FirstColor), (Hex $r.LastColor), (Hex $r.FirstSemaphore), (Hex $r.LastSemaphore), (Hex $r.GpGet), (Hex $r.GpPut), (Hex $r.PixelFirst), (Hex $r.PixelMiddle), (Hex $r.PixelLast))
  if ($r.ResultCode -ne 0) {
    Sum ('E2 failure state: semaphore {0}; channel {1}; PBDMA {2}/{3}; FIFO intr {4}; GR {5}/{6}/{7}; MMU {8}; class/trap {9}/{10}/{11}/{12}' -f `
      (Hex $r.Semaphore), (Hex $r.Channel), (Hex $r.PbdmaStatus), (Hex $r.PbdmaIntr0), (Hex $r.FifoIntr0), (Hex $r.GrIntr), (Hex $r.GrException), (Hex $r.GrStatus), (Hex $r.MmuFault), (Hex $r.ClassError), (Hex $r.TrappedAddr), (Hex $r.TrappedDataLo), (Hex $r.TrappedDataHi))
  }
}

function Invoke-ResidentIrq {
  $src = @'
using System;
using System.Runtime.InteropServices;
using Microsoft.Win32.SafeHandles;
public static class SwGpuIrqControl {
  [StructLayout(LayoutKind.Sequential)] public struct Result {
    public UInt32 Version, ResultCode, Rounds, Waits, NonstallCount, StallCount, StallUnits;
    public UInt32 MaxWaitUs, TotalUs, Timeouts, HaveInterrupts;
    public UInt32 FirstMcIntr0, FirstMcIntr1, LastMcIntr0, LastMcIntr1;
    public UInt32 GpGet, GpPut, Semaphore, PixelFirst, PixelMiddle, PixelLast;
    public UInt32 Channel, PbdmaStatus, PbdmaIntr0, FifoIntr0, GrIntr, GrStatus, MmuFault;
  }
  [StructLayout(LayoutKind.Sequential)] struct IfData { public Int32 cbSize; public Guid guid; public Int32 flags; public IntPtr reserved; }
  [DllImport("setupapi.dll", CharSet=CharSet.Unicode, SetLastError=true)] static extern IntPtr SetupDiGetClassDevs(ref Guid g, IntPtr e, IntPtr w, UInt32 f);
  [DllImport("setupapi.dll", SetLastError=true)] static extern bool SetupDiEnumDeviceInterfaces(IntPtr s, IntPtr d, ref Guid g, UInt32 i, ref IfData data);
  [DllImport("setupapi.dll", CharSet=CharSet.Unicode, SetLastError=true)] static extern bool SetupDiGetDeviceInterfaceDetail(IntPtr s, ref IfData data, IntPtr detail, UInt32 size, out UInt32 required, IntPtr devinfo);
  [DllImport("setupapi.dll", SetLastError=true)] static extern bool SetupDiDestroyDeviceInfoList(IntPtr s);
  [DllImport("kernel32.dll", CharSet=CharSet.Unicode, SetLastError=true)] static extern SafeFileHandle CreateFile(string n, UInt32 a, UInt32 share, IntPtr sec, UInt32 disp, UInt32 flags, IntPtr template);
  [DllImport("kernel32.dll", SetLastError=true)] static extern bool DeviceIoControl(SafeFileHandle h, UInt32 code, IntPtr input, UInt32 inSize, out Result output, UInt32 outSize, out UInt32 returned, IntPtr overlapped);
  public static Result Run() {
    Guid g = new Guid("2cc9cb4d-6412-4f31-a781-5d781e094b63");
    IntPtr set = SetupDiGetClassDevs(ref g, IntPtr.Zero, IntPtr.Zero, 0x12);
    if (set == new IntPtr(-1)) throw new System.ComponentModel.Win32Exception(Marshal.GetLastWin32Error());
    try {
      for (UInt32 i=0; i<32; ++i) {
        IfData d = new IfData(); d.cbSize = Marshal.SizeOf(typeof(IfData));
        if (!SetupDiEnumDeviceInterfaces(set, IntPtr.Zero, ref g, i, ref d)) break;
        UInt32 need; SetupDiGetDeviceInterfaceDetail(set, ref d, IntPtr.Zero, 0, out need, IntPtr.Zero);
        if (need < 8) continue;
        IntPtr b = Marshal.AllocHGlobal((int)need);
        try {
          Marshal.WriteInt32(b, IntPtr.Size == 8 ? 8 : 6);
          if (!SetupDiGetDeviceInterfaceDetail(set, ref d, b, need, out need, IntPtr.Zero)) continue;
          string path = Marshal.PtrToStringUni(IntPtr.Add(b, 4));
          using (SafeFileHandle h = CreateFile(path, 0xC0000000, 3, IntPtr.Zero, 3, 0, IntPtr.Zero)) {
            if (h.IsInvalid) continue;
            Result r; UInt32 got;
            if (!DeviceIoControl(h, 0x22E00Cu, IntPtr.Zero, 0, out r, (UInt32)Marshal.SizeOf(typeof(Result)), out got, IntPtr.Zero))
              throw new System.ComponentModel.Win32Exception(Marshal.GetLastWin32Error());
            return r;
          }
        } finally { Marshal.FreeHGlobal(b); }
      }
      throw new InvalidOperationException("SwitchGpu resident interface was not found");
    } finally { SetupDiDestroyDeviceInfoList(set); }
  }
}
'@
  if (-not ('SwGpuIrqControl' -as [type])) { Add-Type -TypeDefinition $src -Language CSharp }
  $r = [SwGpuIrqControl]::Run()
  $irqText = 'interrupt resources present'; if ($r.HaveInterrupts -eq 0) { $irqText = 'no interrupt objects (R447H+ resources missing, or WdfInterruptCreate failed: see E3InterruptCreateStatus)' }
  Sum ('E3 result {0}; {1}; rounds {2}/64; waits {3}; nonstall/stall {4}/{5}; stall units {6}; max wait us {7}; total us {8}; timeouts {9}; MC first {10}/{11}, last {12}/{13}; semaphore {14}; pixels {15}/{16}/{17}' -f `
    (Hex $r.ResultCode), $irqText, $r.Rounds, $r.Waits, $r.NonstallCount, $r.StallCount, (Hex $r.StallUnits), $r.MaxWaitUs, $r.TotalUs, $r.Timeouts, (Hex $r.FirstMcIntr0), (Hex $r.FirstMcIntr1), (Hex $r.LastMcIntr0), (Hex $r.LastMcIntr1), (Hex $r.Semaphore), (Hex $r.PixelFirst), (Hex $r.PixelMiddle), (Hex $r.PixelLast))
}

function Show-F1Copy($c) {
  Sum ('F1 copy result {0}; rounds {1}/16; bytes {2}; max wait us {3}; max polls {4}; nonstall wakes/timeouts {5}/{6}' -f (Hex $c.Result), $c.Rounds, $c.BytesCopied, $c.MaxWaitUs, $c.MaxPolls, $c.IrqWakes, $c.IrqTimeouts)
  if ($c.Result -ne 0) {
    Sum ('F1 failure round {0}; size {1}; first mismatch offset/expected/actual {2}/{3}/{4}; pending {5}' -f $c.FailRound, $c.LastSize, (Hex $c.MismatchOffset), (Hex $c.Expected), (Hex $c.Actual), $c.Pending)
    Sum ('F1 CE2 intr/launch error {0}/{1}; FIFO intr/fault id {2}/{3}; PBDMA intr {4}; GR intr {5}' -f (Hex $c.CeIntr), (Hex $c.CeLaunchError), (Hex $c.FifoIntr), (Hex $c.FaultId), (Hex $c.PbdmaIntr), (Hex $c.GrIntr))
  }
}

function Show-E4Pool($p) {
  if ($null -ne $p.E4PoolResult) {
    Sum ('E4 pool result {0}; reserved/peak/in-use bytes {1}/{2}/{3}; checkouts/returns {4}/{5}; fallbacks {6}; failures {7}' -f (Hex $p.E4PoolResult), $p.E4PoolBytes, $p.E4PoolUsedPeak, $p.E4PoolUsed, $p.E4PoolAllocs, $p.E4PoolFrees, $p.E4PoolFallbacks, $p.E4PoolFailures)
  }
}

function Invoke-ResidentCycle {
  Initialize-ResidentControl
  $passed = 0
  for ($i = 1; $i -le 5; $i++) {
    try { $r = [SwGpuResidentControl]::RunCycle() }
    catch { Sum ('E4 cycle {0}/5 IOCTL failed: {1}' -f $i, $_.Exception.Message); break }
    Sum ('E4 cycle {0}/5 start/submit/stop {1}/{2}/{3}; rounds {4}/8; max polls {5}' -f $i, (Hex $r.StartResult), (Hex $r.SubmitResult), (Hex $r.StopResult), $r.Rounds, $r.MaxPolls)
    Show-E4Pool $r
    if ($r.StartResult -ne 0 -or $r.SubmitResult -ne 0 -or $r.StopResult -ne 0 -or $r.Rounds -ne 8 -or $r.E4PoolUsed -ne 0) { break }
    $passed++
  }
  Sum ('E4 cycle completed {0}/5' -f $passed)
}

function Show-Trace([string]$AlreadyPrinted) {
  $p = Get-ItemProperty $Key -ErrorAction SilentlyContinue
  if (-not $p) { Sum 'switchgpu trace: (no Parameters key: driver never started)'; return }
  Sum ('switchgpu {0}.{1}.{2}; starts {3}; I2C VDD/PMIC {4}/{5}; resources mem/I2C/IRQ {6}/{7}/{8}' -f ($p.Version -shr 16), (($p.Version -shr 8) -band 0xFF), ($p.Version -band 0xFF), $p.StartCount, (Hex $p.OpenVddStatus), (Hex $p.OpenPmicStatus), $p.ResMem, $p.ResI2c, $p.E3InterruptResourceCount)
  if ($null -ne $p.Step) { Sum ('Step {0}; result {1}; startup us {2}' -f $p.Step, (Hex $p.Result), $p.TestUs) }
  if ($null -ne $p.E5PtimerNsPer1ms) {
    # Tegra PTIMER runs from the 19.2 MHz oscillator but counts 32 ns per tick
    # (614400 per wall ms). nouveau gk20a also leaves it unprogrammed; the
    # driver uses it only for this display, never for timeouts.
    $rate = [double]$p.E5PtimerNsPer1ms / 1000000.0
    Sum ('E5 PTIMER delta over 1 ms: {0} ns (raw) = {1:N3} x wall clock; expected 614400 (19.2 MHz source in 32 ns steps); display only, not used for timeouts' -f $p.E5PtimerNsPer1ms, $rate)
  }
  if ($null -ne $p.E1Result -or $null -ne $p.B3eResidentActive) {
    $e1Why = ''; if ((Key32 $p.E1Result) -eq 'E00000A5') { $e1Why = 'resident state was not published' }
    Sum ('E1 resident result {0} {1}; active {2}; idle reference {3}; shutdown {4}; power-down {5}; PTIMER delta {6}; FECS mailbox0 {7}; channel {8}' -f (Hex $p.E1Result), $e1Why, (Hex $p.B3eResidentActive), (Hex $p.B3eIdleRefStatus), (Hex $p.B3eShutdownResult), (Hex $p.B3ePowerDownResult), (Hex $p.B3eStatusPtimerDelta), (Hex $p.B3eStatusFecsMailbox0), (Hex $p.B3eStatusCcsrChannel))
    Sum ('E1 status FIFO engine {0}; PBDMA status/intr {1}/{2}; GR intr/status {3}/{4}; MMU fault {5}; shutdown polls preempt/runlist {6}/{7}' -f (Hex $p.B3eStatusFifoEngineStatus), (Hex $p.B3eStatusPbdmaStatus), (Hex $p.B3eStatusPbdmaIntr0), (Hex $p.B3eStatusGrIntr), (Hex $p.B3eStatusGrStatus), (Hex $p.B3eStatusMmuFaultStatus), (Hex $p.B3eChannelCleanupPreemptPolls), (Hex $p.B3eChannelCleanupRunlistPolls))
  }
  if ($null -ne $p.E2Result -and $AlreadyPrinted -ne 'E2') {
    $e2Why = 'OK'; if ((Key32 $p.E2Result) -eq 'E00000A6') { $e2Why = 'round timeout, memory readback mismatch, or setup failure; GPU remains resident' }
    Sum ('E2 result {0} ({1}); completed {2}; ring {3}; wraps {4}; failed round {5}; max polls {6}; total us {7}; colors {8}->{9}; semaphores {10}->{11}' -f (Hex $p.E2Result), $e2Why, (Hex $p.E2Rounds), (Hex $p.E2RingEntries), (Hex $p.E2Wraps), (Hex $p.E2FailRound), (Hex $p.E2MaxPolls), (Hex $p.E2TotalUs), (Hex $p.E2FirstColor), (Hex $p.E2LastColor), (Hex $p.E2FirstSemaphore), (Hex $p.E2LastSemaphore))
  }
  Show-E4Pool $p
  if ($null -ne $p.E3Result -and $AlreadyPrinted -ne 'E3') {
    $e3Why = 'OK'; if ((Key32 $p.E3Result) -eq 'E00000A7') { $e3Why = 'no interrupt resources; use UEFI R447H or later' } elseif ((Key32 $p.E3Result) -eq 'E00000A8') { $e3Why = 'round timeout or clear/readback failure; GPU remains resident' } elseif ((Key32 $p.E3Result) -eq 'E00000A9') { $e3Why = 'interrupt setup/write failure' }
    Sum ('E3 result {0} ({1}); interrupts {2}; rounds {3}/64; waits {4}; nonstall/stall {5}/{6}; stall units {7}; max wait us {8}; total us {9}; timeouts {10}; MC first {11}/{12}, last {13}/{14}' -f (Hex $p.E3Result), $e3Why, (Hex $p.E3HaveInterrupts), (Hex $p.E3Rounds), (Hex $p.E3Waits), (Hex $p.E3NonstallCount), (Hex $p.E3StallCount), (Hex $p.E3StallUnits), (Hex $p.E3MaxWaitUs), (Hex $p.E3TotalUs), (Hex $p.E3Timeouts), (Hex $p.E3FirstMcIntr0), (Hex $p.E3FirstMcIntr1), (Hex $p.E3LastMcIntr0), (Hex $p.E3LastMcIntr1))
  }
  $errors = @($p.PSObject.Properties | Where-Object { $_.Name -match 'Priv.*(?:ErrorCount|ErrorDropped|AckTimeouts)$' -and $_.Value -ne 0 })
  if ($errors.Count) {
    $note = ''
    # Records: 16 DWORDs each, word 0 = rejected write address.
    $addrs = @()
    $blob = $p.B3cC2bPrivWriteErrors
    if ($blob -is [byte[]]) {
      for ($o = 0; $o + 4 -le $blob.Length; $o += 64) { $addrs += ('{0:X8}' -f [BitConverter]::ToUInt32($blob, $o)) }
    }
    if ($addrs.Count) { $note = ' (C2b rejected: ' + ($addrs -join ', ') + ')' }
    if ($errors.Count -eq 1 -and $errors[0].Name -eq 'B3cC2bPrivWriteErrorCount' -and (($addrs | Sort-Object) -join ',') -eq '00419DEC,00419DF4') {
      $note = ' (known: the sw_nonctx netlist writes 0 to 0x419DEC and 0x419DF4 and this GPC rejects them; same since 0.4.x, harmless)'
    }
    Sum ('priv-ring errors: ' + (($errors | ForEach-Object { '{0}={1}' -f $_.Name, $_.Value }) -join ' ') + $note)
  }
  if ($Detail -or ($p.Verbose -eq 1 -and $p.E5VerboseActive -eq 1)) {
    Log ('Detailed registry trace (driver verbose active: {0})' -f $p.E5VerboseActive)
    foreach ($prop in ($p.PSObject.Properties | Sort-Object Name)) {
      if ($prop.Name -match '^(PSPath|PSParentPath|PSChildName|PSDrive|PSProvider|Fw)') { continue }
      if ($prop.Value -is [byte[]]) {
        $bytes = [byte[]]$prop.Value
        Log ('  {0}: {1} bytes' -f $prop.Name, $bytes.Length)
        for ($i = 0; $i -lt $bytes.Length; $i += 32) {
          Log ('    {0:X4}  {1}' -f $i, [BitConverter]::ToString($bytes, $i, [Math]::Min(32, $bytes.Length - $i)))
        }
      } elseif ($prop.Value -is [int] -or $prop.Value -is [uint32]) {
        Log ('  {0} = {1}' -f $prop.Name, (Hex $prop.Value))
      }
    }
  }
}

function Initialize-H1 {
  # H1 (0.16.0): per-process GPU VA spaces. All logic in C# so a worker is fast.
  $src = @'
using System;
using System.Collections.Generic;
using System.Runtime.InteropServices;
using System.Threading;
using Microsoft.Win32.SafeHandles;
public static class SwGpuH1 {
  public const UInt32 IoAlloc = 0x22E020u, IoFree = 0x22E024u, IoCopy = 0x22E028u, IoInfo = 0x22E02Cu;
  public const UInt32 StAccess = 0xC0000005u, StNotReady = 0xC00000A3u;
  [StructLayout(LayoutKind.Sequential)] struct IfData { public Int32 cbSize; public Guid guid; public Int32 flags; public IntPtr reserved; }
  [DllImport("setupapi.dll", CharSet=CharSet.Unicode, SetLastError=true)] static extern IntPtr SetupDiGetClassDevs(ref Guid g, IntPtr e, IntPtr w, UInt32 f);
  [DllImport("setupapi.dll", SetLastError=true)] static extern bool SetupDiEnumDeviceInterfaces(IntPtr s, IntPtr d, ref Guid g, UInt32 i, ref IfData data);
  [DllImport("setupapi.dll", CharSet=CharSet.Unicode, SetLastError=true)] static extern bool SetupDiGetDeviceInterfaceDetail(IntPtr s, ref IfData data, IntPtr detail, UInt32 size, out UInt32 required, IntPtr devinfo);
  [DllImport("setupapi.dll", SetLastError=true)] static extern bool SetupDiDestroyDeviceInfoList(IntPtr s);
  [DllImport("kernel32.dll", CharSet=CharSet.Unicode, SetLastError=true)] static extern SafeFileHandle CreateFile(string n, UInt32 a, UInt32 share, IntPtr sec, UInt32 disp, UInt32 flags, IntPtr template);
  [DllImport("kernel32.dll", SetLastError=true)] static extern bool DeviceIoControl(SafeFileHandle h, UInt32 code, byte[] inBuf, UInt32 inSize, byte[] outBuf, UInt32 outSize, out UInt32 returned, IntPtr ov);
  static SafeFileHandle keep;   // a leaking worker keeps its handle until process exit

  public static SafeFileHandle Open() {
    Guid g = new Guid("2cc9cb4d-6412-4f31-a781-5d781e094b63");
    IntPtr set = SetupDiGetClassDevs(ref g, IntPtr.Zero, IntPtr.Zero, 0x12);
    if (set == new IntPtr(-1)) throw new System.ComponentModel.Win32Exception(Marshal.GetLastWin32Error());
    try {
      for (UInt32 i = 0; i < 32; ++i) {
        IfData d = new IfData(); d.cbSize = Marshal.SizeOf(typeof(IfData));
        if (!SetupDiEnumDeviceInterfaces(set, IntPtr.Zero, ref g, i, ref d)) break;
        UInt32 need; SetupDiGetDeviceInterfaceDetail(set, ref d, IntPtr.Zero, 0, out need, IntPtr.Zero);
        if (need < 8) continue;
        IntPtr b = Marshal.AllocHGlobal((int)need);
        try {
          Marshal.WriteInt32(b, IntPtr.Size == 8 ? 8 : 6);
          if (!SetupDiGetDeviceInterfaceDetail(set, ref d, b, need, out need, IntPtr.Zero)) continue;
          SafeFileHandle h = CreateFile(Marshal.PtrToStringUni(IntPtr.Add(b, 4)), 0xC0000000, 3, IntPtr.Zero, 3, 0, IntPtr.Zero);
          if (!h.IsInvalid) return h;
        } finally { Marshal.FreeHGlobal(b); }
      }
      throw new InvalidOperationException("SwitchGpu interface was not found");
    } finally { SetupDiDestroyDeviceInfoList(set); }
  }

  // Returns the output words; Err is the Win32 error (0 = the IOCTL completed).
  static UInt32[] Call(SafeFileHandle h, UInt32 code, UInt32[] input, int outWords, out int err) {
    byte[] inb = new byte[input.Length * 4];
    Buffer.BlockCopy(input, 0, inb, 0, inb.Length);
    byte[] outb = new byte[Math.Max(outWords, 1) * 4];
    UInt32 got;
    err = 0;
    if (!DeviceIoControl(h, code, inb, (UInt32)inb.Length, outb, (UInt32)(outWords * 4), out got, IntPtr.Zero))
      err = Marshal.GetLastWin32Error();
    UInt32[] w = new UInt32[Math.Max(outWords, 1)];
    Buffer.BlockCopy(outb, 0, w, 0, outb.Length);
    return w;
  }

  public class Buf { public UInt32 Handle, GpuVa, Bytes, Slot, Pages; public IntPtr Cpu; public int Err; }
  public static Buf Alloc(SafeFileHandle h, UInt32 bytes) {
    int err; UInt32[] w = Call(h, IoAlloc, new UInt32[] { 1u, bytes }, 8, out err);
    Buf b = new Buf(); b.Err = err;
    if (err == 0) {
      b.Handle = w[1]; b.GpuVa = w[2]; b.Bytes = w[3]; b.Slot = w[4]; b.Pages = w[5];
      b.Cpu = new IntPtr((long)(((UInt64)w[7] << 32) | w[6]));
    }
    return b;
  }
  public static int Free(SafeFileHandle h, UInt32 handle) { int err; Call(h, IoFree, new UInt32[] { 1u, handle }, 0, out err); return err; }
  public static UInt32[] Info(SafeFileHandle h) {
    int err; UInt32[] w = Call(h, IoInfo, new UInt32[0], 18, out err);
    if (err != 0) throw new System.ComponentModel.Win32Exception(err);
    return w;
  }
  // Copy with retries while the GPU wakes (G1) or a display present holds the gate.
  public static UInt32[] Copy(SafeFileHandle h, UInt32 src, UInt32 dst, UInt32 bytes, out int err, out int retries) {
    DateTime end = DateTime.Now.AddSeconds(20);
    retries = 0;
    while (true) {
      UInt32[] w = Call(h, IoCopy, new UInt32[] { 1u, src, dst, bytes }, 16, out err);
      bool again = (err == 170 || err == 21) || (err == 0 && w[1] == StNotReady);
      if (!again || DateTime.Now > end) return w;
      ++retries;
      Thread.Sleep(err == 170 ? 2 : 100);
    }
  }
  static string X(UInt32 v) { return "0x" + v.ToString("X8"); }
  static void Fill(IntPtr p, int bytes, int seed, int round) {
    UInt32[] w = new UInt32[bytes / 4];
    for (int i = 0; i < w.Length; ++i) w[i] = ((UInt32)seed << 28) | ((UInt32)(round & 0xFF) << 20) | (UInt32)(i & 0xFFFFF);
    byte[] b = new byte[bytes]; Buffer.BlockCopy(w, 0, b, 0, bytes);
    Marshal.Copy(b, 0, p, bytes);
  }
  // -1 = equal; else first different byte offset.
  static int Compare(IntPtr a, int aOff, IntPtr b, int bOff, int bytes) {
    byte[] x = new byte[bytes], y = new byte[bytes];
    Marshal.Copy(IntPtr.Add(a, aOff), x, 0, bytes);
    Marshal.Copy(IntPtr.Add(b, bOff), y, 0, bytes);
    for (int i = 0; i < bytes; ++i) if (x[i] != y[i]) return i;
    return -1;
  }
  static int NonZero(IntPtr p, int off, int bytes) {
    byte[] x = new byte[bytes]; Marshal.Copy(IntPtr.Add(p, off), x, 0, bytes);
    for (int i = 0; i < bytes; ++i) if (x[i] != 0) return i;
    return -1;
  }
  static string InfoLine(UInt32[] i) {
    return String.Format("slot {0}; slots in use {1}; allocs {2}; pages {3}; GPU/SMMU PTEs {4}/{5}; foreign {6}; orphan {7}; isolation ok {8}; copies {9}; failures {10}; rejected {11}; pid {12}; quarantined {13}; resident {14}; online {15}",
      i[1] == 0xFFFFFFFFu ? "-" : i[1].ToString(), i[2], i[3], i[4], i[5], i[6], i[7], i[8], i[9], i[10], i[11], i[12], i[13], i[14], i[16], i[17]);
  }
  public static string[] ParentInfo() {
    using (SafeFileHandle h = Open()) { return new string[] { InfoLine(Info(h)) }; }
  }

  // seed 1: also allocates a third buffer; seed 2 tries to copy from that VA.
  public static string[] Worker(int seed, int rounds, bool leak, string readyName, string goName) {
    List<string> log = new List<string>();
    string p = "W" + seed + ": ";
    bool ok = true;
    const int MiB = 1 << 20;
    SafeFileHandle h = null;
    try {
      h = Open();
      Buf a = Alloc(h, MiB), b = Alloc(h, MiB), c = null;
      if (seed == 1 || leak) c = Alloc(h, 64 * 1024);
      foreach (Buf x in new Buf[] { a, b, c }) {
        if (x == null) continue;
        if (x.Err != 0) { log.Add(p + "ALLOC failed, Win32 error " + x.Err); ok = false; }
        else log.Add(p + String.Format("alloc handle {0}: GPU VA {1}, {2} bytes, slot {3}, CPU VA 0x{4:X}", x.Handle, X(x.GpuVa), x.Bytes, x.Slot, x.Cpu.ToInt64()));
      }
      if (!ok) { log.Add(p + "RESULT FAIL"); return log.ToArray(); }
      if (a.GpuVa != 0x40000000u) { log.Add(p + "first buffer is not at GPU VA 0x40000000"); ok = false; }
      log.Add(p + "info before start: " + InfoLine(Info(h)));
      if (readyName != null && readyName.Length > 0) {
        using (EventWaitHandle ready = new EventWaitHandle(false, EventResetMode.ManualReset, readyName)) ready.Set();
        using (EventWaitHandle go = new EventWaitHandle(false, EventResetMode.ManualReset, goName)) {
          if (!go.WaitOne(60000)) log.Add(p + "start signal not seen (continuing alone)");
        }
      }
      UInt32[] inf = Info(h);
      log.Add(p + "info at start: " + InfoLine(inf));
      if (inf[9] != 1u) { log.Add(p + "isolation check FAILED"); ok = false; }

      int err, retries, totalRetries = 0, done = 0;
      UInt32 maxUs = 0;
      for (int r = 0; r < rounds && ok; ++r) {
        Fill(a.Cpu, MiB, seed, r);
        UInt32[] cr = Copy(h, a.GpuVa, b.GpuVa, (UInt32)MiB, out err, out retries);
        totalRetries += retries;
        if (err != 0 || cr[1] != 0u) {
          log.Add(p + String.Format("round {0}: copy failed, Win32 {1}, result {2}, fault {3}, PBDMA {4}, CE {5}", r, err, X(cr[1]), X(cr[12]), X(cr[13]), X(cr[14])));
          if (cr[1] == StNotReady || err == 21) log.Add(p + "GPU is not resident: run Resident.cmd, or F3On.cmd and restart, then try again");
          ok = false; break;
        }
        if (cr[3] > maxUs) maxUs = cr[3];
        int bad = Compare(a.Cpu, 0, b.Cpu, 0, MiB);
        if (bad >= 0) {
          UInt32 got = (UInt32)Marshal.ReadInt32(b.Cpu, bad & ~3);
          log.Add(p + String.Format("round {0}: MISMATCH at {1}: got {2} (seed in data {3})", r, bad, X(got), got >> 28));
          ok = false; break;
        }
        ++done;
      }
      log.Add(p + String.Format("{0}/{1} rounds of 1 MiB copied and checked with this process's pattern (max wait {2} us, retries {3})", done, rounds, maxUs, totalRetries));

      if (ok) {
        // Sub-page copy: 1000 bytes, from offset 100 to offset 300, the rest of 8 KiB must stay zero.
        Marshal.Copy(new byte[8192], 0, b.Cpu, 8192);
        UInt32[] cr = Copy(h, a.GpuVa + 100u, b.GpuVa + 300u, 1000u, out err, out retries);
        bool subOk = err == 0 && cr[1] == 0u && Compare(a.Cpu, 100, b.Cpu, 300, 1000) < 0 &&
                     NonZero(b.Cpu, 0, 300) < 0 && NonZero(b.Cpu, 1300, 8192 - 1300) < 0;
        log.Add(p + "sub-page copy (1000 bytes, offsets 100 -> 300): " + (subOk ? "OK" : "FAILED, result " + X(cr[1])));
        ok &= subOk;
      }
      if (ok && c != null) {
        Fill(a.Cpu, 64 * 1024, seed, 0xEE);
        UInt32[] cr = Copy(h, a.GpuVa, c.GpuVa, 64u * 1024u, out err, out retries);
        bool cOk = err == 0 && cr[1] == 0u && Compare(a.Cpu, 0, c.Cpu, 0, 64 * 1024) < 0;
        log.Add(p + String.Format("copy into own third buffer at {0}: {1}", X(c.GpuVa), cOk ? "OK" : "FAILED, result " + X(cr[1])));
        ok &= cOk;
      }
      if (ok) {
        // Ranges this handle does not own must be refused.
        UInt32 foreign = 0x40000000u + 514u * 4096u;   // seed 1's third buffer
        var tests = new List<KeyValuePair<string, UInt32[]>>();
        if (seed != 1 && c == null) tests.Add(new KeyValuePair<string, UInt32[]>("other process's buffer VA " + X(foreign), new UInt32[] { foreign, b.GpuVa, 4096u }));
        tests.Add(new KeyValuePair<string, UInt32[]>("unallocated VA 0x41000000", new UInt32[] { 0x41000000u, b.GpuVa, 4096u }));
        tests.Add(new KeyValuePair<string, UInt32[]>("past the end of a buffer", new UInt32[] { a.GpuVa + (UInt32)MiB - 4096u, b.GpuVa, 8192u }));
        tests.Add(new KeyValuePair<string, UInt32[]>("below the user window", new UInt32[] { 0x20000000u, b.GpuVa, 4096u }));
        foreach (var t in tests) {
          UInt32[] cr = Copy(h, t.Value[0], t.Value[1], t.Value[2], out err, out retries);
          bool refused = err == 0 && cr[1] == StAccess;
          log.Add(p + "copy from " + t.Key + ": " + (refused ? "refused (OK)" : "NOT refused, result " + X(cr[1]) + ", Win32 " + err));
          ok &= refused;
        }
      }
      log.Add(p + "info at end: " + InfoLine(Info(h)));
      if (leak) {
        keep = h; h = null;
        log.Add(p + "leaving without FREE: process exit must clean up");
      } else {
        foreach (Buf x in new Buf[] { a, b, c }) if (x != null && Free(h, x.Handle) != 0) { log.Add(p + "FREE failed"); ok = false; }
        UInt32[] after = Info(h);
        if (after[3] != 0u || after[4] != 0u) { log.Add(p + "allocations left after FREE"); ok = false; }
      }
    } catch (Exception e) {
      log.Add(p + "error: " + e.Message);
      ok = false;
    } finally {
      if (h != null) h.Dispose();
    }
    log.Add(p + "RESULT " + (ok ? "PASS" : "FAIL"));
    return log.ToArray();
  }
  // ---- H2a (0.17.0): one channel per VA space, user pushbuffers, fences ----
  public const UInt32 IoChannel = 0x22E030u, IoSubmit = 0x22E034u, IoWait = 0x22E038u;
  public static UInt32[] Channel(SafeFileHandle h, UInt32 op, out int err) {
    DateTime end = DateTime.Now.AddSeconds(20);
    while (true) {
      UInt32[] w = Call(h, IoChannel, new UInt32[] { 1u, op }, 16, out err);
      bool again = err == 170 || err == 21 || (err == 0 && w[1] == StNotReady);
      if (!again || DateTime.Now > end) return w;
      Thread.Sleep(err == 170 ? 2 : 100);
    }
  }
  public static UInt32[] Submit(SafeFileHandle h, UInt32 va, UInt32 dwords, out int err) {
    DateTime end = DateTime.Now.AddSeconds(5);
    while (true) {
      UInt32[] w = Call(h, IoSubmit, new UInt32[] { 1u, va, dwords, 0u }, 16, out err);
      bool again = err == 170 || (err == 0 && w[1] == 0x80000011u);   // gate busy / ring full
      if (!again || DateTime.Now > end) return w;
      Thread.Sleep(1);
    }
  }
  public static UInt32[] Wait(SafeFileHandle h, UInt32 fence, UInt32 ms, out int err) {
    return Call(h, IoWait, new UInt32[] { 1u, fence, ms }, 8, out err);   // 0.18.0: 8 words
  }
  static UInt32 M(UInt32 sub, UInt32 method, UInt32 count) { return 0x20000000u | (count << 16) | (sub << 13) | (method >> 2); }
  // CE2 copy of bytes (multiple of 4 KiB) src -> dst, CE semaphore, host acquire of it.
  static int BuildCopy(IntPtr push, UInt32 pushVa, UInt32 src, UInt32 dst, UInt32 bytes, UInt32 payload) {
    UInt32 sem = pushVa + 0xF000u;
    UInt32[] w = new UInt32[] {
      0x60010000u | (4u << 13), 0xB0B5u,
      M(4, 0x240, 3), 0u, sem, payload,
      M(4, 0x400, 8), 0u, src, 0u, dst, 4096u, 4096u, 4096u, bytes / 4096u,
      M(4, 0x300, 1), 0x38Eu,
      M(0, 0x10, 4), 0u, sem, payload, 1u };
    byte[] b = new byte[w.Length * 4]; Buffer.BlockCopy(w, 0, b, 0, b.Length);
    Marshal.Copy(b, 0, push, b.Length);
    Marshal.WriteInt32(push, 0xF000, 0);
    return w.Length;
  }
  static string ChLine(UInt32[] c) {
    return String.Format("result {0}, chid {1}, slot {2}, runlist {3} entries ({4} polls), preempt polls {5}, ccsr {6}/{7}, engine {8}, fifo intr {9}, PBDMA intr {10}, MMU fault {11}, ctx magic {12}, priv PTEs {13}",
      X(c[1]), c[2], c[3], c[5], c[6], c[7], X(c[8]), X(c[9]), X(c[10]), X(c[11]), X(c[12]), X(c[13]), X(c[14]), c[15]);
  }
  static string SubLine(UInt32[] r) {
    return String.Format("result {0}, fence {1}, completed {2}, put/get {3}/{4}, ccsr {5}, engine {6}, fifo intr {7}, PBDMA intr {8}, MMU fault {9}, GR intr {10}, FECS ctx {11}, CE intr {12}, lost {13}",
      X(r[1]), r[2], r[3], r[4], r[5], X(r[7]), X(r[8]), X(r[9]), X(r[10]), X(r[11]), X(r[12]), X(r[13]), X(r[14]), r[15]);
  }
  public static string[] ChanWorker(int seed, int rounds, bool leak, string readyName, string goName) {
    List<string> log = new List<string>();
    string p = "C" + seed + ": ";
    bool ok = true;
    const int MiB = 1 << 20;
    SafeFileHandle h = null;
    try {
      h = Open();
      Buf a = Alloc(h, MiB), b = Alloc(h, MiB), pb = Alloc(h, 64 * 1024);
      foreach (Buf x in new Buf[] { a, b, pb }) {
        if (x.Err != 0) { log.Add(p + "ALLOC failed, Win32 error " + x.Err); ok = false; }
        else log.Add(p + String.Format("alloc handle {0}: GPU VA {1}, {2} bytes, slot {3}", x.Handle, X(x.GpuVa), x.Bytes, x.Slot));
      }
      if (!ok) { log.Add(p + "RESULT FAIL"); return log.ToArray(); }
      int err;
      UInt32[] ch = Channel(h, 1u, out err);
      log.Add(p + "channel create: " + (err != 0 ? "Win32 " + err : ChLine(ch)));
      if (err != 0 || ch[1] != 0u) {
        if (err == 0 && ch[1] == StNotReady) log.Add(p + "GPU is not resident: run Resident.cmd, or F3On.cmd and restart, then try again");
        log.Add(p + "RESULT FAIL"); return log.ToArray();
      }
      log.Add(p + "info before start: " + InfoLine(Info(h)));
      if (readyName != null && readyName.Length > 0) {
        using (EventWaitHandle ready = new EventWaitHandle(false, EventResetMode.ManualReset, readyName)) ready.Set();
        using (EventWaitHandle go = new EventWaitHandle(false, EventResetMode.ManualReset, goName)) {
          if (!go.WaitOne(60000)) log.Add(p + "start signal not seen (continuing alone)");
        }
      }
      log.Add(p + "info at start: " + InfoLine(Info(h)));
      int done = 0; UInt32 maxUs = 0;
      for (int r = 0; r < rounds && ok; ++r) {
        Fill(a.Cpu, MiB, seed, r);
        int n = BuildCopy(pb.Cpu, pb.GpuVa, a.GpuVa, b.GpuVa, (UInt32)MiB, 0xC1000000u | ((UInt32)seed << 16) | (UInt32)r);
        UInt32[] sr = Submit(h, pb.GpuVa, (UInt32)n, out err);
        if (err != 0 || sr[1] != 0u) { log.Add(p + String.Format("round {0}: submit failed, Win32 {1}: {2}", r, err, SubLine(sr))); ok = false; break; }
        UInt32[] wr = Wait(h, sr[2], 2000u, out err);
        if (err != 0 || wr[1] != 0u) {
          log.Add(p + String.Format("round {0}: fence {1} not reached, Win32 {2}, result {3}, completed {4}, lost {5}", r, sr[2], err, X(wr[1]), wr[2], wr[5]));
          UInt32[] st = Submit(h, 0x41000000u, 1u, out err);   // refused, but returns the current registers
          log.Add(p + "registers: " + SubLine(st));
          ok = false; break;
        }
        if (wr[3] > maxUs) maxUs = wr[3];
        int bad = Compare(a.Cpu, 0, b.Cpu, 0, MiB);
        if (bad >= 0) {
          UInt32 got = (UInt32)Marshal.ReadInt32(b.Cpu, bad & ~3);
          log.Add(p + String.Format("round {0}: MISMATCH at {1}: got {2} (seed in data {3})", r, bad, X(got), got >> 28));
          ok = false; break;
        }
        ++done;
      }
      log.Add(p + String.Format("{0}/{1} rounds: own pushbuffer on own channel copied 1 MiB, fence reached, data checked (max wait {2} us)", done, rounds, maxUs));
      if (ok) {
        UInt32[] sr = Submit(h, 0x41000000u, 4u, out err);
        bool refused = err == 0 && sr[1] == StAccess;
        log.Add(p + "submit of a pushbuffer outside own memory: " + (refused ? "refused (OK)" : "NOT refused, " + SubLine(sr)));
        ok &= refused;
      }
      log.Add(p + "info at end: " + InfoLine(Info(h)));
      if (leak) {
        keep = h; h = null;
        log.Add(p + "leaving without destroying the channel or FREE: process exit must clean up");
      } else {
        UInt32[] dr = Channel(h, 2u, out err);
        log.Add(p + "channel destroy: " + (err != 0 ? "Win32 " + err : ChLine(dr)));
        if (err != 0 || dr[1] != 0u) ok = false;
        foreach (Buf x in new Buf[] { a, b, pb }) if (Free(h, x.Handle) != 0) { log.Add(p + "FREE failed"); ok = false; }
      }
    } catch (Exception e) {
      log.Add(p + "error: " + e.Message);
      ok = false;
    } finally {
      if (h != null) h.Dispose();
    }
    log.Add(p + "RESULT " + (ok ? "PASS" : "FAIL"));
    return log.ToArray();
  }
  // ---- H2c (0.18.0): fault and hang recovery ----
  public const UInt32 StFaulted = 0xC0000185u;
  // Copy + fence on an existing channel; true when the data matches.
  static bool GoodRound(SafeFileHandle h, Buf a, Buf b, Buf pb, int seed, int r, List<string> log, string p, out UInt32 recovered) {
    int err;
    recovered = 0;
    Fill(a.Cpu, 1 << 20, seed, r);
    int n = BuildCopy(pb.Cpu, pb.GpuVa, a.GpuVa, b.GpuVa, 1u << 20, 0xC2000000u | ((UInt32)seed << 16) | (UInt32)(r & 0xFFFF));
    UInt32[] sr = Submit(h, pb.GpuVa, (UInt32)n, out err);
    if (err != 0 || sr[1] != 0u) { log.Add(p + String.Format("round {0}: submit failed, Win32 {1}: {2}", r, err, SubLine(sr))); return false; }
    UInt32[] wr = Wait(h, sr[2], 10000u, out err);
    recovered = wr[6];
    if (err != 0 || wr[1] != 0u) {
      log.Add(p + String.Format("round {0}: fence {1} not reached, Win32 {2}, result {3}, completed {4}, lost {5}", r, sr[2], err, X(wr[1]), wr[2], wr[5]));
      return false;
    }
    int bad = Compare(a.Cpu, 0, b.Cpu, 0, 1 << 20);
    if (bad >= 0) {
      UInt32 got = (UInt32)Marshal.ReadInt32(b.Cpu, bad & ~3);
      log.Add(p + String.Format("round {0}: MISMATCH at {1}: got {2} (seed in data {3})", r, bad, X(got), got >> 28));
      return false;
    }
    return true;
  }
  // role 1 = innocent (copies until doneName is set), 2 = MMU fault, 3 = hang.
  public static string[] FaultWorker(int role, string readyName, string goName, string doneName) {
    List<string> log = new List<string>();
    string p = "F" + role + ": ";
    bool ok = true;
    SafeFileHandle h = null;
    int err;
    try {
      h = Open();
      Buf a = Alloc(h, 1u << 20), b = Alloc(h, 1u << 20), pb = Alloc(h, 64 * 1024);
      if (a.Err != 0 || b.Err != 0 || pb.Err != 0) { log.Add(p + "ALLOC failed"); log.Add(p + "RESULT FAIL"); return log.ToArray(); }
      UInt32[] ch = Channel(h, 1u, out err);
      log.Add(p + "channel create: " + (err != 0 ? "Win32 " + err : ChLine(ch)));
      if (err != 0 || ch[1] != 0u) { log.Add(p + "RESULT FAIL"); return log.ToArray(); }
      if (readyName != null && readyName.Length > 0) {
        using (EventWaitHandle ready = new EventWaitHandle(false, EventResetMode.ManualReset, readyName)) ready.Set();
        using (EventWaitHandle go = new EventWaitHandle(false, EventResetMode.ManualReset, goName)) go.WaitOne(60000);
      }
      UInt32 rec;
      if (role == 1) {
        int r = 0, recSeen = 0;
        DateTime end = DateTime.Now.AddSeconds(150);
        using (EventWaitHandle done = new EventWaitHandle(false, EventResetMode.ManualReset, doneName)) {
          while (ok && DateTime.Now < end && !done.WaitOne(0)) {
            ok = GoodRound(h, a, b, pb, 1, r, log, p, out rec);
            if (rec != 0u) ++recSeen;
            ++r;
          }
        }
        log.Add(p + String.Format("innocent: {0} rounds of 1 MiB copied and checked while the others faulted (waits that saw a recovery: {1})", ok ? r : r - 1, recSeen));
        if (r < 5) { log.Add(p + "too few rounds"); ok = false; }
      } else {
        for (int r = 0; r < 3 && ok; ++r) ok = GoodRound(h, a, b, pb, role, r, log, p, out rec);
        log.Add(p + "3 good rounds before the bad one: " + (ok ? "OK" : "FAILED"));
        if (ok) {
          UInt32[] w;
          if (role == 2) {
            // CE2 copy from a VA this channel does not map: GMMU fault.
            w = new UInt32[] { 0x60010000u | (4u << 13), 0xB0B5u,
              M(4, 0x400, 8), 0u, 0x41000000u, 0u, b.GpuVa, 4096u, 4096u, 4096u, 1u,
              M(4, 0x300, 1), 0x386u };
          } else {
            // Host semaphore acquire of a value that is never written: hang.
            Marshal.WriteInt32(pb.Cpu, 0xF100, 0);
            w = new UInt32[] { M(0, 0x10, 4), 0u, pb.GpuVa + 0xF100u, 0xDEADu, 1u };
          }
          byte[] bytes = new byte[w.Length * 4]; Buffer.BlockCopy(w, 0, bytes, 0, bytes.Length);
          Marshal.Copy(bytes, 0, pb.Cpu, bytes.Length);
          DateTime t0 = DateTime.Now;
          UInt32[] sr = Submit(h, pb.GpuVa, (UInt32)w.Length, out err);
          log.Add(p + (role == 2 ? "faulting" : "hanging") + " pushbuffer submitted: " + SubLine(sr));
          UInt32[] wr = Wait(h, sr[2], 10000u, out err);
          double sec = (DateTime.Now - t0).TotalSeconds;
          bool faulted = err == 0 && wr[1] == StFaulted;
          log.Add(p + String.Format("wait: result {0} after {1:F1} s, completed {2}, recovered here {3}: {4}", X(wr[1]), sec, wr[2], wr[6],
            faulted ? "blamed as expected (OK)" : "NOT reported as faulted"));
          ok &= faulted;
          UInt32[] again = Submit(h, pb.GpuVa, 1u, out err);
          bool refused = err == 0 && again[1] == StFaulted;
          log.Add(p + "next submit on the blamed channel: " + (refused ? "refused as faulted (OK)" : "result " + X(again[1])));
          ok &= refused;
          UInt32[] dr = Channel(h, 2u, out err);
          log.Add(p + "destroy blamed channel: " + (err != 0 ? "Win32 " + err : "result " + X(dr[1])));
          UInt32[] nc = Channel(h, 1u, out err);
          log.Add(p + "new channel: " + (err != 0 ? "Win32 " + err : ChLine(nc)));
          if (err != 0 || nc[1] != 0u) ok = false;
          for (int r = 10; r < 13 && ok; ++r) ok = GoodRound(h, a, b, pb, role, r, log, p, out rec);
          log.Add(p + "3 good rounds on the new channel: " + (ok ? "OK" : "FAILED"));
        }
      }
      Channel(h, 2u, out err);
      foreach (Buf x in new Buf[] { a, b, pb }) Free(h, x.Handle);
    } catch (Exception e) {
      log.Add(p + "error: " + e.Message);
      ok = false;
    } finally {
      if (h != null) h.Dispose();
    }
    log.Add(p + "RESULT " + (ok ? "PASS" : "FAIL"));
    return log.ToArray();
  }
  // ---- H3a (0.19.0): NVK kernel interface (swgpu-uapi.h) ----
  public const UInt32 H3Info = 0x22E040u, H3Alloc = 0x22E044u, H3Free = 0x22E048u, H3Bind = 0x22E04Cu;
  public const UInt32 H3CtxCreate = 0x22E050u, H3CtxDestroy = 0x22E054u, H3Exec = 0x22E058u, H3Wait = 0x22E05Cu;
  static byte[] CallB(SafeFileHandle h, UInt32 code, byte[] inb, int outLen, out int err) {
    byte[] outb = new byte[Math.Max(outLen, 1)];
    UInt32 got; err = 0;
    if (!DeviceIoControl(h, code, inb, (UInt32)inb.Length, outb, (UInt32)outLen, out got, IntPtr.Zero))
      err = Marshal.GetLastWin32Error();
    return outb;
  }
  static void P32(byte[] b, int o, UInt32 v) { BitConverter.GetBytes(v).CopyTo(b, o); }
  static void P64(byte[] b, int o, UInt64 v) { BitConverter.GetBytes(v).CopyTo(b, o); }
  static UInt32 G32(byte[] b, int o) { return BitConverter.ToUInt32(b, o); }
  static UInt64 G64(byte[] b, int o) { return BitConverter.ToUInt64(b, o); }
  public class H3Mem { public UInt32 Handle; public UInt64 Size; public IntPtr Cpu; public int Err; }
  static H3Mem MemAlloc(SafeFileHandle h, UInt64 size) {
    byte[] b = new byte[32]; P32(b, 0, 1u); P64(b, 8, size);
    int err; byte[] o = CallB(h, H3Alloc, b, 32, out err);
    H3Mem m = new H3Mem(); m.Err = err;
    if (err == 0) { m.Handle = G32(o, 16); m.Size = G64(o, 8); m.Cpu = new IntPtr((long)G64(o, 24)); }
    return m;
  }
  static int MemFree(SafeFileHandle h, UInt32 handle) {
    byte[] b = new byte[8]; P32(b, 0, 1u); P32(b, 4, handle);
    int err; CallB(h, H3Free, b, 0, out err); return err;
  }
  // ops: {op, mem, va, size}
  static UInt32 Bind(SafeFileHandle h, UInt32 op, UInt32 mem, UInt64 va, UInt64 size) {
    byte[] b = new byte[16 + 64 * 40]; P32(b, 0, 1u); P32(b, 4, 1u);
    P32(b, 16, op); P32(b, 20, mem); P64(b, 24, va); P64(b, 32, size); P64(b, 40, 0u); P32(b, 48, 0u);
    int err; byte[] o = CallB(h, H3Bind, b, b.Length, out err);
    return err != 0 ? 0xE0000000u | (UInt32)err : G32(o, 8);
  }
  static UInt32 CtxCreate(SafeFileHandle h, out UInt32 ctx) {
    DateTime end = DateTime.Now.AddSeconds(20);
    while (true) {
      byte[] b = new byte[16]; P32(b, 0, 1u); P32(b, 4, 0x1Fu);
      int err; byte[] o = CallB(h, H3CtxCreate, b, 16, out err);
      ctx = err == 0 ? G32(o, 8) : 0u;
      UInt32 r = err != 0 ? 0xE0000000u | (UInt32)err : G32(o, 12);
      if ((err == 170 || r == StNotReady) && DateTime.Now < end) { Thread.Sleep(err == 170 ? 2 : 100); continue; }
      return r;
    }
  }
  static int CtxDestroy(SafeFileHandle h, UInt32 ctx) {
    byte[] b = new byte[8]; P32(b, 0, 1u); P32(b, 4, ctx);
    int err; CallB(h, H3CtxDestroy, b, 0, out err); return err;
  }
  static UInt32 Exec(SafeFileHandle h, UInt32 ctx, UInt64 va, UInt32 dw, out UInt64 fence) {
    DateTime end = DateTime.Now.AddSeconds(5);
    while (true) {
      byte[] b = new byte[24 + 32 * 16]; P32(b, 0, 1u); P32(b, 4, ctx); P32(b, 8, 1u);
      P64(b, 24, va); P32(b, 32, dw); P32(b, 36, 0u);
      int err; byte[] o = CallB(h, H3Exec, b, b.Length, out err);
      fence = err == 0 ? G64(o, 16) : 0u;
      UInt32 r = err != 0 ? 0xE0000000u | (UInt32)err : G32(o, 12);
      if ((err == 170 || r == 0x80000011u) && DateTime.Now < end) { Thread.Sleep(1); continue; }
      return r;
    }
  }
  static UInt32 H3WaitFence(SafeFileHandle h, UInt32 ctx, UInt64 fence, UInt32 ms, out UInt64 done) {
    byte[] b = new byte[32]; P32(b, 0, 1u); P32(b, 4, ctx); P64(b, 8, fence); P32(b, 16, ms);
    int err; byte[] o = CallB(h, H3Wait, b, 32, out err);
    done = err == 0 ? G64(o, 24) : 0u;
    return err != 0 ? 0xE0000000u | (UInt32)err : G32(o, 20);
  }
  // CE2 copy with 64-bit VAs, CE semaphore + host acquire in the push memory.
  static int BuildCopy64(IntPtr push, UInt64 pushVa, UInt64 src, UInt64 dst, UInt32 bytes, UInt32 payload) {
    UInt64 sem = pushVa + 0xF000u;
    UInt32[] w = new UInt32[] {
      0x60010000u | (4u << 13), 0xB0B5u,
      M(4, 0x240, 3), (UInt32)(sem >> 32), (UInt32)sem, payload,
      M(4, 0x400, 8), (UInt32)(src >> 32), (UInt32)src, (UInt32)(dst >> 32), (UInt32)dst, 4096u, 4096u, 4096u, bytes / 4096u,
      M(4, 0x300, 1), 0x38Eu,
      M(0, 0x10, 4), (UInt32)(sem >> 32), (UInt32)sem, payload, 1u };
    byte[] b = new byte[w.Length * 4]; Buffer.BlockCopy(w, 0, b, 0, b.Length);
    Marshal.Copy(b, 0, push, b.Length);
    Marshal.WriteInt32(push, 0xF000, 0);
    return w.Length;
  }
  static bool H3Copy(SafeFileHandle h, UInt32 ctx, H3Mem push, UInt64 pushVa, UInt64 src, UInt64 dst, UInt32 bytes,
                     UInt32 payload, List<string> log, string what, out UInt32 waitResult) {
    int n = BuildCopy64(push.Cpu, pushVa, src, dst, bytes, payload);
    UInt64 fence, done;
    UInt32 r = Exec(h, ctx, pushVa, (UInt32)n, out fence);
    waitResult = 0xFFFFFFFFu;
    if (r != 0u) { log.Add("H3: " + what + ": exec result " + X(r)); return false; }
    waitResult = H3WaitFence(h, ctx, fence, 10000u, out done);
    if (waitResult != 0u) { log.Add("H3: " + what + String.Format(": wait result {0}, fence {1}, completed {2}", X(waitResult), fence, done)); return false; }
    return true;
  }
  public static string[] H3Test(bool leak) {
    List<string> log = new List<string>();
    bool ok = true;
    SafeFileHandle h = null;
    const UInt32 MiB = 1u << 20;
    try {
      h = Open();
      int err;
      byte[] info = CallB(h, H3Info, new byte[112], 112, out err);
      if (err != 0) { log.Add("H3: INFO failed, Win32 " + err + " (switchgpu 0.19.0 or later required)"); log.Add("H3: RESULT FAIL"); return log.ToArray(); }
      log.Add(String.Format("H3: driver {0}, chipset {1}, GPC/TPC {2}/{3}, SM {4}, resident {5}, VA {6}-{7}, memory {8} MiB, timestamp {9}, classes 3D {10} compute {11} copy {12}",
        X(G32(info, 4)), X(G32(info, 8)), G32(info, 12), G32(info, 16), G32(info, 20), G32(info, 24),
        "0x" + G64(info, 32).ToString("X"), "0x" + G64(info, 40).ToString("X"), G64(info, 48) >> 20, G64(info, 56),
        X(G32(info, 64)), X(G32(info, 68)), X(G32(info, 72))));
      H3Mem src = MemAlloc(h, MiB), dst = MemAlloc(h, MiB), push = MemAlloc(h, 64 * 1024);
      if (src.Err != 0 || dst.Err != 0 || push.Err != 0) { log.Add("H3: MEM_ALLOC failed"); log.Add("H3: RESULT FAIL"); return log.ToArray(); }
      const UInt64 VA_SRC = 0x100000000ul, VA_ALIAS = 0x7F00000000ul, VA_DST = 0x300000000ul, VA_PUSH = 0x400000000ul;
      UInt32 b1 = Bind(h, 1u, src.Handle, VA_SRC, MiB), b2 = Bind(h, 1u, src.Handle, VA_ALIAS, MiB);
      UInt32 b3 = Bind(h, 1u, dst.Handle, VA_DST, MiB), b4 = Bind(h, 1u, push.Handle, VA_PUSH, 64 * 1024);
      log.Add(String.Format("H3: bind src at 0x{0:X} and 0x{1:X} (alias), dst at 0x{2:X}, push at 0x{3:X}: {4} {5} {6} {7}",
        VA_SRC, VA_ALIAS, VA_DST, VA_PUSH, X(b1), X(b2), X(b3), X(b4)));
      ok = b1 == 0u && b2 == 0u && b3 == 0u && b4 == 0u;
      UInt32 bad = Bind(h, 1u, src.Handle, 0x18000000ul, MiB);
      log.Add("H3: bind into the kernel window (0x18000000): " + (bad != 0u ? "refused (OK)" : "NOT refused"));
      ok &= bad != 0u;
      UInt32 ca, cb;
      UInt32 ra = CtxCreate(h, out ca), rb = CtxCreate(h, out cb);
      log.Add(String.Format("H3: two contexts on one VM: {0} (chid {1}), {2} (chid {3})", X(ra), ca, X(rb), cb));
      if (ra != 0u || rb != 0u) { if (ra == StNotReady) log.Add("H3: GPU is not resident: run Resident.cmd, or F3On.cmd and restart"); ok = false; }
      UInt32 wr;
      if (ok) {
        int good = 0;
        for (int r = 0; r < 20 && ok; ++r) {
          Fill(src.Cpu, (int)MiB, 4, r);
          Marshal.Copy(new byte[MiB], 0, dst.Cpu, (int)MiB);
          bool useB = (r & 1) != 0;
          ok = H3Copy(h, useB ? cb : ca, push, VA_PUSH, useB ? VA_ALIAS : VA_SRC, VA_DST, MiB, 0xC3000000u | (UInt32)r, log,
                      String.Format("round {0} (context {1}, from {2})", r, useB ? "B" : "A", useB ? "alias" : "src"), out wr);
          if (ok && Compare(src.Cpu, 0, dst.Cpu, 0, (int)MiB) >= 0) { log.Add("H3: round " + r + ": data MISMATCH"); ok = false; }
          if (ok) ++good;
        }
        log.Add(String.Format("H3: {0}/20 rounds of 1 MiB copied, alternating the two contexts and the two VAs of the same memory", good));
      }
      if (ok) {
        UInt32 ub = Bind(h, 2u, 0u, VA_ALIAS, MiB);
        log.Add("H3: unbind the alias: " + X(ub));
        DateTime t0 = DateTime.Now;
        bool copied = H3Copy(h, cb, push, VA_PUSH, VA_ALIAS, VA_DST, 4096u, 0xC3FF0000u, log, "copy from the unbound alias", out wr);
        log.Add(String.Format("H3: copy from the unbound VA after {0:F1} s: {1}", (DateTime.Now - t0).TotalSeconds,
          !copied && wr == StFaulted ? "context faulted as expected (OK)" : (copied ? "NOT faulted" : "result " + X(wr))));
        ok &= !copied && wr == StFaulted;
        UInt64 f2;
        UInt32 ex = Exec(h, ca, VA_PUSH, 1u, out f2);
        log.Add("H3: the other context after the GPU restart: " + (ex == 0xC00002B6u ? "lost as expected (OK)" : "result " + X(ex)));
        ok &= ex == 0xC00002B6u;
        CtxDestroy(h, ca); CtxDestroy(h, cb);
        UInt32 cc; UInt32 rc = CtxCreate(h, out cc);
        log.Add(String.Format("H3: new context on the same VM: {0} (chid {1})", X(rc), cc));
        if (rc == 0u) {
          Fill(src.Cpu, (int)MiB, 4, 99);
          bool again = H3Copy(h, cc, push, VA_PUSH, VA_SRC, VA_DST, MiB, 0xC3AA0000u, log, "copy after recovery", out wr) &&
                       Compare(src.Cpu, 0, dst.Cpu, 0, (int)MiB) < 0;
          log.Add("H3: VM tables survived the restart, copy on the new context: " + (again ? "OK" : "FAILED"));
          ok &= again;
          if (!leak) CtxDestroy(h, cc);
        } else ok = false;
      }
      if (leak) {
        keep = h; h = null;
        log.Add("H3: leaving without CTX_DESTROY / MEM_FREE: process exit must clean up");
      } else {
        foreach (H3Mem m in new H3Mem[] { src, dst, push }) if (MemFree(h, m.Handle) != 0) { log.Add("H3: MEM_FREE failed"); ok = false; }
      }
    } catch (Exception e) {
      log.Add("H3: error: " + e.Message);
      ok = false;
    } finally {
      if (h != null) h.Dispose();
    }
    log.Add("H3: RESULT " + (ok ? "PASS" : "FAIL"));
    return log.ToArray();
  }
}
'@
  if (-not ('SwGpuH1' -as [type])) { Add-Type -TypeDefinition $src -Language CSharp }
}

function Invoke-H1Mem([string]$WorkerMode = 'MemWorker', [string]$Tag = 'H1') {
  Initialize-H1
  $ps = Join-Path $PSHOME 'powershell.exe'
  $self = $MyInvocation.PSCommandPath
  if (-not $self) { $self = Join-Path $Here 'Gpu.ps1' }
  $tmp = Join-Path $env:TEMP ('swgpu-' + $Tag.ToLower())
  New-Item -ItemType Directory -Force $tmp | Out-Null
  try { Sum ($Tag + ' parent before: ' + ([SwGpuH1]::ParentInfo() -join ' ')) } catch { Sum ($Tag + ' IOCTL failed (switchgpu 0.16.0 or later required): ' + $_.Exception.Message); return }
  $go = New-Object System.Threading.EventWaitHandle($false, [System.Threading.EventResetMode]::ManualReset, ('Local\SwGpu' + $Tag + 'Go'))
  $go.Reset() | Out-Null
  $ready = @()
  $procs = @()
  foreach ($seed in 1, 2) {
    $ev = New-Object System.Threading.EventWaitHandle($false, [System.Threading.EventResetMode]::ManualReset, ('Local\SwGpu' + $Tag + 'Ready' + $seed))
    $ev.Reset() | Out-Null
    $ready += $ev
    $out = Join-Path $tmp ('w' + $seed + '.txt')
    Remove-Item $out -ErrorAction SilentlyContinue
    $procs += Start-Process -FilePath $ps -PassThru -NoNewWindow -RedirectStandardOutput $out `
      -ArgumentList @('-NoProfile', '-ExecutionPolicy', 'Bypass', '-File', ('"' + $self + '"'), '-Mode', $WorkerMode, '-Seed', $seed)
  }
  # WaitAll is not allowed on the STA thread of Windows PowerShell: wait one by one.
  $deadline = (Get-Date).AddSeconds(90)
  $both = $true
  foreach ($ev in $ready) {
    $left = [int][Math]::Max(0, ($deadline - (Get-Date)).TotalMilliseconds)
    if (-not $ev.WaitOne($left)) { $both = $false }
  }
  Sum ($Tag + ' both workers allocated before the start signal: ' + $(if ($both) { 'yes' } else { 'no (timeout)' }))
  $go.Set() | Out-Null
  foreach ($p in $procs) { if (-not $p.WaitForExit(240000)) { Sum ($Tag + ' worker pid {0} did not finish; stopping it' -f $p.Id); $p.Kill() } }
  $pass = $both
  $slots = @()
  foreach ($seed in 1, 2) {
    $lines = @(Get-Content (Join-Path $tmp ('w' + $seed + '.txt')) -ErrorAction SilentlyContinue)
    if (-not $lines.Count) { Sum (('{0}: no output') -f $seed); $pass = $false }
    foreach ($l in $lines) { Sum $l }
    if (-not ($lines -match 'RESULT PASS')) { $pass = $false }
    $m = $lines | Select-String -Pattern 'info at start: slot (\d+); slots in use (\d+)' | Select-Object -First 1
    if ($m) {
      $slots += [int]$m.Matches[0].Groups[1].Value
      if ([int]$m.Matches[0].Groups[2].Value -lt 2) { Sum ('W{0}: fewer than 2 VA spaces were live at the start' -f $seed); $pass = $false }
    }
  }
  if ($slots.Count -eq 2 -and $slots[0] -eq $slots[1]) { Sum ($Tag + ' both workers got the same VA space: FAIL'); $pass = $false }
  # Third process: allocates and exits without FREE; its VA space must come back.
  $out3 = Join-Path $tmp 'w3.txt'
  Remove-Item $out3 -ErrorAction SilentlyContinue
  $p3 = Start-Process -FilePath $ps -PassThru -NoNewWindow -RedirectStandardOutput $out3 `
    -ArgumentList @('-NoProfile', '-ExecutionPolicy', 'Bypass', '-File', ('"' + $self + '"'), '-Mode', $WorkerMode, '-Seed', 3, '-Leak')
  if (-not $p3.WaitForExit(240000)) { $p3.Kill(); $pass = $false }
  foreach ($l in @(Get-Content $out3 -ErrorAction SilentlyContinue)) { Sum $l }
  Start-Sleep -Milliseconds 500
  $after = [SwGpuH1]::ParentInfo() -join ' '
  Sum ($Tag + ' parent after: ' + $after)
  if ($after -notmatch 'slots in use 0;') { Sum ($Tag + ' a VA space was not returned after its process exited: FAIL'); $pass = $false }
  $q = Get-ItemProperty $Key -ErrorAction SilentlyContinue
  Sum ($Tag + ' driver: cleanups {0}; last copy result {1}; meta PA {2}; H2 cleanups {3}; last channel create/submit {4}/{5}' -f $q.H1Cleanups, (Hex $q.H1LastCopyResult), (Hex $q.H1MetaPa), $q.H2Cleanups, (Hex $q.H2LastCreateResult), (Hex $q.H2LastSubmitResult))
  Sum ($Tag + ' RESULT ' + $(if ($pass) { $(if ($WorkerMode -eq 'ChanWorker') { 'PASS: two processes ran their own pushbuffers on their own channels in separate GPU VA spaces' } else { 'PASS: two processes copied with CE2 in separate GPU VA spaces and could not reach each other' }) } else { 'FAIL (see the lines above)' }))
}

function Invoke-H2Fault {
  # H2c (0.18.0): one innocent channel keeps copying while a second channel
  # causes an MMU fault and then a third one hangs. Both must be blamed and
  # recovered without stopping the GPU for good.
  Initialize-H1
  $ps = Join-Path $PSHOME 'powershell.exe'
  $self = $MyInvocation.PSCommandPath
  if (-not $self) { $self = Join-Path $Here 'Gpu.ps1' }
  $tmp = Join-Path $env:TEMP 'swgpu-h2c'
  New-Item -ItemType Directory -Force $tmp | Out-Null
  try { Sum ('H2c parent before: ' + ([SwGpuH1]::ParentInfo() -join ' ')) } catch { Sum ('H2c IOCTL failed (switchgpu 0.18.0 or later required): ' + $_.Exception.Message); return }
  $q0 = Get-ItemProperty $Key -ErrorAction SilentlyContinue
  $rec0 = if ($null -ne $q0.H2Recoveries) { [int]$q0.H2Recoveries } else { 0 }
  $mk = { param($n) $e = New-Object System.Threading.EventWaitHandle($false, [System.Threading.EventResetMode]::ManualReset, $n); $e.Reset() | Out-Null; $e }
  $go = & $mk 'Local\SwGpuH3Go'
  $done = & $mk 'Local\SwGpuH3Done'
  $r1 = & $mk 'Local\SwGpuH3Ready1'
  $r2 = & $mk 'Local\SwGpuH3Ready2'
  $start = {
    param($role)
    $out = Join-Path $tmp ('f' + $role + '.txt')
    Remove-Item $out -ErrorAction SilentlyContinue
    Start-Process -FilePath $ps -PassThru -NoNewWindow -RedirectStandardOutput $out `
      -ArgumentList @('-NoProfile', '-ExecutionPolicy', 'Bypass', '-File', ('"' + $self + '"'), '-Mode', 'FaultWorker', '-Seed', $role)
  }
  $p1 = & $start 1
  $p2 = & $start 2
  $both = $r1.WaitOne(90000) -and $r2.WaitOne(90000)
  Sum ('H2c innocent and faulting workers ready: ' + $(if ($both) { 'yes' } else { 'no (timeout)' }))
  $go.Set() | Out-Null
  if (-not $p2.WaitForExit(240000)) { $p2.Kill() }
  $p3 = & $start 3
  if (-not $p3.WaitForExit(240000)) { $p3.Kill() }
  $done.Set() | Out-Null
  if (-not $p1.WaitForExit(240000)) { $p1.Kill() }
  $pass = $both
  foreach ($role in 1, 2, 3) {
    $lines = @(Get-Content (Join-Path $tmp ('f' + $role + '.txt')) -ErrorAction SilentlyContinue)
    if (-not $lines.Count) { Sum ('F{0}: no output' -f $role); $pass = $false }
    foreach ($l in $lines) { Sum $l }
    if (-not ($lines -match 'RESULT PASS')) { $pass = $false }
  }
  Start-Sleep -Milliseconds 500
  $after = [SwGpuH1]::ParentInfo() -join ' '
  Sum ('H2c parent after: ' + $after)
  if ($after -notmatch 'slots in use 0;') { $pass = $false }
  $q = Get-ItemProperty $Key -ErrorAction SilentlyContinue
  $rec = if ($null -ne $q.H2Recoveries) { [int]$q.H2Recoveries } else { 0 }
  # H2Recoveries is the driver's count since it loaded, kept in the registry
  # across reboots: a smaller value than before means the count started
  # again at 0 after a reboot, so this run made all of it.
  if ($rec -lt $rec0) { $rec0 = 0 }
  Sum ('H2c recoveries this run {0} (refused {1}); last: reason {2} (1 fault 2 hang 3 reset 4 G1), culprit chid {3}, MMU fault {4}, fault inst {5}, engine {6}, PBDMA channel {7}, result {8}, {9} us, channels rebuilt {10}' -f `
    ($rec - $rec0), $q.H2RecoverRefused, $q.H2LastReason, $q.H2LastCulprit, (Hex $q.H2LastMmuFault), (Hex $q.H2LastFaultInst), (Hex $q.H2LastEngineStatus), (Hex $q.H2LastPbdmaChannel), (Hex $q.H2LastRecoverResult), $q.H2LastRecoverUs, $q.H2LastRebuilt)
  if (($rec - $rec0) -lt 2) { Sum 'H2c expected at least 2 recoveries'; $pass = $false }
  Sum ('H2c RESULT ' + $(if ($pass) { 'PASS: a faulting and a hanging channel were blamed and recovered while another process kept its data correct' } else { 'FAIL (see the lines above)' }))
}

function Invoke-H3 {
  # H3a (0.19.0): the kernel interface Mesa NVK will use (swgpu-uapi.h).
  Initialize-H1
  $lines = [SwGpuH1]::H3Test($false)
  foreach ($l in $lines) { Sum $l }
  $pass = [bool]($lines -match 'RESULT PASS')
  $ps = Join-Path $PSHOME 'powershell.exe'
  $self = $MyInvocation.PSCommandPath
  if (-not $self) { $self = Join-Path $Here 'Gpu.ps1' }
  $out = Join-Path $env:TEMP 'swgpu-h3-leak.txt'
  Remove-Item $out -ErrorAction SilentlyContinue
  $q0 = Get-ItemProperty $Key -ErrorAction SilentlyContinue
  $c0 = if ($null -ne $q0.H3Cleanups) { [int]$q0.H3Cleanups } else { 0 }
  $p = Start-Process -FilePath $ps -PassThru -NoNewWindow -RedirectStandardOutput $out `
    -ArgumentList @('-NoProfile', '-ExecutionPolicy', 'Bypass', '-File', ('"' + $self + '"'), '-Mode', 'H3Leak')
  if (-not $p.WaitForExit(240000)) { $p.Kill(); $pass = $false }
  foreach ($l in @(Get-Content $out -ErrorAction SilentlyContinue)) { Sum ('leak process: ' + $l) }
  Start-Sleep -Milliseconds 500
  $q = Get-ItemProperty $Key -ErrorAction SilentlyContinue
  $c1 = if ($null -ne $q.H3Cleanups) { [int]$q.H3Cleanups } else { 0 }
  Sum ('H3 driver: cleanups this run {0}; last context create {1}; recoveries {2}, last culprit chid {3}, reason {4}, {5} us' -f ($c1 - $c0), (Hex $q.H3LastCtxCreate), $q.H2Recoveries, $q.H2LastCulprit, $q.H2LastReason, $q.H2LastRecoverUs)
  if (($c1 - $c0) -lt 2) { Sum 'H3 expected the test process and the leaking process to be cleaned up'; $pass = $false }
  Sum ('H3 RESULT ' + $(if ($pass) { 'PASS: two contexts shared one VM, aliases and unbind worked, a fault was recovered and the VM survived' } else { 'FAIL (see the lines above)' }))
}

function Invoke-Vk {
  # H3b: Mesa NVK on switchgpu. vulkaninfo from the kit with the NVK ICD chosen
  # through VK_DRIVER_FILES: nothing is installed or registered on the system.
  $vk = Join-Path $Here 'vulkan'
  $exe = Join-Path $vk 'vulkaninfo.exe'
  if (-not (Test-Path $exe)) { Sum 'Vk: the kit has no vulkan folder (vulkaninfo.exe, vulkan-1.dll, vulkan_nouveau.dll)'; return }
  $out = 'C:\SwitchWOA-Vulkaninfo.txt'
  $env:VK_DRIVER_FILES = Join-Path $vk 'nouveau_icd.json'
  $env:VK_LOADER_DEBUG = 'error,warn,driver'
  $env:NVK_I_WANT_A_BROKEN_VULKAN_DRIVER = '1'   # NVK refuses Tegra by default
  $env:MESA_LOG = 'file'
  $env:MESA_LOG_FILE = 'C:\SwitchWOA-Mesa.txt'
  Remove-Item $out, 'C:\SwitchWOA-Mesa.txt' -ErrorAction SilentlyContinue
  foreach ($args2 in @(@('--summary'), @())) {
    $psi = New-Object System.Diagnostics.ProcessStartInfo
    $psi.FileName = $exe
    $psi.Arguments = ($args2 -join ' ')
    $psi.WorkingDirectory = $vk
    $psi.UseShellExecute = $false
    $psi.RedirectStandardOutput = $true
    $psi.RedirectStandardError = $true
    $p = [System.Diagnostics.Process]::Start($psi)
    $stdout = $p.StandardOutput.ReadToEndAsync()
    $stderr = $p.StandardError.ReadToEndAsync()
    $finished = $p.WaitForExit(120000)
    if (-not $finished) { $p.Kill(); Sum ('Vk: vulkaninfo {0} did not finish in 120 s (stopped)' -f $psi.Arguments) }
    $text = $stdout.Result + "`r`n--- stderr ---`r`n" + $stderr.Result
    Add-Content -Path $out -Value ("===== vulkaninfo " + $psi.Arguments + " (exit " + $(if ($finished) { $p.ExitCode } else { 'killed' }) + ")") -Encoding UTF8
    Add-Content -Path $out -Value $text -Encoding UTF8
    if ($args2.Count -gt 0) {
      foreach ($l in ($text -split "`r?`n")) {
        if ($l -match 'deviceName|driverName|driverInfo|apiVersion|deviceType|conformanceVersion|ERROR|error|NVK|nouveau|loader') { Sum ('  ' + $l.Trim()) }
      }
      $found = $text -match 'GM20B'
      Sum ('Vk RESULT ' + $(if ($found) { 'PASS: vulkaninfo lists the GM20B through Mesa NVK' } else { 'FAIL: GM20B not listed (see ' + $out + ')' }))
    }
  }
  if (Test-Path 'C:\SwitchWOA-Mesa.txt') { Sum 'Vk: Mesa log:'; Get-Content 'C:\SwitchWOA-Mesa.txt' -TotalCount 40 | ForEach-Object { Sum ('  ' + $_) } }
  Sum ('Vk: full output in ' + $out)
}

function Invoke-Tri {
  # H4: first GPU work through Mesa NVK. vkh4.exe runs a compute shader
  # (buf[i] = i*3+7) and draws a red/green/blue triangle into an offscreen
  # image, writes it as PNG and checks pixels. Nothing is installed.
  $vk = Join-Path $Here 'vulkan'
  $exe = Join-Path $vk 'vkh4.exe'
  if (-not (Test-Path $exe)) { Sum 'Tri: the kit has no vulkan\vkh4.exe'; return }
  $png = 'C:\SwitchWOA-Tri.png'
  $log = 'C:\SwitchWOA-Tri.txt'
  $env:VK_DRIVER_FILES = Join-Path $vk 'nouveau_icd.json'
  $env:VK_LOADER_DEBUG = 'error,warn'
  $env:NVK_I_WANT_A_BROKEN_VULKAN_DRIVER = '1'
  $env:MESA_LOG = 'file'
  $env:MESA_LOG_FILE = 'C:\SwitchWOA-Mesa.txt'
  Remove-Item $png, $log, 'C:\SwitchWOA-Mesa.txt' -ErrorAction SilentlyContinue
  $psi = New-Object System.Diagnostics.ProcessStartInfo
  $psi.FileName = $exe
  $psi.Arguments = '"' + $png + '"'
  $psi.WorkingDirectory = $vk
  $psi.UseShellExecute = $false
  $psi.RedirectStandardOutput = $true
  $psi.RedirectStandardError = $true
  $p = [System.Diagnostics.Process]::Start($psi)
  $stdout = $p.StandardOutput.ReadToEndAsync()
  $stderr = $p.StandardError.ReadToEndAsync()
  $finished = $p.WaitForExit(180000)
  if (-not $finished) { $p.Kill(); Sum 'Tri: vkh4.exe did not finish in 180 s (stopped)' }
  $text = $stdout.Result + "`r`n--- stderr ---`r`n" + $stderr.Result
  Set-Content -Path $log -Value $text -Encoding UTF8
  $pass = $false
  foreach ($l in ($stdout.Result -split "`r?`n")) {
    if ($l -ne '') { Sum $l }
    if ($l -match '^H4 RESULT PASS') { $pass = $true }
  }
  foreach ($l in ($stderr.Result -split "`r?`n")) { if ($l -match 'ERROR|error|NVK|fault|assert') { Sum ('  ' + $l.Trim()) } }
  if (-not $finished) { Sum 'H4 RESULT FAIL (timeout)' }
  elseif (-not ($stdout.Result -match 'H4 RESULT')) { Sum ('H4 RESULT FAIL: vkh4.exe exited with 0x{0:X8} before the end' -f $p.ExitCode) }
  if (Test-Path 'C:\SwitchWOA-Mesa.txt') { Sum 'Tri: Mesa log:'; Get-Content 'C:\SwitchWOA-Mesa.txt' -TotalCount 40 | ForEach-Object { Sum ('  ' + $_) } }
  Sum ('Tri: output in ' + $log + $(if (Test-Path $png) { ', image ' + $png } else { '' }))
  if (Test-Path $png) { try { Start-Process -FilePath $png } catch { } }
}

function Invoke-Cube([bool]$Dump = $false, [bool]$Present = $false) {
  # H5: vkcube in a window through Mesa NVK. The Windows WSI path without
  # D3D12 copies each frame with the CPU (StretchBlt). vkcube stops by itself
  # after $frames frames; the frame rate comes from the wall time.
  $vk = Join-Path $Here 'vulkan'
  $exe = Join-Path $vk 'vkcube.exe'
  if (-not (Test-Path $exe)) { Sum 'Cube: the kit has no vulkan\vkcube.exe'; return }
  $frames = 300
  $sizes = @(@(500, 500), @(960, 540))
  if ($Dump) {
    # Every pushbuffer decoded to stderr, each submit waited for: the faulting one is the last dump.
    $frames = 3; $sizes = @(,@(500, 500))
    $env:NVK_DEBUG = 'push_dump,push_sync'
  } else { Remove-Item Env:NVK_DEBUG -ErrorAction SilentlyContinue }
  # W1: SWGPU_PRESENT makes the Mesa WSI print the time of each step of the
  # CPU present (fence wait, copy out of the GPU mapping, StretchBlt) and can
  # skip steps, to see which one limits the frame rate.
  $pmodes = @('')
  if ($Present) {
    $frames = 400; $sizes = @(,@(960, 540))
    # Since driver 0.21.1 the readback buffer is cacheable by default;
    # 'wc|...' sets SWGPU_CACHED=0 (write-combined, the old path) to compare.
    $pmodes = @('wc|stats', 'stats', 'stats,noblt', 'stats,nowait')
  }
  $env:VK_DRIVER_FILES = Join-Path $vk 'nouveau_icd.json'
  $env:VK_LOADER_DEBUG = 'error'
  $env:NVK_I_WANT_A_BROKEN_VULKAN_DRIVER = '1'
  $env:MESA_LOG = 'file'
  $env:MESA_LOG_FILE = 'C:\SwitchWOA-Mesa.txt'
  $env:RUST_BACKTRACE = '1'
  Remove-Item 'C:\SwitchWOA-Mesa.txt', 'C:\SwitchWOA-Cube.txt' -ErrorAction SilentlyContinue
  if ($Present) {
    # W1: check that HOST_CACHED memory is kept in step with the GPU (driver
    # cache maintenance, vkh5 19) before the frame rate runs use it.
    foreach ($c in @('1', '0')) {
      $env:SWGPU_CACHED = $c
      $out = & (Join-Path $vk 'vkh5.exe') 19 2>&1
      Remove-Item Env:SWGPU_CACHED -ErrorAction SilentlyContinue
      Sum ('  cached test with SWGPU_CACHED=' + $c + $(if ($c -eq '0') { ' (write-combined, for comparison)' } else { '' }))
      $h5 = @($out | Where-Object { "$_" -like 'H5*' })
      if ($h5.Count -gt 10) { $h5 = $h5[0..4] + @('...') + $h5[($h5.Count - 4)..($h5.Count - 1)] }
      $h5 | ForEach-Object { Sum ('    ' + $_) }
    }
  }
  foreach ($pm in $pmodes) {
  Remove-Item Env:SWGPU_CACHED -ErrorAction SilentlyContinue
  if ($pm -like 'wc|*') { $env:SWGPU_CACHED = '0'; $pm = $pm.Substring(3) }
  if ($pm -ne '') { $env:SWGPU_PRESENT = $pm; Sum ('----- SWGPU_PRESENT=' + $pm + $(if ($env:SWGPU_CACHED) { ' SWGPU_CACHED=0 (write-combined)' } else { ' (cached)' })) } else { Remove-Item Env:SWGPU_PRESENT -ErrorAction SilentlyContinue }
  foreach ($size in $sizes) {
    $trace = 'C:\SwitchWOA-Trace-{0}.txt' -f $size[0]
    Remove-Item $trace -ErrorAction SilentlyContinue
    $env:SWGPU_TRACE = $trace
    $psi = New-Object System.Diagnostics.ProcessStartInfo
    $psi.FileName = $exe
    $psi.Arguments = ('--c {0} --width {1} --height {2}' -f $frames, $size[0], $size[1])
    $psi.WorkingDirectory = $vk
    $psi.UseShellExecute = $false
    $psi.RedirectStandardOutput = $true
    $psi.RedirectStandardError = $true
    $sw = [System.Diagnostics.Stopwatch]::StartNew()
    $p = [System.Diagnostics.Process]::Start($psi)
    $so = $p.StandardOutput.ReadToEndAsync()
    $se = $p.StandardError.ReadToEndAsync()
    # Stop early when the driver trace stops growing for 20 s (stuck).
    $finished = $false; $lastLen = -1; $still = 0; $stuck = $false
    while ($sw.Elapsed.TotalSeconds -lt 300) {
      if ($p.WaitForExit(2000)) { $finished = $true; break }
      $len = 0; try { $len = (Get-Item $trace -ErrorAction Stop).Length } catch { }
      if ($len -eq $lastLen) { $still += 2 } else { $still = 0; $lastLen = $len }
      if ($still -ge 20) { $stuck = $true; break }
    }
    $sw.Stop()
    if (-not $finished) {
      if ($stuck) { Sum ('Cube {0}x{1}: no GPU activity for 20 s after {2:N1} s (stuck)' -f $size[0], $size[1], $sw.Elapsed.TotalSeconds) }
      $p.Kill(); [void]$p.WaitForExit(5000)
    }
    $text = $so.Result + "`r`n--- stderr ---`r`n" + $se.Result
    Add-Content -Path 'C:\SwitchWOA-Cube.txt' -Value ('===== vkcube ' + $psi.Arguments + ' SWGPU_PRESENT=' + $pm) -Encoding UTF8
    ($se.Result -split "`r?`n") | Where-Object { $_ -like 'wsi-stats:*' } | ForEach-Object { Sum ('  ' + $_) }
    Add-Content -Path 'C:\SwitchWOA-Cube.txt' -Value $text -Encoding UTF8
    $tail = @(($so.Result + "`n" + $se.Result) -split "`r?`n" | Where-Object { $_ -ne '' })
    if ($tail.Count -gt 25) { $tail = $tail[($tail.Count - 25)..($tail.Count - 1)] }
    $sec = $sw.Elapsed.TotalSeconds
    if (-not $finished) {
      $tail | ForEach-Object { Sum ('  ' + $_) }
      Sum ('Cube {0}x{1}: did not finish {2} frames in 300 s (stopped)' -f $size[0], $size[1], $frames)
      Sum 'H5 RESULT FAIL (timeout)'
      break
    }
    if ($p.ExitCode -ne 0) {
      Sum ('Cube {0}x{1}: vkcube exited with 0x{2:X8} after {3:N1} s' -f $size[0], $size[1], $p.ExitCode, $sec)
      Sum 'Cube: last output lines of vkcube:'
      $tail | ForEach-Object { Sum ('  ' + $_) }
      Sum 'H5 RESULT FAIL'
      break
    }
    Sum ('Cube {0}x{1}: {2} frames in {3:N1} s = {4:N1} fps (including start-up)' -f $size[0], $size[1], $frames, $sec, ($frames / $sec))
    if ($size[0] -eq 960 -and -not $Present) { Sum 'H5 RESULT PASS (check that the cube turned smoothly and looked right)' }
  }
  }
  Remove-Item Env:SWGPU_PRESENT, Env:SWGPU_CACHED -ErrorAction SilentlyContinue
  if ($Present) { Sum 'W1 PRESENT RESULT DONE (compare the fps and the step times above)' }
  if (Test-Path 'C:\SwitchWOA-Mesa.txt') { Sum 'Cube: Mesa log:'; Get-Content 'C:\SwitchWOA-Mesa.txt' -TotalCount 40 | ForEach-Object { Sum ('  ' + $_) } }
  Sum 'Cube: full vkcube output in C:\SwitchWOA-Cube.txt, driver trace in C:\SwitchWOA-Trace-*.txt'
  # Driver recovery state (fault address, GR/PBDMA status) from the trace values.
  $q = Get-ItemProperty $Key -ErrorAction SilentlyContinue
  if ($q) {
    $lines = @()
    foreach ($n in ($q.PSObject.Properties | Where-Object { $_.Name -like 'H2Recover*' -or $_.Name -like 'H2Last*' -or $_.Name -like 'H3Last*' } | Sort-Object Name)) {
      $lines += ('{0} = {1}' -f $n.Name, (Hex $n.Value))
    }
    $dv = 'unknown'
    try { $dv = (Get-CimInstance Win32_PnPSignedDriver -ErrorAction Stop | Where-Object { $_.DeviceID -like 'ACPI\SWOA0F01*' } | Select-Object -First 1).DriverVersion } catch { }
    $lines = @('switchgpu driver version ' + $dv) + $lines
    Sum ('Cube: switchgpu driver version ' + $dv)
    Set-Content -Path 'C:\SwitchWOA-CubeDriver.txt' -Value $lines -Encoding ascii
    Sum ('Cube: driver recoveries {0}, last reason {1}, culprit chid {2}, MMU fault {3} at {4}:{5} info {6}' -f $q.H2Recoveries, $q.H2LastReason, $q.H2LastCulprit, (Hex $q.H2LastMmuFault), (Hex $q.H2LastFaultHi), (Hex $q.H2LastFaultLo), (Hex $q.H2LastFaultInfo))
  }
  Send-Logs @($Log, 'C:\SwitchWOA-Cube.txt', 'C:\SwitchWOA-Mesa.txt', 'C:\SwitchWOA-Trace-500.txt', 'C:\SwitchWOA-Trace-960.txt', 'C:\SwitchWOA-CubeDriver.txt')
}

function Send-Logs([string[]]$Files) {
  # Copy logs to <share>\logs on the PC (the share GetKit used), if reachable.
  $saved = Join-Path $Here 'share.txt'
  if (-not (Test-Path $saved)) { return }
  $share = (Get-Content $saved -TotalCount 1).Trim()
  try {
    $dst = Join-Path $share 'logs'
    if (-not (Test-Path $dst)) { New-Item -ItemType Directory -Force $dst | Out-Null }
    $n = 0
    foreach ($f in $Files) { if (Test-Path $f) { Copy-Item $f $dst -Force; $n++ } }
    Set-Content -Path (Join-Path $dst 'LAST.txt') -Value ('Gpu ' + $Mode + ' ' + (Get-Date -Format 'yyyy-MM-dd HH:mm:ss')) -Encoding ascii
    Sum ('logs: {0} file(s) copied to {1}' -f $n, $dst)
  } catch { Sum ('logs: could not copy to the PC share: ' + $_.Exception.Message) }
}

$VkIcdDir = Join-Path $env:ProgramFiles 'SwitchWOA\Vulkan'
$VkIcdKey = 'HKLM:\SOFTWARE\Khronos\Vulkan\Drivers'

function Invoke-VkInstall {
  # W0: register Mesa NVK as the system Vulkan driver (ICD) so apps use the
  # GM20B without the kit. Files go to Program Files; the Khronos loader is
  # put into System32 only when Windows has none (a marker file records that).
  $src = Join-Path $Here 'vulkan'
  foreach ($f in @('vulkan_nouveau.dll', 'nouveau_icd.json', 'NOTICE-vulkan.txt')) {
    if (-not (Test-Path (Join-Path $src $f))) { Sum ('VkInstall: the kit has no vulkan\' + $f); return }
  }
  New-Item -ItemType Directory -Force $VkIcdDir | Out-Null
  foreach ($f in @('vulkan_nouveau.dll', 'nouveau_icd.json', 'NOTICE-vulkan.txt')) {
    try { Copy-Item (Join-Path $src $f) $VkIcdDir -Force -ErrorAction Stop }
    catch { Sum ('VkInstall: could not copy ' + $f + ' (close Vulkan apps and try again): ' + $_.Exception.Message); return }
  }
  $json = Join-Path $VkIcdDir 'nouveau_icd.json'
  if (-not (Test-Path $VkIcdKey)) { New-Item -Path $VkIcdKey -Force | Out-Null }
  New-ItemProperty -Path $VkIcdKey -Name $json -Value 0 -PropertyType DWord -Force | Out-Null
  Sum ('VkInstall: ICD registered: ' + $json)
  $sysLoader = Join-Path $env:windir 'System32\vulkan-1.dll'
  $marker = Join-Path $VkIcdDir 'installed-system-loader.txt'
  if (-not (Test-Path $sysLoader)) {
    Copy-Item (Join-Path $src 'system\vulkan-1.dll') $sysLoader
    Set-Content -Path $marker -Value 'SwitchWOA put vulkan-1.dll into System32; VkRemove deletes it.' -Encoding ascii
    Sum ('VkInstall: Windows had no Vulkan loader; installed the Khronos loader to ' + $sysLoader)
  } elseif (Test-Path $marker) {
    try { Copy-Item (Join-Path $src 'system\vulkan-1.dll') $sysLoader -Force -ErrorAction Stop; Sum 'VkInstall: updated the Khronos loader in System32 (installed by SwitchWOA)' }
    catch { Sum 'VkInstall: the System32 loader is in use; kept the old one' }
  } else {
    Sum ('VkInstall: Windows already has ' + $sysLoader + ' (kept)')
  }
  Sum 'VkInstall: done. VkRemove.cmd undoes it.'
  Send-Logs @($Log)
}

function Invoke-VkRemove {
  if (Test-Path $VkIcdKey) {
    $json = Join-Path $VkIcdDir 'nouveau_icd.json'
    Remove-ItemProperty -Path $VkIcdKey -Name $json -ErrorAction SilentlyContinue
  }
  $marker = Join-Path $VkIcdDir 'installed-system-loader.txt'
  if (Test-Path $marker) {
    try { Remove-Item (Join-Path $env:windir 'System32\vulkan-1.dll') -Force -ErrorAction Stop; Sum 'VkRemove: removed the Khronos loader from System32' }
    catch { Sum 'VkRemove: the System32 loader is in use; remove it after a restart' }
  }
  try { Remove-Item $VkIcdDir -Recurse -Force -ErrorAction Stop } catch { Sum ('VkRemove: could not remove ' + $VkIcdDir + ' (in use?)') }
  Sum 'VkRemove: done.'
}

function Invoke-VkMulti {
  # W0 test: without the kit's VK_DRIVER_FILES, vulkaninfo must find NVK through
  # the registry, and vkcube (Vulkan) and d3dh6w (D3D11 via DXVK) must run at the
  # same time on separate GPU contexts.
  $vk = Join-Path $Here 'vulkan'
  Remove-Item Env:VK_DRIVER_FILES, Env:VK_ICD_FILENAMES, Env:NVK_I_WANT_A_BROKEN_VULKAN_DRIVER, Env:NVK_DEBUG -ErrorAction SilentlyContinue
  $env:VK_LOADER_DEBUG = 'error'
  $q = Get-ItemProperty $VkIcdKey -ErrorAction SilentlyContinue
  $reg = $q -and ($q.PSObject.Properties.Name -contains (Join-Path $VkIcdDir 'nouveau_icd.json'))
  Sum ('VkMulti: ICD registered: ' + $reg)
  if (-not $reg) { Sum 'VkMulti: run VkInstall.cmd first'; Sum 'W0 RESULT FAIL'; return }
  $psi = New-Object System.Diagnostics.ProcessStartInfo
  $psi.FileName = Join-Path $vk 'vulkaninfo.exe'
  $psi.Arguments = ''   # the full report (Vk.cmd uses it too); --summary printed nothing here
  $psi.WorkingDirectory = $vk
  $psi.UseShellExecute = $false
  $psi.RedirectStandardOutput = $true
  $psi.RedirectStandardError = $true
  $p = [System.Diagnostics.Process]::Start($psi)
  $so = $p.StandardOutput.ReadToEndAsync(); $se = $p.StandardError.ReadToEndAsync()
  if (-not $p.WaitForExit(60000)) { $p.Kill() }
  $info = $so.Result + $se.Result
  Set-Content -Path 'C:\SwitchWOA-Vulkaninfo-System.txt' -Value $info -Encoding UTF8
  $found = $info -match 'GM20B'
  Sum ('VkMulti: vulkaninfo exit 0x{0:X8}, {1} characters of output' -f $p.ExitCode, $info.Length)
  ($info -split "`r?`n") | Where-Object { $_ -match 'deviceName|driverName|ERROR' } | ForEach-Object { Sum ('  vulkaninfo: ' + $_.Trim()) }
  Sum ('VkMulti: vulkaninfo without the kit lists the GM20B: ' + $found)
  $before = (Get-ItemProperty $Key -ErrorAction SilentlyContinue).H2Recoveries
  $procs = @()
  foreach ($a in @(@('vkcube.exe', '--c 900 --width 500 --height 400'), @('d3dh6w.exe', ''))) {
    $psi = New-Object System.Diagnostics.ProcessStartInfo
    $psi.FileName = Join-Path $vk $a[0]
    $psi.Arguments = $a[1]
    $psi.WorkingDirectory = $vk
    $psi.UseShellExecute = $false
    $psi.RedirectStandardOutput = $true
    $psi.RedirectStandardError = $true
    $p = [System.Diagnostics.Process]::Start($psi)
    $procs += ,@($a[0], $p, $p.StandardOutput.ReadToEndAsync(), $p.StandardError.ReadToEndAsync())
  }
  $sw = [System.Diagnostics.Stopwatch]::StartNew()
  $ok = $true
  foreach ($e in $procs) {
    $left = [Math]::Max(1000, 240000 - [int]$sw.ElapsedMilliseconds)
    if (-not $e[1].WaitForExit($left)) { $e[1].Kill(); Sum ('VkMulti: ' + $e[0] + ' did not finish (stopped)'); $ok = $false; continue }
    $out = ($e[2].Result + $e[3].Result) -split "`r?`n" | Where-Object { $_ -match 'H6W|fps|RESULT|ERROR|error' }
    $out | ForEach-Object { Sum ('  ' + $e[0] + ': ' + $_) }
    Sum ('VkMulti: {0} exit 0x{1:X8} after {2:N1} s' -f $e[0], $e[1].ExitCode, $sw.Elapsed.TotalSeconds)
    if ($e[1].ExitCode -ne 0) { $ok = $false }
  }
  $after = (Get-ItemProperty $Key -ErrorAction SilentlyContinue).H2Recoveries
  if ($after -ne $before) { Sum ('VkMulti: GPU recoveries during the test: {0} -> {1}' -f $before, $after); $ok = $false }
  Sum ('W0 RESULT ' + $(if ($ok -and $found) { 'PASS (both apps ran at the same time through the registered ICD)' } else { 'FAIL' }))
  Send-Logs @($Log, 'C:\SwitchWOA-Vulkaninfo-System.txt')
}

function Invoke-GL {
  # A: OpenGL -> Mesa WGL + Zink (kit vulkan\gl) -> Vulkan -> Mesa NVK.
  # Runs twice: normally, then with every GPU command decoded and each
  # submission waited for (NVK_DEBUG=push_dump,push_sync) plus the shaders
  # (NAK_DEBUG=print), to see where a hang starts.
  $gl = Join-Path $Here 'vulkan\gl'
  $exe = Join-Path $gl 'glza.exe'
  if (-not (Test-Path $exe)) { Sum 'GL: the kit has no vulkan\gl\glza.exe'; return }
  $log = 'C:\SwitchWOA-GL.txt'
  Remove-Item $log, 'C:\SwitchWOA-Trace-GL.txt' -ErrorAction SilentlyContinue
  $env:VK_DRIVER_FILES = Join-Path $Here 'vulkan\nouveau_icd.json'
  $env:VK_LOADER_DEBUG = 'error'
  $env:GALLIUM_DRIVER = 'zink'
  $env:SWGPU_TRACE = 'C:\SwitchWOA-Trace-GL.txt'
  Remove-Item Env:NVK_DEBUG, Env:NAK_DEBUG, Env:MESA_DEBUG -ErrorAction SilentlyContinue
  foreach ($zmode in @('normal', 'dump')) {
    Remove-Item Env:ZINK_DESCRIPTORS, Env:NVK_DEBUG, Env:NAK_DEBUG -ErrorAction SilentlyContinue
    if ($zmode -eq 'dump') { $env:NVK_DEBUG = 'push_dump,push_sync'; $env:NAK_DEBUG = 'print' }
    Sum ('GL: --- ' + $zmode + ' ---')
    $psi = New-Object System.Diagnostics.ProcessStartInfo
    $psi.FileName = $exe
    $psi.WorkingDirectory = $gl
    $psi.UseShellExecute = $false
    $psi.RedirectStandardOutput = $true
    $psi.RedirectStandardError = $true
    $before = (Get-ItemProperty $Key -ErrorAction SilentlyContinue).H2Recoveries
    $p = [System.Diagnostics.Process]::Start($psi)
    $so = $p.StandardOutput.ReadToEndAsync()
    $se = $p.StandardError.ReadToEndAsync()
    $finished = $p.WaitForExit(60000)
    if (-not $finished) { $p.Kill(); [void]$p.WaitForExit(5000) }
    Add-Content -Path $log -Value ("===== $zmode`r`n" + $so.Result + "`r`n--- stderr ---`r`n" + $se.Result) -Encoding UTF8
    foreach ($l in ($so.Result -split "`r?`n")) { if ($l -ne '') { Sum $l } }
    foreach ($l in ($se.Result -split "`r?`n")) { if ($l -match 'ZINK|zink|MESA|error|ERROR') { Sum ('  ' + $l.Trim()) } }
    if (-not $finished) { Sum 'GLZ RESULT FAIL (timeout)' }
    elseif (-not ($so.Result -match 'GLZ RESULT')) { Sum ('GLZ RESULT FAIL: glza.exe exited with 0x{0:X8}' -f $p.ExitCode) }
    $q = Get-ItemProperty $Key -ErrorAction SilentlyContinue
    if ($q.H2Recoveries -ne $before) {
      $fault = ('GL: GPU FAULT: MMU {0} addr {1}:{2} info {3}; GR exc {4} trap {5}; GPC exc {6}' -f (Hex $q.H2LastMmuFault), (Hex $q.H2LastFaultHi), (Hex $q.H2LastFaultLo), (Hex $q.H2LastFaultInfo), (Hex $q.H2LastGrException), (Hex $q.H2LastGrTrapAddr), (Hex $q.H2LastGpcException))
      Sum $fault
      Add-Content -Path $log -Value $fault -Encoding UTF8
      # all recovery values (engine/PBDMA status, culprit) for the hang
      foreach ($n in ($q.PSObject.Properties | Where-Object { $_.Name -like 'H2Last*' } | Sort-Object Name)) {
        Add-Content -Path $log -Value ('{0} = {1}' -f $n.Name, (Hex $n.Value)) -Encoding UTF8
      }
      Start-Sleep -Seconds 13
    }
  }
  Remove-Item Env:ZINK_DESCRIPTORS, Env:NVK_DEBUG, Env:NAK_DEBUG -ErrorAction SilentlyContinue
  Send-Logs @($log, 'C:\SwitchWOA-Trace-GL.txt')
}

function Invoke-D3D {
  # H6: Direct3D 11 -> DXVK (ARM64 build in vulkan\) -> Vulkan -> Mesa NVK.
  # d3dh6.exe draws offscreen, checks pixels and writes C:\SwitchWOA-D3D.png.
  $vk = Join-Path $Here 'vulkan'
  $exe = Join-Path $vk 'd3dh6.exe'
  if (-not (Test-Path $exe)) { Sum 'D3D: the kit has no vulkan\d3dh6.exe'; return }
  $log = 'C:\SwitchWOA-D3D.txt'
  $dxvkLogDir = 'C:\SwitchWOA-DXVK'
  Remove-Item $log, 'C:\SwitchWOA-D3D.png', 'C:\SwitchWOA-Trace-D3D.txt' -ErrorAction SilentlyContinue
  if (Test-Path $dxvkLogDir) { Remove-Item (Join-Path $dxvkLogDir '*') -ErrorAction SilentlyContinue } else { New-Item -ItemType Directory -Force $dxvkLogDir | Out-Null }
  $env:VK_DRIVER_FILES = Join-Path $vk 'nouveau_icd.json'
  $env:VK_LOADER_DEBUG = 'error'
  $env:NVK_I_WANT_A_BROKEN_VULKAN_DRIVER = '1'
  $env:SWGPU_TRACE = 'C:\SwitchWOA-Trace-D3D.txt'
  $env:DXVK_LOG_LEVEL = 'info'
  $env:DXVK_LOG_PATH = $dxvkLogDir
  Remove-Item Env:NVK_DEBUG, Env:NAK_DEBUG -ErrorAction SilentlyContinue
  $psi = New-Object System.Diagnostics.ProcessStartInfo
  $psi.FileName = $exe
  $psi.WorkingDirectory = $vk
  $psi.UseShellExecute = $false
  $psi.RedirectStandardOutput = $true
  $psi.RedirectStandardError = $true
  $p = [System.Diagnostics.Process]::Start($psi)
  $so = $p.StandardOutput.ReadToEndAsync()
  $se = $p.StandardError.ReadToEndAsync()
  $finished = $p.WaitForExit(120000)
  if (-not $finished) { $p.Kill(); [void]$p.WaitForExit(5000) }
  Set-Content -Path $log -Value ($so.Result + "`r`n--- stderr ---`r`n" + $se.Result) -Encoding UTF8
  foreach ($l in ($so.Result -split "`r?`n")) { if ($l -ne '') { Sum $l } }
  if (-not $finished) { Sum 'H6 RESULT FAIL (timeout)' }
  elseif (-not ($so.Result -match 'H6 RESULT')) { Sum ('H6 RESULT FAIL: d3dh6.exe exited with 0x{0:X8}' -f $p.ExitCode) }
  # H6 window: d3dh6w.exe turns a triangle in an 800x480 window (DXGI swap
  # chain -> Vulkan swapchain -> CPU present) for 600 frames.
  $exeW = Join-Path $vk 'd3dh6w.exe'
  if (Test-Path $exeW) {
    $psi.FileName = $exeW
    $p = [System.Diagnostics.Process]::Start($psi)
    $so = $p.StandardOutput.ReadToEndAsync()
    $se = $p.StandardError.ReadToEndAsync()
    $finished = $p.WaitForExit(180000)
    if (-not $finished) { $p.Kill(); [void]$p.WaitForExit(5000) }
    Add-Content -Path $log -Value ("===== d3dh6w`r`n" + $so.Result + "`r`n--- stderr ---`r`n" + $se.Result) -Encoding UTF8
    foreach ($l in ($so.Result -split "`r?`n")) { if ($l -ne '') { Sum $l } }
    if (-not $finished) { Sum 'H6W RESULT FAIL (timeout)' }
    elseif (-not ($so.Result -match 'H6W RESULT')) { Sum ('H6W RESULT FAIL: d3dh6w.exe exited with 0x{0:X8}' -f $p.ExitCode) }
  }
  $dxlogs = @(Get-ChildItem $dxvkLogDir -Filter *.log -ErrorAction SilentlyContinue)
  foreach ($f in $dxlogs) {
    Sum ('D3D: ' + $f.Name + ' (last lines):')
    Get-Content $f.FullName -Tail 12 | ForEach-Object { Sum ('  ' + $_) }
  }
  $q = Get-ItemProperty $Key -ErrorAction SilentlyContinue
  if ($q) { Sum ('D3D: driver recoveries {0}, last MMU fault {1} info {2}' -f $q.H2Recoveries, (Hex $q.H2LastMmuFault), (Hex $q.H2LastFaultInfo)) }
  if (Test-Path 'C:\SwitchWOA-D3D.png') { try { Start-Process -FilePath 'C:\SwitchWOA-D3D.png' } catch { } }
  Send-Logs (@($log, 'C:\SwitchWOA-D3D.png', 'C:\SwitchWOA-Trace-D3D.txt') + @($dxlogs | ForEach-Object { $_.FullName }))
}

function Invoke-SoakRun([string]$Name, [string]$Exe, [string]$ArgLine, [string]$Dir, [int]$TimeoutSec, [string]$Pass) {
  $psi = New-Object System.Diagnostics.ProcessStartInfo
  $psi.FileName = $Exe
  $psi.Arguments = $ArgLine
  $psi.WorkingDirectory = $Dir
  $psi.UseShellExecute = $false
  $psi.RedirectStandardOutput = $true
  $psi.RedirectStandardError = $true
  $before = (Get-ItemProperty $Key -ErrorAction SilentlyContinue).H2Recoveries
  $sw = [System.Diagnostics.Stopwatch]::StartNew()
  $p = [System.Diagnostics.Process]::Start($psi)
  $so = $p.StandardOutput.ReadToEndAsync()
  $se = $p.StandardError.ReadToEndAsync()
  $finished = $p.WaitForExit($TimeoutSec * 1000)
  if (-not $finished) { $p.Kill(); [void]$p.WaitForExit(5000) }
  $sw.Stop()
  $out = $so.Result + "`n" + $se.Result
  $after = (Get-ItemProperty $Key -ErrorAction SilentlyContinue).H2Recoveries
  $ok = $finished -and $p.ExitCode -eq 0 -and ($Pass -eq '' -or $out -match $Pass) -and $after -eq $before
  $why = ''
  if (-not $finished) { $why = ' TIMEOUT' }
  elseif ($p.ExitCode -ne 0) { $why = (' exit 0x{0:X8}' -f $p.ExitCode) }
  elseif ($Pass -ne '' -and -not ($out -match $Pass)) { $why = ' no PASS line' }
  if ($after -ne $before) { $why += (' GPU recovery {0} -> {1}, MMU fault {2}' -f $before, $after, (Hex (Get-ItemProperty $Key).H2LastMmuFault)) }
  if (-not $ok) {
    Add-Content -Path 'C:\SwitchWOA-Soak.txt' -Value ("===== FAIL $Name $ArgLine`r`n" + $out) -Encoding UTF8
  }
  return [pscustomobject]@{ Ok = $ok; Sec = $sw.Elapsed.TotalSeconds; Why = $why }
}

function Invoke-Soak([int]$Minutes) {
  # W2: run vkcube, the D3D11 window, OpenGL (Zink) and the cached-memory
  # test in turn until $Minutes have passed. Every run must exit cleanly,
  # print its PASS line and cause no GPU recovery. Free memory and the
  # driver's pool use are logged each round to see leaks.
  $vk = Join-Path $Here 'vulkan'
  $gl = Join-Path $vk 'gl'
  Remove-Item 'C:\SwitchWOA-Soak.txt', 'C:\SwitchWOA-Mesa.txt' -ErrorAction SilentlyContinue
  $env:VK_DRIVER_FILES = Join-Path $vk 'nouveau_icd.json'
  $env:VK_LOADER_DEBUG = 'error'
  $env:NVK_I_WANT_A_BROKEN_VULKAN_DRIVER = '1'
  $env:MESA_LOG = 'file'
  $env:MESA_LOG_FILE = 'C:\SwitchWOA-Mesa.txt'
  Remove-Item Env:SWGPU_TRACE, Env:SWGPU_PRESENT, Env:SWGPU_CACHED, Env:NVK_DEBUG, Env:NAK_DEBUG, Env:GALLIUM_DRIVER, Env:DXVK_LOG_PATH -ErrorAction SilentlyContinue
  $env:DXVK_LOG_LEVEL = 'none'
  $tests = @(
    @('vkcube', (Join-Path $vk 'vkcube.exe'), '--c 3000 --width 960 --height 540', $vk, 180, ''),
    @('d3d11 window', (Join-Path $vk 'd3dh6w.exe'), '', $vk, 180, 'H6W RESULT PASS'),
    @('d3d11 offscreen', (Join-Path $vk 'd3dh6.exe'), '', $vk, 120, 'H6 RESULT PASS'),
    @('opengl zink', (Join-Path $gl 'glza.exe'), '', $gl, 60, 'GLZ RESULT PASS'),
    @('cached memory', (Join-Path $vk 'vkh5.exe'), '19', $vk, 120, 'H5 RESULT PASS'))
  foreach ($t in $tests) { if (-not (Test-Path $t[1])) { Sum ('Soak: the kit has no ' + $t[1]); return } }
  $dv = 'unknown'
  try { $dv = (Get-CimInstance Win32_PnPSignedDriver -ErrorAction Stop | Where-Object { $_.DeviceID -like 'ACPI\SWOA0F01*' } | Select-Object -First 1).DriverVersion } catch { }
  Sum ('Soak: switchgpu ' + $dv + ', ' + $Minutes + ' minutes, start ' + (Get-Date -Format 'HH:mm:ss'))
  $stat = @{}
  foreach ($t in $tests) { $stat[$t[0]] = @(0, 0) }
  $total = [System.Diagnostics.Stopwatch]::StartNew()
  $round = 0; $fails = 0
  while ($total.Elapsed.TotalMinutes -lt $Minutes) {
    $round++
    $line = ('round {0,3} {1,5:N1} min:' -f $round, $total.Elapsed.TotalMinutes)
    foreach ($t in $tests) {
      $r = Invoke-SoakRun $t[0] $t[1] $t[2] $t[3] $t[4] $t[5]
      $s = $stat[$t[0]]
      if ($r.Ok) { $s[0]++ } else { $s[1]++; $fails++; Sum ('  FAIL ' + $t[0] + $r.Why) }
      $line += (' {0} {1:N0}s{2}' -f $t[0].Split(' ')[0], $r.Sec, $(if ($r.Ok) { '' } else { '!' }))
      if ($total.Elapsed.TotalMinutes -ge $Minutes) { break }
    }
    $os = Get-CimInstance Win32_OperatingSystem -ErrorAction SilentlyContinue
    $np = 0; try { $np = [math]::Round((Get-Counter '\Memory\Pool Nonpaged Bytes' -ErrorAction Stop).CounterSamples[0].CookedValue / 1MB, 1) } catch { }
    $temp = ''
    try { $z = Get-CimInstance -Namespace root/wmi -ClassName MSAcpi_ThermalZoneTemperature -ErrorAction Stop | Select-Object -First 1; $temp = (' {0:N0}C' -f ($z.CurrentTemperature / 10 - 273.15)) } catch { }
    $line += (' | free {0:N0} MB, nonpaged {1} MB{2}' -f ($os.FreePhysicalMemory / 1KB), $np, $temp)
    Sum $line
    if ($fails -ge 5) { Sum 'Soak: 5 failures, stopping early'; break }
  }
  Sum ('Soak: ' + $round + ' rounds in ' + ('{0:N1}' -f $total.Elapsed.TotalMinutes) + ' min')
  foreach ($t in $tests) { Sum ('  {0}: {1} pass, {2} fail' -f $t[0], $stat[$t[0]][0], $stat[$t[0]][1]) }
  $q = Get-ItemProperty $Key -ErrorAction SilentlyContinue
  Sum ('Soak: driver recoveries {0}' -f $q.H2Recoveries)
  if ($fails -eq 0) { Sum 'W2 SOAK RESULT PASS' } else { Sum ('W2 SOAK RESULT FAIL (' + $fails + ' failed runs, output in C:\SwitchWOA-Soak.txt)') }
  Send-Logs @($Log, 'C:\SwitchWOA-Soak.txt', 'C:\SwitchWOA-Mesa.txt')
}

function Invoke-GLLoop {
  # W2: glza.exe sometimes reads back the clear colour without the triangle.
  # Run it 15 times in each setting: default (only the WSI readback buffer
  # is cached), SWGPU_CACHED=all (every HOST_CACHED allocation cached, the
  # first W1 build) and SWGPU_CACHED=0 (write-combined everywhere).
  $gl = Join-Path $Here 'vulkan\gl'
  $exe = Join-Path $gl 'glza.exe'
  if (-not (Test-Path $exe)) { Sum 'GLLoop: the kit has no vulkan\gl\glza.exe'; return }
  Remove-Item 'C:\SwitchWOA-Soak.txt' -ErrorAction SilentlyContinue
  $env:VK_DRIVER_FILES = Join-Path $Here 'vulkan\nouveau_icd.json'
  $env:VK_LOADER_DEBUG = 'error'
  $env:NVK_I_WANT_A_BROKEN_VULKAN_DRIVER = '1'
  Remove-Item Env:SWGPU_TRACE, Env:SWGPU_PRESENT, Env:NVK_DEBUG, Env:NAK_DEBUG, Env:GALLIUM_DRIVER -ErrorAction SilentlyContinue
  foreach ($set in @('default', 'all', 'wc')) {
    Remove-Item Env:SWGPU_CACHED, Env:NVK_DEBUG -ErrorAction SilentlyContinue
    if ($set -eq 'wc') { $env:SWGPU_CACHED = '0' }
    if ($set -eq 'all') { $env:SWGPU_CACHED = 'all' }
    $pass = 0; $fail = 0; $other = 0
    for ($i = 0; $i -lt 15; $i++) {
      $r = Invoke-SoakRun ('opengl ' + $set) $exe '' $gl 60 'GLZ RESULT PASS'
      if ($r.Ok) { $pass++ } else { $fail++; if ($r.Why -notlike '*no PASS*' -and $r.Why -notlike '*exit 0x00000001*') { $other++; Sum ('  ' + $set + ':' + $r.Why) } }
    }
    Sum ('GLLoop {0,-12}: {1} pass, {2} fail ({3} not just a wrong picture)' -f $set, $pass, $fail, $other)
  }
  Remove-Item Env:SWGPU_CACHED, Env:NVK_DEBUG -ErrorAction SilentlyContinue
  Sum 'W2 GLLOOP RESULT DONE'
  Send-Logs @($Log, 'C:\SwitchWOA-Soak.txt')
}

function Invoke-SleepCheck([string]$Tag = 'SLEEP') {
  # W2: one quick round of the soak tests (vkcube 600 frames, D3D11 window
  # and offscreen, OpenGL via Zink, cached memory), with the last sleep /
  # hibernate / wake events from the System log. Run it once before sleep
  # and again after waking: both rounds must pass with no new GPU recovery.
  $vk = Join-Path $Here 'vulkan'
  $gl = Join-Path $vk 'gl'
  $env:VK_DRIVER_FILES = Join-Path $vk 'nouveau_icd.json'
  $env:VK_LOADER_DEBUG = 'error'
  $env:NVK_I_WANT_A_BROKEN_VULKAN_DRIVER = '1'
  Remove-Item Env:SWGPU_TRACE, Env:SWGPU_PRESENT, Env:SWGPU_CACHED, Env:NVK_DEBUG, Env:NAK_DEBUG, Env:GALLIUM_DRIVER, Env:DXVK_LOG_PATH -ErrorAction SilentlyContinue
  $env:DXVK_LOG_LEVEL = 'none'
  $dv = 'unknown'
  try { $dv = (Get-CimInstance Win32_PnPSignedDriver -ErrorAction Stop | Where-Object { $_.DeviceID -like 'ACPI\SWOA0F01*' } | Select-Object -First 1).DriverVersion } catch { }
  $os = Get-CimInstance Win32_OperatingSystem -ErrorAction SilentlyContinue
  Sum ('SleepCheck: switchgpu ' + $dv + ', now ' + (Get-Date -Format 'yyyy-MM-dd HH:mm:ss') + ', last boot ' + $os.LastBootUpTime)
  # Sleep and wake events: Kernel-Power 42 (going to sleep), 107 (resumed),
  # 506/507 (modern standby enter/exit), Power-Troubleshooter 1 (woke up).
  try {
    $ev = @(Get-WinEvent -FilterHashtable @{ LogName = 'System'; Id = 1, 42, 107, 506, 507 } -MaxEvents 12 -ErrorAction Stop |
            Where-Object { $_.ProviderName -like '*Kernel-Power*' -or $_.ProviderName -like '*Power-Troubleshooter*' })
    if ($ev.Count -eq 0) { Sum '  no sleep or wake events in the System log' }
    foreach ($e in ($ev | Select-Object -First 6)) {
      $msg = ($e.Message -split "`r?`n" | Where-Object { $_ -ne '' } | Select-Object -First 1)
      Sum ('  event {0} {1} {2}: {3}' -f $e.TimeCreated.ToString('MM-dd HH:mm:ss'), ($e.ProviderName -replace 'Microsoft-Windows-', ''), $e.Id, $msg)
    }
  } catch { Sum ('  could not read the System log: ' + $_.Exception.Message) }
  $tests = @(
    @('vkcube', (Join-Path $vk 'vkcube.exe'), '--c 600 --width 960 --height 540', $vk, 120, ''),
    @('d3d11 window', (Join-Path $vk 'd3dh6w.exe'), '', $vk, 180, 'H6W RESULT PASS'),
    @('d3d11 offscreen', (Join-Path $vk 'd3dh6.exe'), '', $vk, 120, 'H6 RESULT PASS'),
    @('opengl zink', (Join-Path $gl 'glza.exe'), '', $gl, 60, 'GLZ RESULT PASS'),
    @('cached memory', (Join-Path $vk 'vkh5.exe'), '19', $vk, 120, 'H5 RESULT PASS'))
  Remove-Item 'C:\SwitchWOA-Soak.txt' -ErrorAction SilentlyContinue
  $fails = 0
  foreach ($t in $tests) {
    if (-not (Test-Path $t[1])) { Sum ('  the kit has no ' + $t[1]); $fails++; continue }
    $r = Invoke-SoakRun $t[0] $t[1] $t[2] $t[3] $t[4] $t[5]
    if ($r.Ok) { Sum ('  {0}: PASS ({1:N1} s)' -f $t[0], $r.Sec) } else { $fails++; Sum ('  {0}: FAIL{1}' -f $t[0], $r.Why) }
  }
  $q = Get-ItemProperty $Key -ErrorAction SilentlyContinue
  Sum ('SleepCheck: driver recoveries {0}, last reason {1}' -f $q.H2Recoveries, $q.H2LastReason)
  if ($fails -eq 0) { Sum ('W2 ' + $Tag + ' RESULT PASS') } else { Sum ('W2 ' + $Tag + ' RESULT FAIL (' + $fails + ' of 5, output in C:\SwitchWOA-Soak.txt)') }
  Send-Logs @($Log, 'C:\SwitchWOA-Soak.txt')
}

function Invoke-X64 {
  # B: x64 programs on Windows on ARM (emulated by Windows) use the x64
  # builds in vulkan-x64 (NVK, Vulkan loader, DXVK, test programs). Each
  # test runs with the x64 build and then with the ARM64 build in vulkan\
  # to compare. Every run must pass with no GPU recovery.
  $x = Join-Path $Here 'vulkan-x64'
  $a = Join-Path $Here 'vulkan'
  if (-not (Test-Path (Join-Path $x 'vulkan_nouveau.dll'))) { Sum 'X64: the kit has no vulkan-x64\vulkan_nouveau.dll'; return }
  $env:VK_LOADER_DEBUG = 'error'
  $env:NVK_I_WANT_A_BROKEN_VULKAN_DRIVER = '1'
  Remove-Item Env:SWGPU_TRACE, Env:SWGPU_PRESENT, Env:SWGPU_CACHED, Env:NVK_DEBUG, Env:NAK_DEBUG, Env:GALLIUM_DRIVER, Env:DXVK_LOG_PATH -ErrorAction SilentlyContinue
  $env:DXVK_LOG_LEVEL = 'none'
  Remove-Item 'C:\SwitchWOA-Soak.txt' -ErrorAction SilentlyContinue
  $tests = @(
    @('cached memory', 'vkh5.exe', '19', 120, 'H5 RESULT PASS'),
    @('triangle', 'vkh5.exe', '0', 120, 'H5 RESULT PASS'),
    @('vkcube 960x540 600 frames', 'vkcube.exe', '--c 600 --width 960 --height 540', 180, ''),
    @('d3d11 offscreen', 'd3dh6.exe', '', 120, 'H6 RESULT PASS'),
    @('d3d11 window 600 frames', 'd3dh6w.exe', '', 180, 'H6W RESULT PASS'))
  $fails = 0
  foreach ($t in $tests) {
    foreach ($arch in @('x64', 'arm64')) {
      $dir = if ($arch -eq 'x64') { $x } else { $a }
      $exe = Join-Path $dir $t[1]
      if (-not (Test-Path $exe)) { Sum ('  {0} {1}: the kit has no {2}' -f $arch, $t[0], $exe); if ($arch -eq 'x64') { $fails++ }; continue }
      $env:VK_DRIVER_FILES = Join-Path $dir 'nouveau_icd.json'
      $r = Invoke-SoakRun ($arch + ' ' + $t[0]) $exe $t[2] $dir $t[3] $t[4]
      if ($r.Ok) { Sum ('  {0,-5} {1}: PASS ({2:N1} s)' -f $arch, $t[0], $r.Sec) }
      else { Sum ('  {0,-5} {1}: FAIL{2}' -f $arch, $t[0], $r.Why); if ($arch -eq 'x64') { $fails++ } }
    }
  }
  $q = Get-ItemProperty $Key -ErrorAction SilentlyContinue
  Sum ('X64: driver recoveries {0}' -f $q.H2Recoveries)
  if ($fails -eq 0) { Sum 'B X64 RESULT PASS (compare the x64 and arm64 times above)' } else { Sum ('B X64 RESULT FAIL (' + $fails + ' x64 runs failed, output in C:\SwitchWOA-Soak.txt)') }
  Send-Logs @($Log, 'C:\SwitchWOA-Soak.txt')
}

function Invoke-Feat {
  # H5: vkh5.exe draws the H4 triangle with one vkcube feature at a time
  # (0 plain, 1 barrier first, 2 depth D16, 3 uniform buffer, 4 texture,
  # 5 all), plus compute UBO/SSBO, push constants, dynamic UBO, buffer device
  # addresses, pointer chases and BaseInstance. Each variant is its own
  # process; after each one the driver's recovery counter and fault
  # registers are logged.
  $vk = Join-Path $Here 'vulkan'
  $exe = Join-Path $vk 'vkh5.exe'
  if (-not (Test-Path $exe)) { Sum 'Feat: the kit has no vulkan\vkh5.exe'; return }
  $log = 'C:\SwitchWOA-Feat.txt'
  Remove-Item $log, 'C:\SwitchWOA-Trace-Feat.txt' -ErrorAction SilentlyContinue
  $env:VK_DRIVER_FILES = Join-Path $vk 'nouveau_icd.json'
  $env:VK_LOADER_DEBUG = 'error'
  $env:NVK_I_WANT_A_BROKEN_VULKAN_DRIVER = '1'
  $env:SWGPU_TRACE = 'C:\SwitchWOA-Trace-Feat.txt'
  Remove-Item Env:NVK_DEBUG -ErrorAction SilentlyContinue
  $env:MESA_SHADER_CACHE_DISABLE = 'true'   # the A/B options below change code generation
  # arg, name, mode: 0 normal, 1 NVK_DEBUG=no_cbuf (descriptors read with global loads everywhere),
  # 2 shader + pushbuffer dump (NAK_DEBUG=print, NVK_DEBUG=push_dump,push_sync)
  # + [3] H3PteAperture (registry, read per GPU VM: 0 like nouveau, 3 sysmem non-coherent like nvgpu;
  #       -1 leaves it as it is)
  # + [4] 1 = NVK_SWGPU_CB_UPDATES (stock CB0 updates instead of the root table upload: the
  #       H5 bug comes back, for diagnostics)
  $runs = @(@(0, 'plain triangle', 0),
            @(1, 'barrier first', 0),
            @(2, 'depth D16', 0),
            @(3, 'uniform buffer', 0),
            @(4, 'texture', 0),
            @(5, 'all (like vkcube)', 0),
            @(6, 'compute reads a UBO', 0),
            @(7, 'compute reads an SSBO', 0),
            @(8, 'push constant', 0),
            @(9, 'dynamic UBO', 0),
            @(10, 'VS buffer device address', 0),
            @(13, 'VS pointer chase, plain loads', 0),
            @(14, 'VS pointer chase, read-only (constant) loads', 0),
            @(18, 'BaseInstance (draw parameter in the root table)', 0))
  $aperBefore = (Get-ItemProperty $Key -ErrorAction SilentlyContinue).H3PteAperture
  $names = @($runs | ForEach-Object { $_[1] })
  $results = @()
  for ($r = 0; $r -lt $runs.Count; $r++) {
    $i = $runs[$r][0]
    Remove-Item Env:NVK_DEBUG, Env:NAK_DEBUG -ErrorAction SilentlyContinue
    if ($runs[$r][2] -eq 1) { $env:NVK_DEBUG = 'no_cbuf' }
    if ($runs[$r][2] -eq 2) { $env:NVK_DEBUG = 'push_dump,push_sync'; $env:NAK_DEBUG = 'print' }
    if ($runs[$r].Count -gt 3 -and $runs[$r][3] -ge 0) { Set-ItemProperty -Path $Key -Name H3PteAperture -Value ([int]$runs[$r][3]) -Type DWord }
    if ($runs[$r].Count -gt 4 -and $runs[$r][4]) { $env:NVK_SWGPU_CB_UPDATES = '1' } else { Remove-Item Env:NVK_SWGPU_CB_UPDATES -ErrorAction SilentlyContinue }
    $before = (Get-ItemProperty $Key -ErrorAction SilentlyContinue).H2Recoveries
    $psi = New-Object System.Diagnostics.ProcessStartInfo
    $psi.FileName = $exe
    $psi.Arguments = "$i"
    $psi.WorkingDirectory = $vk
    $psi.UseShellExecute = $false
    $psi.RedirectStandardOutput = $true
    $psi.RedirectStandardError = $true
    $p = [System.Diagnostics.Process]::Start($psi)
    $so = $p.StandardOutput.ReadToEndAsync()
    $se = $p.StandardError.ReadToEndAsync()
    if (-not $p.WaitForExit(60000)) { $p.Kill(); [void]$p.WaitForExit(5000) }
    Add-Content -Path $log -Value ("===== run $r variant $i " + $names[$r]) -Encoding UTF8
    Add-Content -Path $log -Value ($so.Result + "`r`n--- stderr ---`r`n" + $se.Result) -Encoding UTF8
    $q = Get-ItemProperty $Key -ErrorAction SilentlyContinue
    $fault = ''
    if ($q.H2Recoveries -ne $before) {
      $fault = (' GPU FAULT: MMU {0} addr {1}:{2} info {3}; GR exc {4} trap {5}; GPC exc {6}' -f (Hex $q.H2LastMmuFault), (Hex $q.H2LastFaultHi), (Hex $q.H2LastFaultLo), (Hex $q.H2LastFaultInfo), (Hex $q.H2LastGrException), (Hex $q.H2LastGrTrapAddr), (Hex $q.H2LastGpcException))
      Add-Content -Path $log -Value $fault -Encoding UTF8
      Start-Sleep -Seconds 13   # the driver allows 5 recoveries per minute
    }
    $ok = $so.Result -match 'H5 RESULT PASS'
    $line = ('Feat {0} {1}: {2}{3}' -f $r, $names[$r], $(if ($ok) { 'OK' } else { 'FAILED' }), $fault)
    Sum $line
    $results += $ok
    Start-Sleep -Seconds 1
  }
  Remove-Item Env:NVK_DEBUG, Env:NAK_DEBUG, Env:MESA_SHADER_CACHE_DISABLE, Env:NVK_SWGPU_CB_UPDATES -ErrorAction SilentlyContinue
  if ($null -eq $aperBefore) { Remove-ItemProperty -Path $Key -Name H3PteAperture -ErrorAction SilentlyContinue }
  else { Set-ItemProperty -Path $Key -Name H3PteAperture -Value ([int]$aperBefore) -Type DWord }
  Sum ('H5 FEAT RESULT {0} of {1} OK' -f (@($results | Where-Object { $_ }).Count), $names.Count)
  Send-Logs @($log, 'C:\SwitchWOA-Trace-Feat.txt')
}

switch ($Mode) {
  'Mem' { Invoke-H1Mem; Show-Device }
  'Chan' { Invoke-H1Mem 'ChanWorker' 'H2'; Show-Device }
  'Fault' { Invoke-H2Fault; Show-Device }
  'H3' { Invoke-H3; Show-Device }
  'Vk' { Invoke-Vk; Show-Device }
  'Tri' { Invoke-Tri; Show-Device }
  'Cube' { Invoke-Cube; Show-Device }
  'CubeDump' { Invoke-Cube $true; Show-Device }
  'D3D' { Invoke-D3D; Show-Device }
  'GL' { Invoke-GL; Show-Device }
  'Present' { Invoke-Cube $false $true }
  'Soak' { Invoke-Soak $Minutes; Show-Device }
  'GLLoop' { Invoke-GLLoop; Show-Device }
  'SleepCheck' { Invoke-SleepCheck; Show-Device }
  'X64' { Invoke-X64; Show-Device }
  # W2: the H2c fault test (a channel faults, another hangs; both are
  # recovered), then one quick round of the soak tests, which must all pass
  # with no further recovery.
  'RecoverCheck' { Invoke-H2Fault; Sum '----- after the recoveries -----'; Invoke-SleepCheck 'RECOVER'; Show-Device }
  'VkInstall' { Invoke-VkInstall }
  'VkRemove' { Invoke-VkRemove }
  'VkMulti' { Invoke-VkMulti; Show-Device }
  'Feat' { Invoke-Feat; Show-Device }
  'H3Leak' { Initialize-H1; [SwGpuH1]::H3Test($true) | ForEach-Object { Write-Output $_ } }
  'FaultWorker' {
    Initialize-H1
    $readyName = if ($Seed -ge 1 -and $Seed -le 2) { 'Local\SwGpuH3Ready' + $Seed } else { '' }
    [SwGpuH1]::FaultWorker($Seed, $readyName, 'Local\SwGpuH3Go', 'Local\SwGpuH3Done') | ForEach-Object { Write-Output $_ }
  }
  'ChanWorker' {
    Initialize-H1
    $readyName = if ($Seed -ge 1 -and $Seed -le 2) { 'Local\SwGpuH2Ready' + $Seed } else { '' }
    [SwGpuH1]::ChanWorker($Seed, 40, [bool]$Leak, $readyName, 'Local\SwGpuH2Go') | ForEach-Object { Write-Output $_ }
  }
  'MemWorker' {
    Initialize-H1
    $readyName = if ($Seed -ge 1 -and $Seed -le 2) { 'Local\SwGpuH1Ready' + $Seed } else { '' }
    [SwGpuH1]::Worker($Seed, 40, [bool]$Leak, $readyName, 'Local\SwGpuH1Go') | ForEach-Object { Write-Output $_ }
  }
  'Install' {
    $inf = Join-Path $Here 'switchgpu.inf'
    if (-not (Test-Path $inf)) { Sum "missing: $inf"; break }
    Log "pnputil /add-driver $inf /install"
    (& $Pnputil /add-driver $inf /install 2>&1) | ForEach-Object { Log "  $_" }
    Sum "pnputil exit=$LASTEXITCODE"
    Start-Sleep -Seconds 3
    Show-Device; Log ''; Show-Trace
  }
  'Status' { Show-Device; Log ''; Show-Trace }
  { $_ -eq 'ResidentStatus' -or $_ -eq 'ResidentStop' } {
    try { Invoke-ResidentControl ($Mode -eq 'ResidentStop') }
    catch { Sum ('resident IOCTL failed: {0}' -f $_.Exception.Message) }
    Show-Device; Log ''; Show-Trace
  }
  'Blit' {
    try {
      Initialize-ResidentControl
      Remove-ItemProperty -Path $Key -Name F2cFailOffset, F2cFailPrevious, F2cFailMask, F2cFailWanted, F2cFailReadback, F2cFailWritten, F2cSelV0Read, F2cSelV1Read, F2cSelV2Read, F2cSelVariant, F2cSelPolls, F2cCfgAtSelFail, F2cCoeffAtSelFail, F2cOutAtSelFail, F2cBypassAtSelFail, F2cCfgBeforeEnable, F2cCfgAfterEnable, F2cCfgAtLock -ErrorAction SilentlyContinue
      $r = [SwGpuResidentControl]::RunBlit()
      Sum ('F2 blit result {0}; verified {1}/4; GPU {2} MB/s ({3}/20, {4} us); CPU {5} MB/s ({6}/20, {7} us); max wait {8} us; IRQ wakes {9}' -f (Hex $r.Result), $r.Verified, $r.GpuMBps, $r.GpuRounds, $r.GpuUs, $r.CpuMBps, $r.CpuRounds, $r.CpuUs, $r.MaxWaitUs, $r.IrqWakes)
      Sum ('F2 blit polls submit/map/unmap/abort {0}/{1}/{2}/{3}; mismatch offset {4}' -f $r.MaxPolls, $r.MapPolls, $r.UnmapPolls, $r.AbortPolls, (Hex $r.FailOffset))
      if ($r.Bypass -ne [uint32]::MaxValue) {
        $bypass = if ($r.Bypass -eq 1) { 'yes' } else { 'no' }
        $vout = if ($r.VoutRaw -eq [uint32]::MaxValue) { 'n/a' } else { '{0} mV' -f $r.VoutMv }
        $ref = if ($r.RefKhz -eq 0) { 'n/a' } else { $r.RefKhz }
        $gpc = if ($r.GpcKhz -eq 0) { 'n/a' } else { $r.GpcKhz }
        $gpc2 = if ($r.Gpc2Khz -eq 0) { 'n/a' } else { $r.Gpc2Khz }
        Sum ('F2b clock ref/GPC2/GPC {0}/{1}/{2} kHz nominal; bypass {3}; VOUT {4} ({5}); CFG/COEFF/SEL/OUT/BYPASS {6}/{7}/{8}/{9}/{10}' -f $ref, $gpc2, $gpc, $bypass, (Hex $r.VoutRaw), $vout, (Hex $r.PllCfg), (Hex $r.PllCoeff), (Hex $r.SelVco), (Hex $r.Gpc2Out), (Hex $r.BypassCtrl))
        $measured = if ($r.MeasuredKhz -eq 0) { 'n/a' } else { $r.MeasuredKhz }
        Sum ('F2b clock slowdown/ramp {0}/{1}; CFG2/DVFS0/1 {2}/{3}/{4}; CAR OSC/CLK_X/RST_X/PLLP_OUTC {5}/{6}/{7}/{8}; idle slowdown {9}; TRIM cfg/count {10}/{11}, samples {12}; prior measured GPC {13} kHz' -f (Hex $r.Slowdown), (Hex $r.RampStatus), (Hex $r.PllCfg2), (Hex $r.Dvfs0), (Hex $r.Dvfs1), (Hex $r.OscCtrl), (Hex $r.CarClkX), (Hex $r.CarRstX), (Hex $r.CarPllpOutc), (Hex $r.IdleSlowdown), (Hex $r.CntrCfg), (Hex $r.CntrValue), $r.CntrSamples, $measured)
      }
      $mbps = {
        param([long]$Bytes, [uint32]$Us)
        if ($Us -eq 0) { 'n/a' } else { '{0:F1}' -f ($Bytes / $Us) }
      }
      $frameBytes = 1920 * 1080 * 4
      $totalBytes = 20 * $frameBytes
      Sum ('F2b bench MB/s (us) CPU cached/WC {0} ({1}) / {2} ({3}); GPU a/b/c/WC {4} ({5}) / {6} ({7}) / {8} ({9}) / {10} ({11}); stage {12}' -f (& $mbps $totalBytes $r.CpuUs), $r.CpuUs, (& $mbps $totalBytes $r.CpuWcUs), $r.CpuWcUs, (& $mbps $totalBytes $r.GpuUs), $r.GpuUs, (& $mbps $totalBytes $r.GpuBatchUs), $r.GpuBatchUs, (& $mbps $frameBytes $r.GpuLinesUs), $r.GpuLinesUs, (& $mbps $totalBytes $r.GpuWcUs), $r.GpuWcUs, $r.BenchStage)
      $best = $null
      for ($i = 0; $i -lt [Math]::Min([int]$r.ClockSteps, $r.Clock.Length); $i++) {
        $step = $r.Clock[$i]
        $label = if ($step.TargetKhz -eq 0) { '0 kHz (bypass)' } else { '{0} kHz' -f $step.TargetKhz }
        $measured = if ($step.MeasuredKhz -eq 0) { 'n/a' } else { $step.MeasuredKhz }
        $stepResult = if ((Hex $step.Result) -eq '0xC00000BB') { 'skipped' } else { Hex $step.Result }
        Sum ('F2c step {0}; result {1}; CVB {2} mV; M/N/PL {3}/{4}/{5}; lock/ramp polls {6}/{7}; TRIM {8} kHz; verified {9}/4; cached/WC {10}/{11} MB/s ({12}/{13} us); stage {14}; mismatch {15}' -f $label, $stepResult, $step.CvbMv, $step.M, $step.N, $step.Pl, $step.LockPolls, $step.RampPolls, $measured, $step.Verified, (& $mbps $totalBytes $step.CachedUs), (& $mbps $totalBytes $step.WcUs), $step.CachedUs, $step.WcUs, $step.Stage, (Hex $step.FailOffset))
        if ($step.Result -eq 0 -and $step.Verified -eq 4 -and $step.CachedUs -gt 0 -and $step.WcUs -gt 0 -and
            ($null -eq $best -or $step.CachedUs -lt $best.CachedUs)) { $best = $step }
      }
      $pf = Get-ItemProperty $Key -ErrorAction SilentlyContinue
      if ($pf -and $null -ne $pf.F2cFailOffset) {
        Sum ('F2c failed write: offset {0}; previous {1}; mask {2}; wanted {3}; readback {4}; written {5}' -f (Hex $pf.F2cFailOffset), (Hex $pf.F2cFailPrevious), (Hex $pf.F2cFailMask), (Hex $pf.F2cFailWanted), (Hex $pf.F2cFailReadback), $pf.F2cFailWritten)
      }
      if ($pf -and $null -ne $pf.F2cCfgAtLock) {
        Sum ('F2c diag CFG before/after enable/at lock {0}/{1}/{2}; SEL readback v0/v1/v2 {3}/{4}/{5}; SEL variant {6} polls {7}; at SEL fail CFG/COEFF/OUT/BYPASS {8}/{9}/{10}/{11}' -f (Hex $pf.F2cCfgBeforeEnable), (Hex $pf.F2cCfgAfterEnable), (Hex $pf.F2cCfgAtLock), (Hex $pf.F2cSelV0Read), (Hex $pf.F2cSelV1Read), (Hex $pf.F2cSelV2Read), (Hex $pf.F2cSelVariant), $pf.F2cSelPolls, (Hex $pf.F2cCfgAtSelFail), (Hex $pf.F2cCoeffAtSelFail), (Hex $pf.F2cOutAtSelFail), (Hex $pf.F2cBypassAtSelFail))
      }
      if ($null -eq $best) {
        Sum ('F2c best n/a; bypass restore {0}' -f (Hex $r.RestoreResult))
      } else {
        $label = if ($best.TargetKhz -eq 0) { 'bypass' } else { '{0} kHz' -f $best.TargetKhz }
        Sum ('F2c best {0}; cached/WC {1}/{2} MB/s; bypass restore {3}' -f $label, (& $mbps $totalBytes $best.CachedUs), (& $mbps $totalBytes $best.WcUs), (Hex $r.RestoreResult))
      }
    } catch {
      Sum ('F2 blit IOCTL failed: {0}' -f $_.Exception.Message)
    }
    if ($Detail) { Show-Trace }
  }
  'InstallDisplay' {
    $inf = Join-Path $Here 'display\switchdisplay.inf'
    if (-not (Test-Path $inf)) { Sum "missing: $inf"; break }
    (& $Pnputil /add-driver $inf /install 2>&1) | ForEach-Object { Log "  $_" }
    Sum "switchdisplay pnputil exit=$LASTEXITCODE"
  }
  { $_ -eq 'F3On' -or $_ -eq 'F3Off' } {
    $enable = [int]($Mode -eq 'F3On')
    if ($enable -and -not (Import-GpuFirmware)) { break }
    $displayKey = 'HKLM:\SYSTEM\CurrentControlSet\Services\switchdisplay\Parameters'
    foreach ($rk in @($Key, $displayKey)) { if (-not (Test-Path $rk)) { New-Item -Path $rk -ErrorAction Stop | Out-Null } }  # 0.12.6: -Force wiped the firmware and F3 values
    New-ItemProperty -Path $Key -Name AutoResident -PropertyType DWord -Value $enable -Force -ErrorAction Stop | Out-Null
    if ($enable -and $null -eq (Get-ItemProperty -LiteralPath $Key -Name IdlePowerOffMs -ErrorAction SilentlyContinue)) {
      New-ItemProperty -LiteralPath $Key -Name IdlePowerOffMs -PropertyType DWord -Value 10000 -ErrorAction Stop | Out-Null
    }
    New-ItemProperty -Path $displayKey -Name GpuPresent -PropertyType DWord -Value $enable -Force -ErrorAction Stop | Out-Null
    # 0.12.4: F2c hardware showed 460.8 MHz gives ~5 GB/s (CVB 950 mV, same as
    # 614.4 MHz which is memory bound); F3 runs the resident GPU there.
    $khz = if ($enable) { 460800 } else { 0 }
    New-ItemProperty -Path $Key -Name GpcKhz -PropertyType DWord -Value $khz -Force -ErrorAction Stop | Out-Null
    New-ItemProperty -Path $Key -Name AutoResidentPending -PropertyType DWord -Value 0 -Force -ErrorAction Stop | Out-Null
    New-ItemProperty -Path $Key -Name AutoResidentGuardTripped -PropertyType DWord -Value 0 -Force -ErrorAction Stop | Out-Null
    Sum ('F3 AutoResident / GpuPresent = {0}; GpcKhz = {1}. Restart Windows to apply.' -f $enable, $khz)
  }
  { $_ -eq 'F4On' -or $_ -eq 'F4Off' } {
    $enable = [int]($Mode -eq 'F4On')
    $displayKey = 'HKLM:\SYSTEM\CurrentControlSet\Services\switchdisplay\Parameters'
    if (-not (Test-Path -LiteralPath $displayKey)) {
      New-Item -Path $displayKey -ErrorAction Stop | Out-Null
    }
    New-ItemProperty -LiteralPath $displayKey -Name DoubleBuffer -PropertyType DWord -Value $enable -Force -ErrorAction Stop | Out-Null
    Sum ('F4 DoubleBuffer = {0}. Restart Windows to apply.' -f $enable)
  }
  'F3Status' {
    $gpu = Get-ItemProperty $Key -ErrorAction SilentlyContinue
    $d = Get-ItemProperty 'HKLM:\SYSTEM\CurrentControlSet\Services\switchdisplay\Parameters' -ErrorAction SilentlyContinue
    Sum ('F3 AutoResident {0}; GpuPresent {1}; display version {2}; connected {3}; disabled {4}' -f $gpu.AutoResident, $d.GpuPresent, (Hex $d.Version), $d.GpuConnected, $d.GpuDisabled)
    Sum ('F3 GPU not-ready why {0} (count {1}; offline resident/idle-ref {2}/{3}; bits 1=irq off 2=not resident 4=owner 8=reset 10=copy busy 20/40/80=channel/runlist/inst 100=BAR 200=ACR VM 400=GR VM 800=CE off 80000000=blit offline)' -f (Hex $gpu.F3NotReadyWhy), $gpu.F3NotReadyCount, $gpu.F3OfflineResident, $gpu.F3OfflineIdleRef)
    Sum ('F3 GPU clock requested {0} kHz; resident clock result {1}; CVB {2} mV; resident active {3}; boot guard tripped {4}' -f $gpu.GpcKhz, (Hex $gpu.F2cResidentClockResult), $gpu.F2cResidentClockCvbMv, $gpu.B3eResidentActive, $gpu.AutoResidentGuardTripped)
    $power = if ($null -eq $gpu.G1State) { 'n/a' } elseif ($gpu.B3eResidentActive -eq 1 -and $gpu.G1State -eq 1) { 'on' } else { 'off' }
    Sum ('G1 {0}; policy {1}; idle threshold {2} ms; offs/ons {3}/{4}; last off after {5} ms idle; last on {6} us; on failures {7}; disabled {8}; manual stop {9}; last E1 {10}; drain {11}' -f $power, $gpu.G1Policy, $gpu.G1IdlePowerOffMs, $gpu.G1PowerOffs, $gpu.G1PowerOns, $gpu.G1LastOffMs, $gpu.G1LastOnUs, $gpu.G1OnFailures, $gpu.G1Disabled, $gpu.G1ManualStop, (Hex $gpu.E1Result), (Hex $gpu.G1DrainStatus))
    Sum ('F3 boot start: E1 result {0}; step {1}; retry {2} -> {3}; firmware read fail stage {4} status {5} need/max {6}/{7}; firmware in registry: {8}' -f (Hex $gpu.E1Result), $gpu.Step, $gpu.AutoResidentRetry, (Hex $gpu.AutoResidentRetryResult), $gpu.FwReadFailStage, (Hex $gpu.FwReadFailStatus), $gpu.FwReadFailNeed, $gpu.FwReadFailMax, ((@('FwAcrBl','FwAcrUcodeLoad','FwPmuImage','FwFecsInst') | ForEach-Object { '{0}={1}' -f $_, $(if ($gpu -and $null -ne $gpu.$_) { ([byte[]]$gpu.$_).Length } else { 'missing' }) }) -join ' '))
    Sum ('G3 per present (avg/max us): map {0}/{1}  submit+wait {2}/{3}  unmap {4}/{5}  avg {6} KB  ({7} presents)  slot hits/misses {8}/{9}' -f $gpu.G3MapAvgUs, $gpu.G3MapMaxUs, $gpu.G3SubmitAvgUs, $gpu.G3SubmitMaxUs, $gpu.G3FinishAvgUs, $gpu.G3FinishMaxUs, $gpu.G3AvgKB, $gpu.G3Count, $gpu.G3SlotHits, $gpu.G3SlotMisses)
    Sum ('F3 GPU presents {0}; CPU fallbacks {1}; failures {2}; not-ready {6}; too small for GPU {7}; no GPU destination {8}; average GPU/CPU us {3}/{4}; last status {5}' -f $d.GpuPresents, $d.GpuFallbacks, $d.GpuFailures, $d.GpuAverageUs, $d.GpuCpuAverageUs, (Hex $d.GpuLastStatus), $d.GpuNotReady, $d.GpuSmall, $d.GpuNoDst)
    Sum ('F4 DoubleBuffer {0}; active {1}; lock timeouts {2}; panel primary PA {3}; primary MDL {4}' -f $d.DoubleBuffer, $d.F4Active, $d.F4LockTimeouts, (Hex $d.F4PanelPrimaryLo), $d.F4PanelPrimaryMdl)
    foreach ($target in @('Panel','Tv')) {
      $prefix = 'F4' + $target
      Sum ('F4 {0} enabled/front {1}/{2}; flips {3}; timeouts {4}; max wait {5} us; last polls {6}; forward GPU/CPU {7}/{8}; fallbacks {9}; retained {10}; last status {11}' -f $target, $d.($prefix + 'Enabled'), $d.($prefix + 'Front'), $d.($prefix + 'Flips'), $d.($prefix + 'Timeouts'), $d.($prefix + 'MaxUs'), $d.($prefix + 'Polls'), $d.($prefix + 'GpuForward'), $d.($prefix + 'CpuForward'), $d.($prefix + 'Fallbacks'), $d.($prefix + 'Retained'), (Hex $d.($prefix + 'Status')))
    }
  }
  'Copy' {
    try {
      Initialize-ResidentControl
      Show-F1Copy ([SwGpuResidentControl]::RunCopy())
    } catch {
      Sum ('F1 copy result: IOCTL failed (resident channel required): {0}' -f $_.Exception.Message)
    }
    Show-Device
    if ($Detail) { Show-Trace }
  }
  'Cycle' {
    if (Import-GpuFirmware) { Invoke-ResidentCycle }
    Show-Device
    $p = Get-ItemProperty $Key -ErrorAction SilentlyContinue
    if ($Detail -or ($p.Verbose -eq 1 -and $p.E5VerboseActive -eq 1)) { Show-Trace }
  }
  'Submit' {
    $oldE2 = Get-ItemProperty $Key -ErrorAction SilentlyContinue
    if ($oldE2) {
      foreach ($n in @($oldE2.PSObject.Properties | Where-Object { $_.Name -match '^E2' } | ForEach-Object { $_.Name })) {
        Remove-ItemProperty -Path $Key -Name $n -ErrorAction SilentlyContinue
      }
    }
    try { Invoke-ResidentSubmit }
    catch { Sum ('E2 IOCTL failed (resident channel required): {0}' -f $_.Exception.Message) }
    Show-Device; Show-Trace 'E2'
  }
  'Irq' {
    $oldE3 = Get-ItemProperty $Key -ErrorAction SilentlyContinue
    if ($oldE3) {
      foreach ($n in @($oldE3.PSObject.Properties | Where-Object { $_.Name -match '^E3' } | ForEach-Object { $_.Name })) {
        Remove-ItemProperty -Path $Key -Name $n -ErrorAction SilentlyContinue
      }
    }
    try { Invoke-ResidentIrq }
    catch { Sum ('E3 IOCTL failed (resident channel and R447H+ interrupts required): {0}' -f $_.Exception.Message) }
    Show-Device; Show-Trace 'E3'
  }
  'Resident' {
    if (-not (Test-Path $Key)) { New-Item -Path $Key | Out-Null }  # 0.12.6: never -Force (it wipes an existing key)
    $old = Get-ItemProperty $Key -ErrorAction SilentlyContinue
    if ($old) {
      foreach ($n in @($old.PSObject.Properties | Where-Object { $_.Name -match '^(Acr|E1|B3e|B2a|B3a|B3b|B3c|Smmu|Mc[IE]|McHotStat(Before|After)Dma|McHotStatAfter(Reset|Flush|Bar0)|McHotStatB2aStart|Pmu|Pfifo|Ptop|Scal|Dmem|Ring|Wpr|PmcEnable)' } | ForEach-Object { $_.Name })) {
        Remove-ItemProperty -Path $Key -Name $n -ErrorAction SilentlyContinue
      }
    }
    if (-not (Import-GpuFirmware)) { break }
    Remove-ItemProperty -Path $Key -Name E1Result,E5PtimerNsPer1ms -ErrorAction SilentlyContinue
    Set-ItemProperty -Path $Key -Name PowerTest -Value 6 -Type DWord
    Log "PowerTest = 6; restarting ACPI\SWOA0F01\0 ..."
    $out = (& $Pnputil /restart-device 'ACPI\SWOA0F01\0' 2>&1)
    $out | ForEach-Object { Log "  $_" }
    if ($LASTEXITCODE -ne 0) {
      Log '  restart-device failed; trying disable + enable'
      (& $Pnputil /disable-device 'ACPI\SWOA0F01\0' 2>&1) | ForEach-Object { Log "  $_" }
      (& $Pnputil /enable-device 'ACPI\SWOA0F01\0' 2>&1) | ForEach-Object { Log "  $_" }
    }
    $deadline = (Get-Date).AddSeconds(180)
    do {
      Start-Sleep -Seconds 1
      $q = Get-ItemProperty $Key -ErrorAction SilentlyContinue
      if ($null -ne $q.E1Result) { break }
    } while ((Get-Date) -lt $deadline)
    if ($null -eq $q -or $null -eq $q.E1Result) { Sum 'E1 completion trace not observed within 180 seconds' }
    Show-Device; Log ''; Show-Trace
  }
  { $_ -eq 'VerboseOn' -or $_ -eq 'VerboseOff' } {
    if (-not (Test-Path $Key)) { New-Item -Path $Key -ErrorAction Stop | Out-Null }  # 0.12.6: never -Force (it wipes an existing key)
    $enabled = [int]($Mode -eq 'VerboseOn')
    New-ItemProperty -Path $Key -Name Verbose -PropertyType DWord -Value $enabled -Force -ErrorAction Stop | Out-Null
    Sum ('Driver Verbose = {0}; applies on the next GPU device start.' -f $enabled)
  }
  'Remove' {
    $oem = & $Pnputil /enum-drivers 2>&1 | Out-String
    foreach ($x in [regex]::Matches($oem, '(oem\d+\.inf)\s*\r?\n[^\r\n]*:\s*switchgpu\.inf')) {
      $name = $x.Groups[1].Value
      Log "pnputil /delete-driver $name /uninstall /force"
      (& $Pnputil /delete-driver $name /uninstall /force 2>&1) | ForEach-Object { Log "  $_" }
    }
    Remove-ItemProperty -Path $Key -Name FwAcrBl, FwAcrUcodeLoad, FwPmuDesc, FwPmuImage, FwPmuSig, FwFecsBl, FwFecsInst, FwFecsData, FwFecsSig, FwGpccsInst, FwGpccsData, FwGrSwCtx, FwGrSwNonctx, FwGrSwBundleInit -ErrorAction SilentlyContinue
    Show-Device
  }
}

Log ''
