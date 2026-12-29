<#
.SYNOPSIS
  Joy-Con on the rails (switchjoy) on the Switch's Windows (Administrator).

  -Mode Install : pnputil /add-driver switchjoy.inf /install, then report
  -Mode Status  : device, gamepad and driver record
  -Mode Watch   : buttons and sticks, -Seconds long (default 60; Ctrl+C to stop)
  -Mode Test    : what Windows itself gets from the gamepad (winmm), -Seconds long
  -Mode XTest   : the same through XInput (xinput1_4.dll)
  -Mode HoldTest: stands for a game while the quick menu is opened: every change it sees through XInput
  -Mode Retry   : clears SafeMode (set when the last start did not live for 30 s) and restarts the device
  -Mode Remove  : remove the driver package

  Log: C:\SwitchWOA-Joy.txt
#>
param(
  [Parameter(Mandatory = $true)][ValidateSet('Install', 'Status', 'Watch', 'Test', 'XTest', 'Retry', 'Remove', 'Save', 'Link', 'HidError', 'HidStart', 'Pair', 'BtWatch', 'BtRestart', 'Trace', 'Idle', 'HoldTest')][string]$Mode,
  [ValidateRange(0, 600)][int]$Seconds = 60
)

$ErrorActionPreference = 'Continue'
# Windows PowerShell on ARM64 may run as x86: reach System32 via Sysnative.
$Sys = Join-Path $env:windir 'Sysnative'
if (-not (Test-Path (Join-Path $Sys 'pnputil.exe'))) { $Sys = Join-Path $env:windir 'System32' }
$Pnputil = Join-Path $Sys 'pnputil.exe'
$Here = Split-Path -Parent $MyInvocation.MyCommand.Path
$Log = 'C:\SwitchWOA-Joy.txt'
$Key = 'HKLM:\SYSTEM\CurrentControlSet\Services\switchjoy\Parameters'
function Log([string]$s) { Write-Host $s; Add-Content -Path $Log -Value $s -Encoding UTF8 }
$isAdmin = ([Security.Principal.WindowsPrincipal][Security.Principal.WindowsIdentity]::GetCurrent()).IsInRole([Security.Principal.WindowsBuiltInRole]::Administrator)
if (-not $isAdmin) { Write-Host 'Run this from an elevated (Administrator) prompt.'; exit 1 }

function U32($v) { if ($null -eq $v) { return [uint32]0 } return [uint32]([int64]$v -band [int64]4294967295) }
function Pair($v) { $u = U32 $v; return ('{0},{1}' -f ($u -band 0xFFFF), [math]::Floor($u / 65536)) }
$States = @('start', 'handshake', 'info', 'baud', 'hid-off', 'hid-on', 'ready')

function Show-Status {
  $dev = @(Get-CimInstance Win32_PnPEntity -ErrorAction SilentlyContinue | Where-Object { $_.PNPDeviceID -like 'ACPI\NVDA0100*' })
  if ($dev.Count -eq 0) { Log 'rails: NOT FOUND (ACPI\NVDA0100)' }
  foreach ($d in $dev) { Log ("device: {0} status={1} problem={2} service={3}" -f $d.PNPDeviceID, $d.Status, $d.ConfigManagerErrorCode, $d.Service) }
  $hid = @(Get-CimInstance Win32_PnPEntity -ErrorAction SilentlyContinue | Where-Object { $_.PNPDeviceID -like 'HID\*' -and (($_.HardwareID -join ' ') -like '*057E*200E*') })
  Log ("gamepad devices: {0}" -f $hid.Count)
  foreach ($h in $hid) { Log ("  {0} status={1} problem={2}" -f $h.PNPDeviceID, $h.Status, $h.ConfigManagerErrorCode) }
  $p = Get-ItemProperty $Key -ErrorAction SilentlyContinue
  if (-not $p) { Log 'driver record: none'; return }
  Log ("driver: version=0x{0:X} Stage={1} BootPending={2} SafeMode={3} ThreadStatus=0x{4:X} HighResTimer={5} Pa5Before={6}" -f (U32 $p.Version), $p.Stage, $p.BootPending, $p.SafeMode, (U32 $p.ThreadStatus), $p.HighResTimer, $p.Pa5Before)
  $ut = { param($v) if (U32 $v) { [DateTimeOffset]::FromUnixTimeSeconds([int64](U32 $v)).LocalDateTime.ToString('MM-dd HH:mm:ss') } else { 'never' } }
  Log ("power pins (CNF OE OUT IN): K=0x{0:X8} CC=0x{1:X8} A=0x{2:X8} G in=0x{3:X2} mux PK3=0x{4:X} PCC3=0x{5:X} PMC no power=0x{6:X} 3.3 V=0x{7:X}, set to 1.8 V {8}x, before 0x{9:X}" -f (U32 $p.PinK), (U32 $p.PinCC), (U32 $p.PinA), (U32 $p.PinG), (U32 $p.MuxPk3), (U32 $p.MuxPcc3), (U32 $p.PmcNoIoPower), (U32 $p.PmcPwrDet), (U32 $p.PadFixes), (U32 $p.PadBefore))
  foreach ($s in 'L', 'R') {
    Log ("{0} silence: starts={1} cuts={2} cut now=0x{3:X} msr=0x{4:X} answers at 3M={5}; battery log 0x{6:X8} (newest right) since {7}" -f $s, (U32 $p."$($s)_Silent"), (U32 $p."$($s)_PowerCycles"), (U32 $p."$($s)_CutMs"), (U32 $p."$($s)_Msr"), (U32 $p."$($s)_Answers3M"), (U32 $p."$($s)_BatteryLog"), (& $ut $p."$($s)_BatteryTime"))
    Log ("{0} lost {1}x, last {2} after {3} s, state 0x{4:X} (keep, charge, battery); woke {5}x, last {6}, how 0x{7:X} (starts, way), cut {8} ms" -f $s, (U32 $p."$($s)_Lost"), (& $ut $p."$($s)_LostTime"), (U32 $p."$($s)_LostSeconds"), (U32 $p."$($s)_LostState"), (U32 $p."$($s)_Wokes"), (& $ut $p."$($s)_WokeTime"), (U32 $p."$($s)_WokeHow"), (U32 $p."$($s)_WokeCutMs"))
  }
  Log ("gamepad: present={0} VhfStatus=0x{1:X} Reports={2} ReportErrors={3}" -f $p.Gamepad, (U32 $p.VhfStatus), $p.Reports, $p.ReportErrors)
  Log ("xinput: present={0} create=0x{1:X} led={2} rumble=0x{3:X} calls: info={4} caps={5} state={6} set={7} guide={8} unknown=0x{9:X}" -f $p.XInput, (U32 $p.XusbStatus), $p.XLed, (U32 $p.XRumble), $p.XCallsInfo, $p.XCallsCaps, $p.XCallsState, $p.XCallsSet, $p.XCallsGuide, (U32 $p.XUnknown))
  foreach ($s in 'L', 'R') {
    $g = { param($n) $p."$($s)_$n" }
    Log ("{0}: detected={1} connected={2} state={3} best={4} type={5} battery={6} charge={7} inits={8} attaches={9} sleeps={10}" -f $s, (& $g 'Detected'), (& $g 'Connected'), $States[[int](& $g 'State')], $States[[int](& $g 'BestState')], (& $g 'Type'), (& $g 'Battery'), (& $g 'ChargeMode'), (& $g 'Inits'), (& $g 'Attaches'), (& $g 'Sleeps'))
    Log ("   packets={0} bytes={1} skipped={2} lineErrors={3} txTimeouts={4} lastCmd=0x{5:X} lsr=0x{6:X} rateWait={7} rumble={8} keepPower={9}" -f (& $g 'Packets'), (& $g 'Bytes'), (& $g 'Skipped'), (& $g 'LineErrors'), (& $g 'TxTimeouts'), (U32 (& $g 'LastCmd')), (U32 (& $g 'LsrSeen')), (& $g 'RateWaitMs'), (& $g 'RumbleSent'), (& $g 'KeepPower'))
    Log ("   buttonsSeen=0x{0:X6} stick={1} min={2} max={3} calibration={4} centre={5}" -f (U32 (& $g 'ButtonsSeen')), (Pair (& $g 'Stick')), (Pair (& $g 'StickMin')), (Pair (& $g 'StickMax')), (& $g 'CalKnown'), (Pair (& $g 'CalCenter')))
  }
}

