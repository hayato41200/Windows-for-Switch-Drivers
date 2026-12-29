<#
.SYNOPSIS
  Build every driver and the control center, then make the files for one
  GitHub release:
    out\<Version>\SwitchDrivers-<Version>.zip      kits\Switch-* with the built .sys/.cat/.inf
    out\<Version>\SwitchCenter-<app>-arm64.zip     the control center (self-contained, win-arm64)
    out\<Version>\SwitchPatcher-<app>-x64.zip     the PC tool that patches a Switch SD (self-contained, win-x64)
    out\<Version>\manifest.json                    versions, hardware IDs, minimum UEFI, SHA-256
  Upload the three files to a release tagged drivers-<Version>, or pass -Publish
  to have the GitHub CLI (gh, logged in with `gh auth login`) create the release.
  The release notes start with release\notes\<Version>.md: what changed in this
  release (and what is planned). It must exist before a release is made.
  -PublishOnly publishes files that an earlier run already made.

  Needs (on the PC): LLVM, the WDK 10.0.19041 + 10.0.26100 headers, the .NET SDK,
  and the test-signing certificate in the certificate store (see tools\Build-Driver.ps1).

.EXAMPLE
  .\release\Make-Release.ps1 -Version 2026.10.26 -Publish
#>
param(
  [Parameter(Mandatory = $true)][ValidatePattern('^\d{4}\.\d{1,2}\.\d{1,2}(\.\d+)?$')][string]$Version,
  [switch]$Publish,
  [switch]$PublishOnly,
  [string]$Target,                # the commit or branch to tag (default: the repository's default branch)
  # The Switch UEFI built for hekate (bl33.bin from the UEFI repository's hekate build) and its
  # version (R419H). Attached as bl33-<UefiVersion>.bin; SwitchPatcher puts it on the ESP.
  [string]$HekateBl33,
  [ValidatePattern('^(R\d{3,4}[A-Z]?)?$')][string]$UefiVersion
)

$Repo = 'hayato41200/Windows-for-Switch-Drivers'

# What changed in this release: release\notes\<Version>.md, written by hand, required.
function Get-ChangeNotes {
  $f = Join-Path $PSScriptRoot "notes\$Version.md"
  if (-not (Test-Path $f)) { throw "Write what changed in this release in $f first (it goes at the top of the release notes)." }
  return (Get-Content $f -Raw -Encoding utf8).TrimEnd()
}

