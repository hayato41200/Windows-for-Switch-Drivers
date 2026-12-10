# Setup.ps1 - install or remove the SwitchWOA test watcher (Claude, 2026-12-08).
# ASCII only (PowerShell 5.1). Run through WatchSetup.cmd / WatchRemove.cmd.
param([switch]$Remove)
$ErrorActionPreference = 'Stop'
$isAdmin = ([Security.Principal.WindowsPrincipal][Security.Principal.WindowsIdentity]::GetCurrent()).IsInRole([Security.Principal.WindowsBuiltInRole]::Administrator)
if (-not $isAdmin) { Write-Host 'Run WatchSetup.cmd (it asks for administrator).'; exit 1 }
$Task = 'SwitchWOA-Watch'
$Dir = 'C:\SwitchWOA-Watch'

# Stop a running watcher (its window title / command line names Watch.ps1).
Get-CimInstance Win32_Process -Filter "Name = 'powershell.exe'" -ErrorAction SilentlyContinue |
  Where-Object { $_.CommandLine -like '*SwitchWOA-Watch\Watch.ps1*' } |
  ForEach-Object { Write-Host "stopping watcher pid $($_.ProcessId)"; Stop-Process -Id $_.ProcessId -Force -ErrorAction SilentlyContinue }
if (Get-ScheduledTask -TaskName $Task -ErrorAction SilentlyContinue) { Unregister-ScheduledTask -TaskName $Task -Confirm:$false }

if ($Remove) {
  Remove-Item (Join-Path $Dir 'pending.txt') -Force -ErrorAction SilentlyContinue
  Write-Host 'The watcher is removed (task deleted). C:\SwitchWOA-Watch keeps its log.' -ForegroundColor Green
  exit 0
}

$here = Split-Path -Parent $MyInvocation.MyCommand.Path
$share = Split-Path -Parent $here            # ...\SwitchShare\gpu
if (-not (Test-Path (Join-Path $share 'render'))) { Write-Host "STOP: $share does not look like the gpu share." -ForegroundColor Red; exit 1 }
New-Item -ItemType Directory -Force $Dir | Out-Null
Copy-Item (Join-Path $here 'Watch.ps1') $Dir -Force
Set-Content -Path (Join-Path $Dir 'share.txt') -Value $share -Encoding ascii
Remove-Item (Join-Path $Dir 'pending.txt') -Force -ErrorAction SilentlyContinue
New-Item -ItemType Directory -Force (Join-Path $share 'ctl') | Out-Null

$user = "$env:USERDOMAIN\$env:USERNAME"
$ps = Join-Path $env:SystemRoot 'System32\WindowsPowerShell\v1.0\powershell.exe'
$action = New-ScheduledTaskAction -Execute $ps -Argument ('-NoProfile -ExecutionPolicy Bypass -WindowStyle Minimized -File "{0}"' -f (Join-Path $Dir 'Watch.ps1'))
$trigger = New-ScheduledTaskTrigger -AtLogOn -User $user
$principal = New-ScheduledTaskPrincipal -UserId $user -LogonType Interactive -RunLevel Highest
$settings = New-ScheduledTaskSettingsSet -AllowStartIfOnBatteries -DontStopIfGoingOnBatteries -ExecutionTimeLimit ([TimeSpan]::Zero) -MultipleInstances IgnoreNew
Register-ScheduledTask -TaskName $Task -Action $action -Trigger $trigger -Principal $principal -Settings $settings -Description 'SwitchWOA: runs GPU test steps sent from the PC share (gpu\ctl\job.txt).' | Out-Null
Start-ScheduledTask -TaskName $Task
Start-Sleep -Seconds 3
Write-Host ''
Write-Host "The watcher is installed for $user and running (minimized window 'SwitchWOA-Watch')." -ForegroundColor Green
Write-Host "It starts again at every sign-in. Share: $share"
Write-Host 'To remove it: WatchRemove.cmd'