# Whom each Joy-Con is paired with. Addresses are shown in part only; the key is never recorded.
function Show-Pairing {
  $p = Get-ItemProperty $Key -ErrorAction SilentlyContinue
  if (-not $p) { return }
  $win = [int64]-1
  $bt = Get-ItemProperty 'HKLM:\SYSTEM\CurrentControlSet\Services\switchbt\Parameters' -ErrorAction SilentlyContinue
  if ($bt -and $null -ne $bt.AddressSuffix) { $win = [int64]0x98B6E9 * 16777216 + ((U32 $bt.AddressSuffix) -band 0xFFFFFF) }
  $wifi = [int64]-1
  # the console's own address, which switchwlan was given (REG_BINARY or text)
  $m = (Get-ItemProperty 'HKLM:\SYSTEM\CurrentControlSet\Services\switchwlan\Parameters' -ErrorAction SilentlyContinue).MacAddress
  if ($m -is [byte[]] -and $m.Count -ge 6) { $m = -join ($m[0..5] | ForEach-Object { $_.ToString('X2') }) }
  if ($m -is [string] -and ($m -replace '[-:]', '') -match '^[0-9A-Fa-f]{12}$') { $wifi = [Convert]::ToInt64(($m -replace '[-:]', ''), 16) }
  foreach ($s in 'L', 'R') { Log ("{0}: key check={1} (0 not for this Windows, 1 Windows has none, 2 same, 3 same reversed, 4 different)" -f $s, $p."$($s)_KeyCheck") }
  foreach ($s in 'L', 'R') { foreach ($k in '', '2', '3', '4') {
    $g = { param($n) $p."$($s)_$($n -replace '^Pair', "Pair$k")" }
    if (-not (& $g 'PairRead')) { if (-not $k) { Log ("{0}: pairing not read" -f $s) }; continue }
    $h = [int64](U32 (& $g 'PairHostHigh')) * 16777216 + (U32 (& $g 'PairHostLow'))
    $o = U32 (& $g 'PairHostHigh')
    $near = 'unknown'
    if ($wifi -ge 0) { $d = $h - $wifi; if ([math]::Abs($d) -le 16) { $near = "this console (Wi-Fi address {0:+0;-0;0})" -f $d } else { $near = ('not near this console''s Wi-Fi address (same maker part: {0})' -f (($h -shr 24) -eq ($wifi -shr 24))) } }
    Log ("{0}: pairing place $(if ($k) { $k } else { 1 }): host kind 0x$('{0:X2}' -f (& $g 'PairHostKind')) (68 Switch, 08 PC) 0x{1:X4} (95 = in use, 00 = replaced) key={2} host={3:X6}xxxx{4:X2}; Windows Bluetooth address: {5}; {6}" -f $s, (U32 (& $g 'PairMagic')), $(if (& $g 'PairKeySet') { 'present' } else { 'none' }), $o, ((U32 (& $g 'PairHostLow')) -band 0xFF), $(if ($win -lt 0) { 'unknown' } elseif ($win -eq $h) { 'SAME' } else { 'different' }), $near)
  } }
}