function Publish-Release([string]$dir) {
  $gh = (Get-Command gh -ErrorAction SilentlyContinue).Source
  if (-not $gh) { $gh = Join-Path $env:ProgramFiles 'GitHub CLI\gh.exe' }
  if (-not (Test-Path $gh)) { throw 'GitHub CLI (gh) not found. Install it with: winget install GitHub.cli' }
  & $gh auth status 2>&1 | Out-Null
  if ($LASTEXITCODE -ne 0) { throw 'gh is not logged in. Run: gh auth login' }
  $m = Get-Content (Join-Path $dir 'manifest.json') -Raw | ConvertFrom-Json
  # One channel only (no beta / pre-releases since 2026-11-20): every release is the one the
  # control center and SwitchPatcher offer, so say in the notes what was tested on hardware.
  if ((Get-ChangeNotes) -match '@@') { throw "release\notes\$Version.md still has an open place (@@...): write what was tested first." }
  $title = "Drivers $Version"
  $notes = @($title, '', (Get-ChangeNotes), '')
  $notes += '| Driver | Version | Device | Needs UEFI |', '|---|---|---|---|'
  $notes += @($m.drivers.items) + @($m.drivers.guarded | Where-Object { $_ }) | ForEach-Object { "| $($_.service) | $($_.version) | $($_.hwid) | $($_.minUefi) |" }
  $notes += '', "Control center: $($m.app.version) ($($m.app.file))"
  if ($m.patcher) { $notes += "SwitchPatcher (PC): $($m.patcher.version) ($($m.patcher.file))" }
  if ($m.uefi) { $notes += "UEFI for the hekate boot chain: $($m.uefi.version) ($($m.uefi.bl33.file)). SwitchPatcher puts it on the SD; bl31.bin is not included (use your own)." }
  $notes += '', 'SHA-256 values are in manifest.json.'
  $notes += '', 'Firmware is not included: USB (tegra21x_xusb_firmware), Wi-Fi (brcmfmac4356A3-pcie.bin/.txt), Bluetooth (BCM4356A3.hcd) and the GPU (nvidia/gm20b, only for GPU drawing) come from your own Switchroot Linux install (/lib/firmware, /lib/firmware/brcm). Add them with SwitchPatcher (Firmware folder) or, for Wi-Fi, Bluetooth and the GPU, the control center (Drivers > Firmware).'
  $notes += 'ファームウェアは入っていません。USB（tegra21x_xusb_firmware）、Wi-Fi（brcmfmac4356A3-pcie.bin/.txt）、Bluetooth（BCM4356A3.hcd）、GPU（nvidia/gm20b。GPU で描くときだけ）は、自分の Switchroot Linux のインストールファイル（/lib/firmware、/lib/firmware/brcm）から取り出して、SwitchPatcher の「ファームウェア」か、コントロールセンターの「ドライバー」タブ（Wi-Fi・BT・GPU）で入れてください。' 
  $notesFile = Join-Path $dir 'release-notes.md'
  $notes -join "`n" | Set-Content $notesFile -Encoding utf8
  $files = Get-ChildItem $dir -File | Where-Object { $_.Name -ne 'release-notes.md' } | ForEach-Object FullName
  $targetArg = @(if ($Target) { '--target', $Target })
  & $gh release create "drivers-$Version" @files --repo $Repo --title $title --notes-file $notesFile @targetArg
  if ($LASTEXITCODE -ne 0) { throw 'gh release create failed' }
}

if ($PublishOnly) {
  Publish-Release (Join-Path (Split-Path -Parent $PSScriptRoot) "out\$Version")
  return
}

$ErrorActionPreference = 'Stop'
$null = Get-ChangeNotes            # fail before building when the change notes are missing
$Root = Split-Path -Parent $PSScriptRoot
$Out = Join-Path $Root "out\$Version"
$Stage = Join-Path $Out 'stage'
if (Test-Path $Out) { throw "$Out already exists; use a new version." }
if ([bool]$HekateBl33 -ne [bool]$UefiVersion) { throw '-HekateBl33 and -UefiVersion go together.' }
if ($HekateBl33 -and -not (Test-Path $HekateBl33)) { throw "$HekateBl33 not found" }
New-Item -ItemType Directory -Force $Stage | Out-Null

$Spb = '$Kits\Include\10.0.19041.0\km\spb\1.0', '$Kits\Include\10.0.26100.0\shared'
# Dir, driver name, source, libraries, extra includes, kit folder, hardware ID, minimum UEFI,
# display names, and Boot = replaced at the next boot by the control center (other drivers sit on it).
# Guard = the installed version must not run at that boot (cannot be removed): hidden from control centers before 0.19.1
$Drivers = @(
  @{ Dir = 'Tegra210Gpio';      Name = 'tegra210gpio';  Src = 'tegra210gpio.c';  Libs = @('msgpioclxstub.lib');          Inc = @();  Kit = 'Switch-Stage1';      Hwid = 'ACPI\SWOA0101'; MinUefi = 'R367'; Ja = 'GPIO コントローラー'; En = 'GPIO controller'; Boot = $true }
  @{ Dir = 'Tegra210I2c';       Name = 'tegra210i2c';   Src = 'tegra210i2c.c';   Libs = @('spb\1.0\spbcxstubs.lib');     Inc = $Spb; Kit = 'Switch-Stage3';      Hwid = 'ACPI\SWOA0201'; MinUefi = 'R370'; Ja = 'I2C コントローラー'; En = 'I2C controller'; Boot = $true }
  @{ Dir = 'SwitchBattery';     Name = 'switchbattery'; Src = 'switchbattery.c'; Libs = @('battc.lib');                  Inc = $Spb; Kit = 'Switch-Battery';     Hwid = 'ACPI\SWOA0301'; MinUefi = 'R371'; Ja = 'バッテリー・USB-C'; En = 'Battery, USB-C'; Boot = $true; Guard = $true }
  @{ Dir = 'SwitchFan';         Name = 'switchfan';     Src = 'switchfan.c';     Libs = @();                             Inc = $Spb; Kit = 'Switch-Fan';         Hwid = 'ACPI\SWOA0401'; MinUefi = 'R372'; Ja = 'ファン・バックライト'; En = 'Fan, backlight'; Boot = $false }
  @{ Dir = 'SwitchTouch';       Name = 'switchtouch';   Src = 'switchtouch.c';   Libs = @('vhfkm.lib', 'libcntpr.lib');  Inc = $Spb; Kit = 'Switch-Touch';       Hwid = 'ACPI\SWOA0501'; MinUefi = 'R373'; Ja = 'タッチパネル'; En = 'Touch screen'; Boot = $false }
  @{ Dir = 'SwitchPowerButton'; Name = 'switchpwrbtn';  Src = 'switchpwrbtn.c';  Libs = @('vhfkm.lib', 'libcntpr.lib');  Inc = $Spb; Kit = 'Switch-PowerButton'; Hwid = 'ACPI\SWOA0601'; MinUefi = 'R374'; Ja = '電源ボタン'; En = 'Power button'; Boot = $false }
  @{ Dir = 'SwitchCpuClock';    Name = 'switchcpu';     Src = 'switchcpu.c';     Libs = @();                             Inc = $Spb; Kit = 'Switch-CpuClock';    Hwid = 'ACPI\SWOA0701'; MinUefi = 'R375'; Ja = 'CPU のクロック'; En = 'CPU clock'; Boot = $false }
  @{ Dir = 'SwitchRtc';         Name = 'switchrtc';     Src = 'switchrtc.c';     Libs = @();                             Inc = $Spb; Kit = 'Switch-Rtc';         Hwid = 'ACPI\SWOA0801'; MinUefi = 'R377'; Ja = '時計（RTC）'; En = 'Clock (RTC)'; Boot = $false }
  @{ Dir = 'SwitchSensor';      Name = 'switchsensor';  Src = 'switchsensor.c';  Libs = @();                             Inc = $Spb; Kit = 'Switch-Sensor';      Hwid = 'ACPI\SWOA0901'; MinUefi = 'R379'; Ja = '明るさ・傾きセンサー'; En = 'Light, tilt sensors'; Boot = $false }
  @{ Dir = 'SwitchBluetooth';   Name = 'switchbt';      Src = 'switchbt.c';      Libs = @();                             Inc = @();  Kit = 'Switch-Bluetooth';   Hwid = 'ACPI\SWOA0B01'; MinUefi = 'R390'; Ja = 'Bluetooth'; En = 'Bluetooth'; Boot = $false }
  @{ Dir = 'SwitchAudio';       Name = 'switchaudio';   Src = 'switchaudio.cpp'; Libs = @('portcls.lib', 'libcntpr.lib'); Inc = $Spb; Kit = 'Switch-Audio';       Hwid = 'ACPI\SWOA0C01'; MinUefi = 'R402'; Ja = '音声（スピーカー）'; En = 'Audio (speaker)'; Boot = $false; Wdm = $true }
  # Wi-Fi: two sources against the 10.0.26100 WDK, built by its own script. Firmware, NVRAM and the
  # console's MAC are never in the release: SwitchCenter copies them from the user's own files.
  @{ Dir = 'SwitchWlan';        Name = 'switchwlan';    Build = 'drivers\SwitchWlan\build.ps1';                                      Kit = 'Switch-Wlan';        Hwid = 'ACPI\SWOA0D01'; MinUefi = 'R405'; Ja = 'Wi-Fi'; En = 'Wi-Fi'; Boot = $false }
  # Display: WDDM display-only driver against the 10.0.26100 WDK, own build script. Replaced at the next
  # boot like GPIO/I2C: swapping the display driver live can leave the screen black until a restart.
  # Since 1.13.43 it carries the GPU mode parts (off by default) with their licence texts.
  @{ Dir = 'SwitchDisplay';     Name = 'switchdisplay'; Licenses = 'mesa\licenses'; Build = 'drivers\SwitchDisplay\build.ps1';                                Kit = 'Switch-Display';     Hwid = 'ACPI\SWOA0E01'; MinUefi = 'R408'; Ja = '画面'; En = 'Display'; Boot = $true }
  # GPU: idle unless the control center turns GPU drawing on (needs the user's own nvidia\gm20b firmware;
  # no NVIDIA file is in the release). Replaced at the next boot: in GPU mode DWM has it open all the time. The kit keeps the test .cmd files of kits\Switch-Gpu.
  @{ Dir = 'SwitchGpu';         Name = 'switchgpu';     Src = 'switchgpu.c';     Libs = @();                             Inc = $Spb; Kit = 'Switch-Gpu';         Hwid = 'ACPI\SWOA0F01'; MinUefi = 'R447'; Ja = 'GPU（実験的）'; En = 'GPU (experimental)'; Boot = $true }
  # Joy-Con: the driver and its user-mode service (pairing, wireless use), own build script. A program that has
  # XInput open (the control center) keeps the old driver loaded: pnputil then says 3010 and the update ends with a restart.
  @{ Dir = 'SwitchJoy';         Name = 'switchjoy';     Build = 'drivers\SwitchJoy\build.ps1';                                      Kit = 'Switch-Joy';         Hwid = 'ACPI\NVDA0100'; MinUefi = 'R367'; Ja = 'Joy-Con'; En = 'Joy-Con'; Boot = $false }
  @{ Dir = 'SwoaDiag';          Name = 'swoadiag';      Src = 'swoadiag.c';      Libs = @();                             Inc = @();  Kit = 'Switch-UsbDiag';     Hwid = '';              MinUefi = '' }
  @{ Dir = 'SwoaHello';         Name = 'SwoaHello';     Src = 'hello.c';         Libs = @();                             Inc = @();  Kit = 'Switch-Stage0';      Hwid = '';              MinUefi = '' }
)