# What Windows keeps about Joy-Cons paired over Bluetooth: names and sizes of the values, never the keys.
function Show-Bluetooth {
  $p = Get-ItemProperty $Key -ErrorAction SilentlyContinue
  $radio = @(Get-CimInstance Win32_PnPEntity -ErrorAction SilentlyContinue | Where-Object { $_.Service -eq 'switchbt' -or $_.Service -eq 'BTHMINI' })
  foreach ($r in $radio) { Log ("bluetooth radio: {0} status={1} problem={2}" -f $r.Name, $r.Status, $r.ConfigManagerErrorCode) }
  foreach ($n in 'bthserv', 'BTHPORT', 'BthEnum', 'HidBth', 'RmSvc') { $q = Get-CimInstance Win32_BaseService -Filter "Name='$n'" -ErrorAction SilentlyContinue; if ($q) { Log ("service {0}: {1} start={2}" -f $n, $q.State, $q.StartMode) } }
  try {   # the on/off switch of Settings (read only)
    Add-Type -AssemblyName System.Runtime.WindowsRuntime
    $null = [Windows.Devices.Radios.Radio, Windows.System.Devices, ContentType = WindowsRuntime]
    $as = ([System.WindowsRuntimeSystemExtensions].GetMethods() | Where-Object { $_.Name -eq 'AsTask' -and $_.IsGenericMethod -and $_.GetParameters().Count -eq 1 -and $_.GetParameters()[0].ParameterType.Name -eq 'IAsyncOperation`1' })[0]
    $task = $as.MakeGenericMethod([System.Collections.Generic.IReadOnlyList[Windows.Devices.Radios.Radio]]).Invoke($null, @([Windows.Devices.Radios.Radio]::GetRadiosAsync()))
    if ($task.Wait(10000)) { foreach ($r in $task.Result) { Log ("radio switch: {0} {1} = {2}" -f $r.Kind, $r.Name, $r.State) } } else { Log 'radio switch: no answer in 10 s' }
  } catch { Log "radio switch: $($_.Exception.Message)" }
  $bt = Get-ItemProperty 'HKLM:\SYSTEM\CurrentControlSet\Services\switchbt\Parameters' -ErrorAction SilentlyContinue
  if ($bt) { Log ("switchbt: Result={0} address set={1}" -f $bt.Result, [bool]$bt.BdAddr) }
  foreach ($d in @(Get-PnpDevice -ErrorAction SilentlyContinue | Where-Object { $_.Class -eq 'Bluetooth' -or $_.InstanceId -match 'BTHX|NVDA.*BT|^BTH' })) {
    Log ("bt pnp: {0} [{1}] present={2} status={3} problem={4} service={5}" -f $d.FriendlyName, ($d.InstanceId -replace '(?<![0-9A-F])([0-9A-F]{6})[0-9A-F]{4}([0-9A-F]{2})(?![0-9A-F])', '$1xxxx$2'), $d.Present, $d.Status, $d.Problem, $d.Service)
  }
  if ($env:SWJOY_FULL -eq '1') { foreach ($x in $bt.PSObject.Properties) { if ($x.Name -notmatch '^PS|Addr|Suffix' -and ($x.Value -is [int] -or $x.Value -is [string])) { Log ("  bt {0} = {1}" -f $x.Name, $x.Value) } } }
  $macs = @{}
  foreach ($s in 'L', 'R') {
    $hi = U32 $p."$($s)_MacHigh"; $lo = U32 $p."$($s)_MacLow"
    if ($hi -ne 0) { $macs[('{0:x6}{1:x6}' -f $hi, $lo)] = $s }
  }
  $root = 'HKLM:\SYSTEM\CurrentControlSet\Services\BTHPORT\Parameters\Devices'
  $n = 0
  foreach ($k in @(Get-ChildItem $root -ErrorAction SilentlyContinue)) {
    $mac = $k.PSChildName
    $name = $k.GetValue('Name'); if ($name -is [byte[]]) { $name = [Text.Encoding]::UTF8.GetString($name).Trim([char]0) }
    $side = $macs[$mac.ToLower()]
    if (-not $side -and "$name" -notlike '*Joy-Con*') { continue }
    $n++
    Log ("bluetooth device {0}xxxx{1} rail side={2} name={3}" -f $mac.Substring(0, 6), $mac.Substring(10), $side, $name)
    if ($env:SWJOY_FULL -ne '1') { continue }
    foreach ($q in @($k) + @(Get-ChildItem $k.PSPath -Recurse -ErrorAction SilentlyContinue)) {
      $sub = $q.Name.Substring($k.Name.Length)
      foreach ($v in $q.GetValueNames()) {
        $x = $q.GetValue($v); $t = $q.GetValueKind($v)
        $show = if ($x -is [byte[]]) { "$($x.Count) bytes" } elseif ($x -is [int] -or $x -is [long]) { '0x{0:X}' -f $x } else { "$x" }
        Log ("   {0}\{1} {2} {3}" -f $sub, $v, $t, $show)
      }
    }
  }
  if ($n -eq 0) { Log 'bluetooth: no Joy-Con is registered in Windows' }
  foreach ($d in @(Get-PnpDevice -PresentOnly -ErrorAction SilentlyContinue | Where-Object { $_.InstanceId -like 'BTHENUM\DEV_*' -and $_.FriendlyName -like '*Joy-Con*' })) {
    $c = (Get-PnpDeviceProperty -InstanceId $d.InstanceId -KeyName '{83DA6326-97A6-4088-9453-A1923F573B29} 15' -ErrorAction SilentlyContinue).Data
    Log ("wireless link now: {0} connected={1}" -f $d.FriendlyName, $c)
  }
  foreach ($d in @(Get-CimInstance Win32_PnPEntity -ErrorAction SilentlyContinue | Where-Object { $_.PNPDeviceID -like 'BTHENUM\*' -and ($_.PNPDeviceID -like '*057E*' -or $_.Name -like '*Joy-Con*') })) {
    Log ("bluetooth pnp: {0} [{1}] status={2} problem={3} service={4}" -f $d.Name, ($d.PNPDeviceID -replace '(?<![0-9A-F-])([0-9A-F]{6})[0-9A-F]{4}([0-9A-F]{2})(?![0-9A-F])', '$1xxxx$2'), $d.Status, $d.ConfigManagerErrorCode, $d.Service)
  }
}

# Save: what Windows made of a Joy-Con paired by hand (BTHPORT Devices, no keys) becomes the pattern for Link.
# Link: that pattern under the Joy-Con's own address + its key (the driver writes that) + a new start of the radio.
$Tpl = 'C:\ProgramData\SwitchWOA\joycon-bluetooth.reg'
$BtDevices = 'HKLM\SYSTEM\CurrentControlSet\Services\BTHPORT\Parameters\Devices'
$Reg = Join-Path $Sys 'reg.exe'
function Get-RailMac([string]$s) {
  $p = Get-ItemProperty $Key -ErrorAction SilentlyContinue
  $hi = U32 $p."$($s)_MacHigh"; $lo = U32 $p."$($s)_MacLow"
  if ($hi -eq 0) { return $null }
  return ('{0:x6}{1:x6}' -f $hi, $lo)
}
function Save-Pattern {
  $m = Get-RailMac 'R'
  if (-not $m -or -not (Test-Path "Registry::HKEY_LOCAL_MACHINE\SYSTEM\CurrentControlSet\Services\BTHPORT\Parameters\Devices\$m")) { Log 'Save: the right Joy-Con is not paired in Windows'; return }
  New-Item -ItemType Directory -Force -Path (Split-Path $Tpl) | Out-Null
  (& $Reg export "$BtDevices\$m" $Tpl /y 2>&1) | ForEach-Object { Log "  $_" }
  $t = [IO.File]::ReadAllText($Tpl)
  [IO.File]::WriteAllText($Tpl, $t.Replace($m, '@MAC@'), [Text.Encoding]::Unicode)
  Log ("Save: pattern of {0} bytes, address found {1} times" -f $t.Length, ([regex]::Matches($t, $m).Count))
}
# Pair: the right Joy-Con is told over the rail to pair with this Windows (its old pairing is replaced), then Link.
function Copy-Pattern {   # no key and no address inside
  $to = '\\Desktop-9q9mn0v\d\SwitchShare\gpu\joy\pattern.reg'
  try { Copy-Item $Tpl $to -Force -ErrorAction Stop; Log 'Save: pattern copied to the share' } catch { Log "Save: copy $($_.Exception.Message)" }
}
function Invoke-Pair {
  if (-not (Test-Path $Tpl)) { Log 'Pair: no pattern, run Save first'; return }
  # just attached after wireless use it drops a few times first: wait for 8 s in a row
  $ok = 0; for ($i = 0; $i -lt 45 -and $ok -lt 8; $i++) { Start-Sleep -Seconds 1; $p = Get-ItemProperty $Key; if ($p.R_Connected -eq 1) { $ok++ } else { $ok = 0 } }
  if ($ok -lt 8) { Log 'Pair: the right Joy-Con is not connected on the rail'; return }
  Set-ItemProperty $Key -Name R_PairStatus -Value 0 -Type DWord
  Set-ItemProperty $Key -Name R_LinkStatus -Value 0 -Type DWord
  Set-ItemProperty $Key -Name Pair -Value 2 -Type DWord
  for ($i = 0; $i -lt 15; $i++) { Start-Sleep -Seconds 1; $p = Get-ItemProperty $Key; if ($p.Pair -eq 0 -and $p.R_PairStatus -ne 0) { break } }
  Log ("Pair: result=0x{0:X} (1 done, 2 no radio address, 10n no answer to step n)" -f (U32 $p.R_PairStatus))
  if ($p.R_PairStatus -ne 1) { return }
  Invoke-Link $true
}
function Invoke-Link([bool]$Paired) {
  if (-not (Test-Path $Tpl)) { Log 'Link: no pattern, run Save first'; return }
  $m = Get-RailMac 'R'
  if (-not $m) { Log 'Link: the right Joy-Con was not seen on the rail'; return }
  # Windows keeps a rest of the entry after a removal; the driver itself refuses when Windows still has a key (result 2).
  if (-not $Paired) {
  Set-ItemProperty $Key -Name R_LinkStatus -Value 0 -Type DWord
  Set-ItemProperty $Key -Name Link -Value 2 -Type DWord
  }
  for ($i = 0; $i -lt 30; $i++) { Start-Sleep -Seconds 1; $p = Get-ItemProperty $Key; if ($i -ge 3 -and $p.Link -eq 0 -and $p.R_LinkStatus -ne 0) { break } }
  Log ("Link: key check={0} (1 none, 2 same, 3 same reversed, 4 different) result=0x{1:X} (1 stored, 2 there already) connected={2} sleeps={3}" -f $p.R_KeyCheck, (U32 $p.R_LinkStatus), $p.R_Connected, $p.R_Sleeps)
  if ($p.R_LinkStatus -ne 1 -and -not ($p.R_LinkStatus -eq 2 -and ($p.R_KeyCheck -eq 2 -or $p.R_KeyCheck -eq 3))) { Log 'Link: the key was not stored; stopped before the rest'; return }
  $f = Join-Path $env:TEMP 'joycon-link.reg'
  [IO.File]::WriteAllText($f, [IO.File]::ReadAllText($Tpl).Replace('@MAC@', $m), [Text.Encoding]::Unicode)
  (& $Reg import $f 2>&1) | ForEach-Object { Log "  $_" }
  Remove-Item $f -ErrorAction SilentlyContinue
  (& $Pnputil /restart-device 'SWOA\BTH_UART_H4\0' 2>&1) | ForEach-Object { Log "  $_" }
  for ($i = 0; $i -lt 30; $i++) {
    if (@(Get-PnpDevice -PresentOnly -ErrorAction SilentlyContinue | Where-Object { $_.InstanceId -like 'BTHENUM\{00001124*057E*' }).Count) { break }
    Start-Sleep -Seconds 1
  }
  Start-Sleep -Seconds 3
  Start-HidPart
  Set-ItemProperty $Key -Name Link -Value 2 -Type DWord     # result 2: the key is still there; 1: it had been deleted (and is stored again)
  Start-Sleep -Seconds 4
  $p = Get-ItemProperty $Key
  Log ("Link: key after the start: check={0} result=0x{1:X} (2 = still there, 1 = had been deleted)" -f $p.R_KeyCheck, (U32 $p.R_LinkStatus))
  Show-HidError
  Show-Bluetooth
}

# The service records (HID report descriptor) again, then a new start of the HID part only.
function Start-HidPart {
  $m = Get-RailMac 'R'
  if (-not $m -or -not (Test-Path $Tpl)) { Log 'HidStart: no Joy-Con or no pattern'; return }
  $t = [IO.File]::ReadAllText($Tpl).Replace('@MAC@', $m)
  $parts = @($t -split '(?m)^(?=\[)' | Where-Object { $_ -match '^\[[^\]]*CachedServices\]' })
  Log ("HidStart: {0} cached parts in the pattern" -f $parts.Count)
  if ($parts.Count -eq 0) { return }
  $f = Join-Path $env:TEMP 'joycon-cached.reg'
  [IO.File]::WriteAllText($f, "Windows Registry Editor Version 5.00`r`n`r`n" + ($parts -join ''), [Text.Encoding]::Unicode)
  (& $Reg import $f 2>&1) | ForEach-Object { Log "  $_" }
  Log "  reg exit=$LASTEXITCODE"
  Remove-Item $f -ErrorAction SilentlyContinue
  $pk = "HKLM:\SYSTEM\CurrentControlSet\Services\BTHPORT\Parameters\Devices\$m"
  $count = { (@('CachedServices', 'DynamicCachedServices') | ForEach-Object { $q = Get-Item "$pk\$_" -ErrorAction SilentlyContinue; "$_=$(if ($q) { $q.ValueCount } else { 'none' })" }) -join ' ' }
  Log ("HidStart: after the import {0}" -f (& $count))
  # HidBth makes the very first connection itself and deletes the pairing when that fails (event 4). A device it has
  # been connected to before (VirtuallyCabled, ConnectionAuthenticated) may be away: it waits for the Joy-Con to call.
  $nodes = @(Get-PnpDevice -PresentOnly -ErrorAction SilentlyContinue | Where-Object { $_.InstanceId -like 'BTHENUM\{00001124*057E*' })
  if ($nodes.Count -ne 1) { Log ("HidStart: {0} HID parts found, 1 expected; stopped" -f $nodes.Count); return }
  $hw = "Registry::HKEY_LOCAL_MACHINE\SYSTEM\CurrentControlSet\Enum\$($nodes[0].InstanceId)\Device Parameters"
  foreach ($n in 'VirtuallyCabled', 'ConnectionAuthenticated') {
    try { Set-ItemProperty -LiteralPath $hw -Name $n -Value 1 -Type DWord -ErrorAction Stop } catch { Log "HidStart: $n $($_.Exception.Message); stopped before the start"; return }
  }
  (& $Pnputil /restart-device $nodes[0].InstanceId 2>&1) | Out-Null
  Log "  restart exit=$LASTEXITCODE"
  Start-Sleep -Seconds 5
  Log ("HidStart: after the start {0}" -f (& $count))
}