function Sha256([string]$path) { (Get-FileHash -Algorithm SHA256 $path).Hash.ToLowerInvariant() }

# ---------------------------------------------------------------- drivers
$DriverStage = Join-Path $Stage 'SwitchDrivers'
$manifestDrivers = @()
$guardedDrivers = @()      # Guard: only control centers from 0.19.1 on may replace it (manifest drivers.guarded)
foreach ($d in $Drivers) {
  $dir = Join-Path $Root "drivers\$($d.Dir)"
  $build = Join-Path $Root "build\$($d.Dir)"
  $inf = Join-Path $dir "$($d.Name).inf"
  $args = @{ Name = $d.Name; Sources = $(if ($d.Src) { Join-Path $dir "src\$($d.Src)" } else { '' }); OutDir = $build }
  if (Test-Path $inf) { $args.Inf = $inf }
  if ($d.Libs.Count) { $args.Libs = $d.Libs }
  if ($d.Inc.Count) { $args.ExtraIncludes = $d.Inc }
  if ($d.Wdm) { $args.Wdm = $true }                 # PortCls (switchaudio): plain WDM, no KMDF
  Write-Host "=== $($d.Name)"
  if ($d.Build) { & (Join-Path $Root $d.Build) | Out-Host }        # own build script (switchwlan)
  else { & (Join-Path $Root 'tools\Build-Driver.ps1') @args | Out-Host }

  $kit = Join-Path $DriverStage $d.Kit
  New-Item -ItemType Directory -Force $kit | Out-Null
  Copy-Item (Join-Path $Root "kits\$($d.Kit)\*") $kit -Recurse
  Remove-Item (Join-Path $kit 'GetKit*') -ErrorAction SilentlyContinue   # fetches test kits from the developer's own PC share
  foreach ($ext in 'sys', 'cat', 'inf') {
    $f = Join-Path $build "$($d.Name).$ext"
    if (Test-Path $f) { Copy-Item $f $kit }
  }
  # Everything else the INF copies (switchdisplay: swrumd, DXVK, NVK, the Vulkan loaders)
  if (Test-Path $inf) {
    $part = ''
    foreach ($line in Get-Content $inf) {
      if ($line -match '^\s*\[(.+)\]') { $part = $Matches[1]; continue }
      if ($part -ne 'SourceDisksFiles' -or $line -notmatch '^\s*([^;=\s]+)\s*=') { continue }
      $name = $Matches[1]
      if (Test-Path (Join-Path $kit $name)) { continue }
      $f = Join-Path $build $name
      if (-not (Test-Path $f)) { throw "$($d.Name).inf needs $name, but it is not in $build" }
      Copy-Item $f $kit
    }
  }
  if ($d.Licenses) { Copy-Item (Join-Path $Root $d.Licenses) (Join-Path $kit 'licenses') -Recurse }
  if ($d.Hwid) {
    $ver = (Select-String -Path $inf -Pattern '^\s*DriverVer\s*=\s*[^,]+,\s*(\S+)').Matches[0].Groups[1].Value
    $item = [ordered]@{
      service = $d.Name; kit = $d.Kit; inf = "$($d.Kit)/$($d.Name).inf"; hwid = $d.Hwid
      version = $ver; minUefi = $d.MinUefi; sysSha256 = (Sha256 (Join-Path $build "$($d.Name).sys"))
      nameJa = $d.Ja; nameEn = $d.En; installAt = $(if ($d.Boot) { 'boot' } else { 'live' })
    }
    if ($d.Guard) { $item.position = $manifestDrivers.Count + $guardedDrivers.Count; $guardedDrivers += $item } else { $manifestDrivers += $item }
  }
}
# SD boot (Switch-Sd): the loaders and nvtsdhc. Kept out of drivers.items so the
# control center never installs nvtsdhc live; SwitchPatcher puts it on Windows 11 SDs.
Write-Host '=== nvtsdhc'
$sdBuild = Join-Path $Root 'build\Tegra210Sdhc'
$sdInf = Join-Path $Root 'drivers\Tegra210Sdhc\nvtsdhc.inf'
& (Join-Path $Root 'tools\Build-Driver.ps1') -Wdm -Name nvtsdhc -Sources (Join-Path $Root 'drivers\Tegra210Sdhc\src\nvtsdhc.c') `
  -Libs sdport.lib -Inf $sdInf -OutDir $sdBuild | Out-Host
$sdKit = Join-Path $DriverStage 'Switch-Sd'
New-Item -ItemType Directory -Force $sdKit | Out-Null
Copy-Item (Join-Path $Root 'kits\Switch-Sd\*') $sdKit -Recurse
foreach ($ext in 'sys', 'cat', 'inf') { Copy-Item (Join-Path $sdBuild "nvtsdhc.$ext") $sdKit }
$manifestSd = [ordered]@{
  kit = 'Switch-Sd'; service = 'nvtsdhc'; inf = 'Switch-Sd/nvtsdhc.inf'; hwid = 'ACPI\NVDA0101'; minBuild = 22000
  version = (Select-String -Path $sdInf -Pattern '^\s*DriverVer\s*=\s*[^,]+,\s*(\S+)').Matches[0].Groups[1].Value
  sysSha256 = (Sha256 (Join-Path $sdBuild 'nvtsdhc.sys'))
  loader = [ordered]@{ file = 'Switch-Sd/SDLOADAA64.EFI'; sha256 = (Sha256 (Join-Path $sdKit 'SDLOADAA64.EFI')) }
  loaderNoCid = [ordered]@{ file = 'Switch-Sd/SDLOADAA64-NOCID.EFI'; sha256 = (Sha256 (Join-Path $sdKit 'SDLOADAA64-NOCID.EFI')) }
}

Copy-Item (Join-Path $Root 'tools\cert\SwitchWOA-Test.cer') $DriverStage
$driversZip = Join-Path $Out "SwitchDrivers-$Version.zip"
Compress-Archive -Path (Join-Path $DriverStage '*') -DestinationPath $driversZip -CompressionLevel Optimal
# ------------------------------------------------------- control center
$csproj = Join-Path $Root 'app\SwitchCenter\src\SwitchCenter.csproj'
$appVersion = ([xml](Get-Content $csproj)).Project.PropertyGroup.Version | Where-Object { $_ } | Select-Object -First 1
$appStage = Join-Path $Stage 'SwitchCenter'
Write-Host "=== SwitchCenter $appVersion"
& dotnet publish $csproj -c Release -o $appStage | Out-Host
if ($LASTEXITCODE -ne 0) { throw 'dotnet publish failed' }
Copy-Item (Join-Path $Root 'kits\Switch-Center\README-ja.md') $appStage
$appZip = Join-Path $Out "SwitchCenter-$appVersion-arm64.zip"
Compress-Archive -Path $appStage -DestinationPath $appZip -CompressionLevel Optimal

# ---------------------------------------------------------- patcher (PC)
$pcsproj = Join-Path $Root 'app\SwitchPatcher\src\SwitchPatcher.csproj'
$patcherVersion = ([xml](Get-Content $pcsproj)).Project.PropertyGroup.Version | Where-Object { $_ } | Select-Object -First 1
$patcherStage = Join-Path $Stage 'SwitchPatcher'
Write-Host "=== SwitchPatcher $patcherVersion"
& dotnet publish $pcsproj -c Release -o $patcherStage | Out-Host
if ($LASTEXITCODE -ne 0) { throw 'dotnet publish (SwitchPatcher) failed' }
$patcherZip = Join-Path $Out "SwitchPatcher-$patcherVersion-x64.zip"
Compress-Archive -Path (Join-Path $patcherStage 'SwitchPatcher.exe'), (Join-Path $Root 'kits\Switch-Patcher\README-ja.md') -DestinationPath $patcherZip -CompressionLevel Optimal

# ------------------------------------------------------------ manifest
$manifest = [ordered]@{
  release   = "drivers-$Version"
  created   = (Get-Date).ToString('yyyy-MM-ddTHH:mm:ssK')
  signer    = 'A9E1F054DFCC96F43010918892C3C30D5A522712'
  app       = [ordered]@{ version = $appVersion; file = (Split-Path $appZip -Leaf); sha256 = (Sha256 $appZip) }
  patcher   = [ordered]@{ version = $patcherVersion; file = (Split-Path $patcherZip -Leaf); sha256 = (Sha256 $patcherZip) }
  drivers   = [ordered]@{ file = (Split-Path $driversZip -Leaf); sha256 = (Sha256 $driversZip); items = $manifestDrivers; guarded = @($guardedDrivers) }
  sd        = $manifestSd
}
if ($HekateBl33) {
  # Only this project's UEFI. bl31 (ARM Trusted Firmware) and hekate are never attached:
  # SwitchPatcher takes hekate from its official release and bl31 from the user.
  $bl33Name = "bl33-$UefiVersion.bin"
  Copy-Item $HekateBl33 (Join-Path $Out $bl33Name)
  $manifest.uefi = [ordered]@{ version = $UefiVersion; bl33 = [ordered]@{ file = $bl33Name; sha256 = (Sha256 (Join-Path $Out $bl33Name)) } }
}
$manifest | ConvertTo-Json -Depth 6 | Set-Content (Join-Path $Out 'manifest.json') -Encoding utf8
Remove-Item $Stage -Recurse -Force

Write-Host ''
Write-Host "Release files in ${Out}:"
Get-ChildItem $Out | ForEach-Object { Write-Host ('  {0}  {1:N1} MB' -f $_.Name, ($_.Length / 1MB)) }
if ($Publish) {
  Publish-Release $Out
} else {
  Write-Host "Create a GitHub release tagged drivers-$Version and attach these three files (or rerun with -PublishOnly)."
}