# Opcodes and event codes between Windows and the radio while a button is pressed (no contents, so no keys).
function Watch-Bluetooth {
  $k = 'HKLM:\SYSTEM\CurrentControlSet\Services\switchbt\Parameters'; $last = ''; $t0 = Get-Date
  $dev = @(Get-PnpDevice -PresentOnly -ErrorAction SilentlyContinue | Where-Object { $_.InstanceId -like 'BTHENUM\DEV_*' -and $_.FriendlyName -like '*Joy-Con*' })[0]
  while (((Get-Date) - $t0).TotalSeconds -lt $Seconds) {
    $b = Get-ItemProperty $k
    $now = "cmds=$($b.CmdsOut) events=$($b.EventsIn) acl=$($b.AclIn)/$($b.AclOut) C[$($b.LastCommands)] E[$($b.LastEvents)]"
    if ($now -ne $last) { Log ("bt {0:HH:mm:ss.f} {1}" -f (Get-Date), $now); $last = $now }
    Start-Sleep -Milliseconds 400
  }
  if ($dev) { Log ("wireless link now: connected={0}" -f (Get-PnpDeviceProperty -InstanceId $dev.InstanceId -KeyName '{83DA6326-97A6-4088-9453-A1923F573B29} 15' -ErrorAction SilentlyContinue).Data) }
}
# Rail and wireless side by side, twice a second: which goes away first.
function Watch-Both {
  Add-Type -TypeDefinition @'
using System; using System.Runtime.InteropServices;
public static class BtNow {
  [StructLayout(LayoutKind.Sequential)] struct S { public int Size, A, R, U, C, I; public byte T; public IntPtr H; }
  [StructLayout(LayoutKind.Sequential, CharSet = CharSet.Unicode)] struct D { public int Size; public ulong Addr; public uint Class; public int C, R, A; public long a, b, c, d; [MarshalAs(UnmanagedType.ByValTStr, SizeConst = 248)] public string Name; }
  [DllImport("bthprops.cpl", CharSet = CharSet.Unicode)] static extern IntPtr BluetoothFindFirstDevice(ref S s, ref D d);
  [DllImport("bthprops.cpl", CharSet = CharSet.Unicode)] static extern bool BluetoothFindNextDevice(IntPtr h, ref D d);
  [DllImport("bthprops.cpl")] static extern bool BluetoothFindDeviceClose(IntPtr h);
  public static string Get() { var s = new S { Size = Marshal.SizeOf(typeof(S)), C = 1 }; var d = new D { Size = Marshal.SizeOf(typeof(D)) }; string r = ""; IntPtr h = BluetoothFindFirstDevice(ref s, ref d); if (h == IntPtr.Zero) return "-";
    do { if (d.C != 0) r += d.Name + ";"; d.Size = Marshal.SizeOf(typeof(D)); } while (BluetoothFindNextDevice(h, ref d)); BluetoothFindDeviceClose(h); return r; }
}
'@
  $last = ''; $end = (Get-Date).AddSeconds([math]::Min($Seconds, 60))
  while ((Get-Date) -lt $end) {
    $p = Get-ItemProperty $Key
    $now = "R det={0} con={1} state={2} inits={3} sleeps={4} attaches={5} lastCmd={6:X} | L con={7} inits={8} | wireless {9}" -f $p.R_Detected, $p.R_Connected, $p.R_State, $p.R_Inits, $p.R_Sleeps, $p.R_Attaches, (U32 $p.R_LastCmd), $p.L_Connected, $p.L_Inits, [BtNow]::Get()
    if ($now -ne $last) { Log ("{0:HH:mm:ss.f} {1}" -f (Get-Date), $now); $last = $now }
    Start-Sleep -Milliseconds 400
  }
}

# Why the HID part of the wireless Joy-Con does not start (names, sizes and small numbers; no keys).
function Show-HidError {
  foreach ($d in @(Get-PnpDevice -ErrorAction SilentlyContinue | Where-Object { $_.InstanceId -like 'BTHENUM\{00001124*057E*' })) {
    foreach ($k in 'DEVPKEY_Device_ProblemCode', 'DEVPKEY_Device_ProblemStatus', 'DEVPKEY_Device_DriverInfPath', 'DEVPKEY_Device_DriverInfSection', 'DEVPKEY_Device_Stack', 'DEVPKEY_Device_InstallDate', 'DEVPKEY_Device_LastArrivalDate') {
      $v = (Get-PnpDeviceProperty -InstanceId $d.InstanceId -KeyName $k -ErrorAction SilentlyContinue).Data
      if ($k -like '*ProblemStatus' -and $null -ne $v) { $v = '0x{0:X8}' -f (U32 $v) }
      Log ("hid: {0} = {1}" -f $k.Substring(15), ($v -join ' | '))
    }
    $r = "Registry::HKEY_LOCAL_MACHINE\SYSTEM\CurrentControlSet\Enum\$($d.InstanceId)"
    foreach ($q in @(Get-ChildItem $r -Recurse -ErrorAction SilentlyContinue)) { foreach ($v in $q.GetValueNames()) { $x = $q.GetValue($v); Log ("hid key: {0}\{1} = {2}" -f $q.PSChildName, $v, $(if ($x -is [byte[]]) { "$($x.Count) bytes" } else { "$x" })) } }
  }
  foreach ($q in @(Get-ChildItem 'HKLM:\SYSTEM\CurrentControlSet\Services\HidBth' -Recurse -ErrorAction SilentlyContinue)) { Log ("HidBth key: {0} values={1}" -f ($q.Name -replace '.*\\HidBth', '' -replace '([0-9a-fA-F]{6})[0-9a-fA-F]{4}([0-9a-fA-F]{2})', '$1xxxx$2'), (($q.GetValueNames()) -join ',')) }
  $m = Get-RailMac 'R'
  $pk = "HKLM:\SYSTEM\CurrentControlSet\Services\BTHPORT\Parameters\Devices\$m"
  foreach ($q in @(Get-ChildItem $pk -Recurse -ErrorAction SilentlyContinue)) { foreach ($v in $q.GetValueNames()) { $x = $q.GetValue($v); if ($q.PSChildName -match 'Cached' -or $v -match 'Paired|Flags|Req|Cap') { Log ("bthport: {0}\{1} = {2}" -f $q.PSChildName, $v, $(if ($x -is [byte[]]) { "$($x.Count) bytes" } else { "$x" })) } } }
  Get-WinEvent -FilterHashtable @{ LogName = 'System'; StartTime = (Get-Date).AddMinutes(-15) } -ErrorAction SilentlyContinue | Where-Object { $_.ProviderName -match 'bth|hid|UserPnp|Kernel-PnP' } | Select-Object -First 12 | ForEach-Object { $msg = ("$($_.Message)" -replace '\s+', ' '); Log ("event {0:HH:mm:ss} {1} {2}: {3}" -f $_.TimeCreated, $_.ProviderName, $_.Id, $msg.Substring(0, [math]::Min(200, $msg.Length))) }
}

# What happened to the pairings in Windows: events with times, the keys that exist, the HID parts. Addresses in part only.
function Show-Trace {
  $hide = { param($t) [regex]::Replace([string]$t, '(?i)\b([0-9a-f]{2}:?[0-9a-f]{2}:?[0-9a-f]{2}):?[0-9a-f]{2}:?[0-9a-f]{2}:?([0-9a-f]{2})\b', '$1xxxx$2') }
  $since = (Get-Date).AddMinutes(-40)
  $ev = @(Get-WinEvent -FilterHashtable @{ LogName = 'System'; StartTime = $since } -ErrorAction SilentlyContinue | Where-Object { $_.ProviderName -match 'Bth|Bluetooth|switchjoy|switchbt|HidBth' -or ($_.Id -in 7000, 7009, 7023, 7031, 7034, 7045, 20001, 20003) } | Sort-Object TimeCreated)
  foreach ($l in @(Get-Content (Join-Path $env:ProgramData 'SwitchWOA\joycon-service.log') -Tail 40 -ErrorAction SilentlyContinue)) { Log "svc $l" }
  foreach ($e in $ev) { Log ("ev {0:HH:mm:ss.fff} {1} {2} | {3}" -f $e.TimeCreated, $e.ProviderName, $e.Id, (& $hide ((@($e.Properties | ForEach-Object { if ($_.Value -is [byte[]]) { 'bytes' } else { $_.Value } }) -join ' ; ')))) }
  $k = 'HKLM:\SYSTEM\CurrentControlSet\Services\BTHPORT\Parameters'
  foreach ($r in @(Get-ChildItem "$k\Keys" -ErrorAction SilentlyContinue)) { Log ("keys: radio {0}: {1}" -f (& $hide $r.PSChildName), (@($r.GetValueNames() | ForEach-Object { & $hide $_ }) -join ', ')) }
  foreach ($d in @(Get-ChildItem "$k\Devices" -ErrorAction SilentlyContinue)) { $q = Get-ItemProperty $d.PSPath; $n = if ($q.Name) { [Text.Encoding]::UTF8.GetString($q.Name).Trim([char]0) } else { '' }; Log ("notes: {0} '{1}' subkeys: {2}" -f (& $hide $d.PSChildName), $n, (@($d.GetSubKeyNames() | ForEach-Object { & $hide ($_ -replace 'ServicesFor', 'ServicesFor ') }) -join ', ')) }
  foreach ($d in @(Get-PnpDevice -ErrorAction SilentlyContinue | Where-Object { $_.InstanceId -like 'BTHENUM\*057E*' })) {
    $h = Get-ItemProperty -LiteralPath "Registry::HKEY_LOCAL_MACHINE\SYSTEM\CurrentControlSet\Enum\$($d.InstanceId)\Device Parameters" -ErrorAction SilentlyContinue
    Log ("node: {0} present={1} status={2}" -f (& $hide ($d.InstanceId -replace '&0&([0-9A-F]{12})_', '&0& $1 _')), $d.Present, $d.Status)
    if ($h) { Log ("   " + (@($h.PSObject.Properties | Where-Object { $_.Name -notlike 'PS*' } | ForEach-Object { "$($_.Name)=$(if ($_.Value -is [byte[]]) { 'bytes' + $_.Value.Length } else { $_.Value })" }) -join ' ')) }
  }
}
function Show-Auto {
  $s = Get-Service switchjoysvc -ErrorAction SilentlyContinue
  $q = Get-ItemProperty 'HKLM:\SOFTWARE\SwitchWOA\JoyCon' -ErrorAction SilentlyContinue
  $a = (Get-ItemProperty $Key -ErrorAction SilentlyContinue).AutoPair
  Log ("auto: service={0} AutoPair={1} version=0x{2:X} Busy={3} Seq={4} Step={5} LastError={6} pending L={7} R={8}" -f $(if ($s) { $s.Status } else { 'none' }), $(if ($null -eq $a) { 'default (on)' } else { $a }), (U32 $q.ServiceVersion), $q.Busy, $q.Seq, $q.Step, $q.LastError, $q.L_Pending, $q.R_Pending)
  $c = Get-ItemProperty $Key -ErrorAction SilentlyContinue
  Log ('colors: L body={0:X6} buttons={1:X6}  R body={2:X6} buttons={3:X6}' -f (U32 $c.L_ColorBody), (U32 $c.L_ColorButtons), (U32 $c.R_ColorBody), (U32 $c.R_ColorButtons))
  foreach ($x in 'L', 'R') { Log ('{0} wireless: connected={1} battery={2} packets={3} starts={4} calibration={5} buttons seen={6:X6} stick={7} min={8} max={9}' -f $x, $c."${x}_AirConnected", $c."${x}_AirBattery", $c."${x}_AirPackets", $c."${x}_AirStarts", $c."${x}_AirCalStep", (U32 $c."${x}_AirButtonsSeen"), (Pair $c."${x}_AirStick"), (Pair $c."${x}_AirStickMin"), (Pair $c."${x}_AirStickMax")) }
  $names = @{ 1 = 'registering'; 2 = 'registered'; 3 = 'failed' }
  if ($q.Seq) { Log ("auto events (oldest first): " + (@(for ($n = [math]::Max(0, $q.Seq - 8); $n -lt $q.Seq; $n++) { $e = [int]$q."Event$($n % 8)"; "$(if ($e -band 256) { 'R' } else { 'L' }) $($names[$e -band 255])" }) -join ', ')) }
}
function Restart-Rails {
  foreach ($d in @(Get-CimInstance Win32_PnPEntity -ErrorAction SilentlyContinue | Where-Object { $_.PNPDeviceID -like 'ACPI\NVDA0100*' })) {
    (& $Pnputil /restart-device $d.PNPDeviceID 2>&1) | ForEach-Object { Log "  $_" }
  }
}

Log ''
Log "=== Joy $Mode  $(Get-Date -Format 'yyyy-MM-dd HH:mm:ss')"
switch ($Mode) {
  'Install' {
    # the running service would keep the old file until the next restart of Windows
    # SwitchCenter reads the controllers all the time: with it open the driver changes at the next restart only (3010)
    $sc = [string](Get-CimInstance Win32_Process -Filter "Name='SwitchCenter.exe'" -ErrorAction SilentlyContinue | Select-Object -First 1).ExecutablePath
    Get-Process SwitchCenter -ErrorAction SilentlyContinue | Stop-Process -Force
    Stop-Service switchjoysvc -ErrorAction SilentlyContinue
    (& $Pnputil /add-driver (Join-Path $Here 'switchjoy.inf') /install 2>&1) | ForEach-Object { Log "  $_" }
    Log "  pnputil exit=$LASTEXITCODE"
    Start-Service switchjoysvc -ErrorAction SilentlyContinue
    if ($sc) { Start-Process (Join-Path $env:windir 'explorer.exe') ('"{0}"' -f $sc) }      # as the normal user
    Start-Sleep -Seconds 8
    Show-Status
    Show-Pairing
    Show-Auto
  }
  'Status' { Show-Status; Show-Pairing; Show-Auto; Show-Bluetooth }
  'Trace' { Show-Auto; Show-Trace }
  'Idle' {   # -Seconds until an unused wireless Joy-Con is turned off, for tests; 0 = the usual 5 minutes
    if ($Seconds -eq 0) { Remove-ItemProperty -Path $Key -Name WirelessIdleSec -ErrorAction SilentlyContinue } else { Set-ItemProperty -Path $Key -Name WirelessIdleSec -Value $Seconds -Type DWord }
    Log ('idle limit: {0}' -f $(if ($Seconds) { "$Seconds s" } else { 'default (300 s)' }))
  }
  'Save' { Save-Pattern; Copy-Pattern }
  'BtWatch' { Watch-Both }
  'BtRestart' { (& $Pnputil /restart-device 'SWOA\BTH_UART_H4\0' 2>&1) | Out-Null; Log "radio restart exit=$LASTEXITCODE"; Watch-Bluetooth; Show-HidError }
  'Pair' { Invoke-Pair; Show-Pairing }
  'HidStart' { Start-HidPart; Show-HidError; Show-Bluetooth }
  'HidError' { Show-HidError; Show-Bluetooth }
  'Link' { Invoke-Link; Show-Pairing }
  'Watch' {
    Write-Host 'The record is written once a second: hold each button for a second.'
    for ($i = 0; $i -lt $Seconds; $i++) {
      $p = Get-ItemProperty $Key -ErrorAction SilentlyContinue
      if ($p) { Write-Host ('{0}  L {1} 0x{2:X6} {3,-9}  R {4} 0x{5:X6} {6,-9}' -f (Get-Date -Format 'HH:mm:ss'), $p.L_Connected, (U32 $p.L_Buttons), (Pair $p.L_Stick), $p.R_Connected, (U32 $p.R_Buttons), (Pair $p.R_Stick)) }
      Start-Sleep -Seconds 1
    }
    Show-Status
  }
  'Test' {
    Add-Type -TypeDefinition @'
using System; using System.Runtime.InteropServices;
public static class SwJoy {
  [StructLayout(LayoutKind.Sequential)] public struct INFO { public uint Size, Flags, X, Y, Z, R, U, V, Buttons, Number, Pov, R1, R2; }
  [StructLayout(LayoutKind.Sequential, CharSet = CharSet.Unicode)] public struct CAPS {
    public ushort Mid, Pid; [MarshalAs(UnmanagedType.ByValTStr, SizeConst = 32)] public string Name;
    public uint Xmin, Xmax, Ymin, Ymax, Zmin, Zmax, NumButtons, PeriodMin, PeriodMax, Rmin, Rmax, Umin, Umax, Vmin, Vmax, Caps, MaxAxes, NumAxes, MaxButtons;
    [MarshalAs(UnmanagedType.ByValTStr, SizeConst = 32)] public string Key; [MarshalAs(UnmanagedType.ByValTStr, SizeConst = 260)] public string Vxd; }
  [DllImport("winmm.dll")] public static extern uint joyGetPosEx(uint id, ref INFO info);
  [DllImport("winmm.dll", CharSet = CharSet.Unicode)] public static extern uint joyGetDevCapsW(UIntPtr id, ref CAPS caps, uint size);
}
'@
    $id = -1
    for ($i = 0; $i -lt 16; $i++) {
      $c = New-Object SwJoy+CAPS
      if ([SwJoy]::joyGetDevCapsW([UIntPtr][uint32]$i, [ref]$c, [uint32][Runtime.InteropServices.Marshal]::SizeOf($c)) -eq 0) {
        $n = New-Object SwJoy+INFO; $n.Size = 52; $n.Flags = 0xFF
        $r = [SwJoy]::joyGetPosEx($i, [ref]$n)
        Log ('winmm {0}: {1:X4}:{2:X4} "{3}" buttons={4} axes={5} read={6}' -f $i, $c.Mid, $c.Pid, $c.Name, $c.NumButtons, $c.NumAxes, $r)
        if ($r -eq 0 -and $id -lt 0) { $id = $i }
      }
    }
    if ($id -lt 0) { Log 'winmm: no gamepad answers' } else {
      $seen = [uint32]0; $povs = @{}; $lo = @(65535) * 6; $hi = @(0) * 6; $changes = 0; $last = ''
      $end = (Get-Date).AddSeconds($Seconds)
      while ((Get-Date) -lt $end) {
        $n = New-Object SwJoy+INFO; $n.Size = 52; $n.Flags = 0xFF
        if ([SwJoy]::joyGetPosEx($id, [ref]$n) -eq 0) {
          $seen = $seen -bor $n.Buttons; $povs[[string]$n.Pov] = 1
          $a = @($n.X, $n.Y, $n.Z, $n.R, $n.U, $n.V)
          for ($k = 0; $k -lt 6; $k++) { if ($a[$k] -lt $lo[$k]) { $lo[$k] = $a[$k] }; if ($a[$k] -gt $hi[$k]) { $hi[$k] = $a[$k] } }
          $now = "$($a -join ' ') $($n.Buttons) $($n.Pov)"
          if ($now -ne $last) { $changes++; $last = $now }
        }
        Start-Sleep -Milliseconds 20
      }
      Log ('winmm seen: buttons=0x{0:X4} pov={1} changes={2}' -f $seen, (($povs.Keys | Sort-Object) -join ','), $changes)
      Log ('winmm axes X Y Z R U V: min {0}  max {1}' -f ($lo -join ' '), ($hi -join ' '))
    }
    Show-Status
  }
  'HoldTest' {
    Add-Type -TypeDefinition @'
using System; using System.Runtime.InteropServices;
public static class SwH {
  [StructLayout(LayoutKind.Sequential)] public struct STATE { public uint Packet; public ushort Buttons; public byte Lt, Rt; public short Lx, Ly, Rx, Ry; public uint R; }
  [DllImport("xinput1_4.dll", EntryPoint = "#100")] public static extern uint GetStateEx(uint i, out STATE s);
}
'@
    $id = -1; $x = New-Object SwH+STATE
    for ($i = 0; $i -lt 4; $i++) { if ([SwH]::GetStateEx($i, [ref]$x) -eq 0) { $id = $i; break } }
    if ($id -lt 0) { Log 'hold: no controller'; break }
    $p = Get-ItemProperty $Key; Log ('hold: before: holds={0} blocked={1}' -f $p.Holds, $p.HoldBlocked)
    $sw = [Diagnostics.Stopwatch]::StartNew(); $last = ''; $lines = 0; $next = 0; $hold = -1
    while ($sw.Elapsed.TotalSeconds -lt $Seconds -and $lines -lt 150) {
      if ([SwH]::GetStateEx($id, [ref]$x) -eq 0) {
        $sticks = ''
        foreach ($a in @(@('LX', $x.Lx), @('LY', $x.Ly), @('RX', $x.Rx), @('RY', $x.Ry))) { if ([math]::Abs([int]$a[1]) -gt 16000) { $sticks += ' ' + $a[0] } }
        $now = '0x{0:X4} {1}/{2}{3}' -f $x.Buttons, $x.Lt, $x.Rt, $sticks
      } else { $now = 'none' }
      if ($now -ne $last) { Log ('hold {0,6} ms: game sees {1}' -f $sw.ElapsedMilliseconds, $now); $last = $now; $lines++ }
      if ($sw.ElapsedMilliseconds -ge $next) {
        $next = $sw.ElapsedMilliseconds + 500; $h = (Get-ItemProperty $Key -Name Hold -ErrorAction SilentlyContinue).Hold
        if ($h -ne $hold) { $hold = $h; Log ('hold {0,6} ms: driver record Hold={1}' -f $sw.ElapsedMilliseconds, $h); $lines++ }
      }
      Start-Sleep -Milliseconds 15
    }
    Start-Sleep -Seconds 2
    $p = Get-ItemProperty $Key; Log ('hold: after: holds={0} blocked={1} state={2}' -f $p.Holds, $p.HoldBlocked, $p.Hold)
  }
  'XTest' {
    Add-Type -TypeDefinition @'
using System; using System.Runtime.InteropServices;
public static class SwX {
  [StructLayout(LayoutKind.Sequential)] public struct STATE { public uint Packet; public ushort Buttons; public byte Lt, Rt; public short Lx, Ly, Rx, Ry; }
  [StructLayout(LayoutKind.Sequential)] public struct CAPS { public byte Type, SubType; public ushort Flags; public ushort Buttons; public byte Lt, Rt; public short Lx, Ly, Rx, Ry; public ushort Left, Right; }
  [DllImport("xinput1_4.dll")] public static extern uint XInputGetState(uint i, ref STATE s);
  [DllImport("xinput1_4.dll", EntryPoint = "#100")] public static extern uint GetStateEx(uint i, ref STATE s);
  [StructLayout(LayoutKind.Sequential)] public struct VIB { public ushort Left, Right; }
  [DllImport("xinput1_4.dll")] public static extern uint XInputSetState(uint i, ref VIB v);
  [DllImport("xinput1_4.dll")] public static extern uint XInputGetCapabilities(uint i, uint f, ref CAPS c);
  [DllImport("xinput1_4.dll")] public static extern uint XInputGetBatteryInformation(uint i, byte t, byte[] b);
}
'@
    $id = -1
    for ($i = 0; $i -lt 4; $i++) {
      $x = New-Object SwX+STATE
      $r = [SwX]::XInputGetState($i, [ref]$x)
      if ($r -eq 0) {
        $c = New-Object SwX+CAPS; $cr = [SwX]::XInputGetCapabilities($i, 0, [ref]$c)
        $b = New-Object byte[] 2; $br = [SwX]::XInputGetBatteryInformation($i, 0, $b)
        Log ('xinput {0}: connected; caps={1} type={2} sub={3} buttons=0x{4:X4}; battery={5} type={6} level={7}' -f $i, $cr, $c.Type, $c.SubType, $c.Buttons, $br, $b[0], $b[1])
        if ($id -lt 0) { $id = $i }
      } else { Log ('xinput {0}: {1}' -f $i, $r) }
    }
    if ($id -ge 0) {
      $seen = 0; $lo = @(32767) * 6; $hi = @(-32768) * 6; $changes = 0; $last = [uint32]0; $fail = 0
      # Vibration: the bottom face button = low motor, the right one = high motor; a short one at the start.
      $v = New-Object SwX+VIB; $v.Left = 40000; $v.Right = 40000
      Log ('vibration: set={0}' -f [SwX]::XInputSetState($id, [ref]$v)); Start-Sleep -Milliseconds 500
      $v.Left = 0; $v.Right = 0; [void][SwX]::XInputSetState($id, [ref]$v); $vl = 0
      $end = (Get-Date).AddSeconds($Seconds)
      while ((Get-Date) -lt $end) {
        $x = New-Object SwX+STATE
        if ([SwX]::GetStateEx($id, [ref]$x) -eq 0) {
          $seen = $seen -bor $x.Buttons
          $vn = $x.Buttons -band 0x3000
          if ($vn -ne $vl) { $vl = $vn; $v.Left = $(if ($vn -band 0x1000) { 65535 } else { 0 }); $v.Right = $(if ($vn -band 0x2000) { 65535 } else { 0 }); [void][SwX]::XInputSetState($id, [ref]$v) }
          $a = @($x.Lt, $x.Rt, $x.Lx, $x.Ly, $x.Rx, $x.Ry)
          for ($k = 0; $k -lt 6; $k++) { if ($a[$k] -lt $lo[$k]) { $lo[$k] = $a[$k] }; if ($a[$k] -gt $hi[$k]) { $hi[$k] = $a[$k] } }
          if ($x.Packet -ne $last) { $changes++; $last = $x.Packet }
        } else { $fail++ }
        Start-Sleep -Milliseconds 20
      }
      $v.Left = 0; $v.Right = 0; [void][SwX]::XInputSetState($id, [ref]$v)
      Log ('xinput seen: buttons=0x{0:X4} (all = 0xF7FF) changes={1} failed={2}' -f $seen, $changes, $fail)
      Log ('xinput LT RT LX LY RX RY: min {0}  max {1}' -f ($lo -join ' '), ($hi -join ' '))
    }
    Show-Status
  }
  'Retry' {
    if (Test-Path $Key) {
      Set-ItemProperty -Path $Key -Name SafeMode -Value 0 -Type DWord
      Set-ItemProperty -Path $Key -Name BootPending -Value 0 -Type DWord
    }
    Restart-Rails
    Start-Sleep -Seconds 8
    Show-Status
    Show-Pairing
  }
  'Remove' {
    Stop-Service switchjoysvc -ErrorAction SilentlyContinue
    (& (Join-Path $Sys 'sc.exe') delete switchjoysvc 2>&1) | ForEach-Object { Log "  $_" }
    # By file name in the driver store: the text of pnputil depends on the Windows language.
    foreach ($f in @(Get-ChildItem (Join-Path $env:windir 'INF\oem*.inf') -ErrorAction SilentlyContinue)) {
      if (Select-String -Path $f.FullName -Pattern 'CatalogFile\s*=\s*switchjoy\.cat' -Quiet) {
        Log "  remove $($f.Name)"
        (& $Pnputil /delete-driver $f.Name /uninstall /force 2>&1) | ForEach-Object { Log "  $_" }
      }
    }
    Show-Status
  }
}
