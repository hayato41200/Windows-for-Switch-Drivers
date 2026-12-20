# WatchDog.ps1 - restarts a stuck SwitchWOA test watcher (Claude, 2026-12-14). ASCII only (PS 5.1).
# Task "SwitchWOA-WatchDog" runs this as SYSTEM every 2 minutes (no window). The watcher writes
# C:\SwitchWOA-Watch\beat.txt every few seconds when idle and before every job step. If that file
# has not changed for 3 minutes (40 minutes inside a job step), the watcher is stopped and the
# task "SwitchWOA-Watch" is started again; what it was doing goes to watch.log.
$Dir = 'C:\SwitchWOA-Watch'
$Beat = Join-Path $Dir 'beat.txt'
$Log = Join-Path $Dir 'watch.log'
function Write-Log([string]$t) { try { Add-Content -Path $Log -Value ((Get-Date -Format 'yyyy-MM-dd HH:mm:ss') + '  watchdog: ' + $t) -Encoding ascii } catch { } }

$procs = @(Get-CimInstance Win32_Process -Filter "Name = 'powershell.exe'" -ErrorAction SilentlyContinue |
           Where-Object { $_.CommandLine -like '*SwitchWOA-Watch\Watch.ps1*' })
$task = Get-ScheduledTask -TaskName 'SwitchWOA-Watch' -ErrorAction SilentlyContinue
if (-not $task) { exit 0 }    # watcher removed
# Nobody signed in yet: the watcher starts at sign-in, nothing to do.
if (-not (Get-CimInstance Win32_Process -Filter "Name = 'explorer.exe'" -ErrorAction SilentlyContinue)) { exit 0 }

if ($procs.Count -eq 0) {
  Write-Log 'no watcher running; starting the task'
  Start-ScheduledTask -TaskName 'SwitchWOA-Watch'
  exit 0
}
if (-not (Test-Path $Beat)) { exit 0 }    # an older watcher without beat.txt
$last = (Get-Content $Beat -TotalCount 1)
$age = ((Get-Date) - (Get-Item $Beat).LastWriteTime).TotalSeconds
$limit = if ($last -match ' job ') { 2400 } else { 180 }
if ($age -lt $limit) { exit 0 }

Write-Log ('watcher silent for {0:N0} s, last: {1}; restarting it' -f $age, $last)
foreach ($p in $procs) { Stop-Process -Id $p.ProcessId -Force -ErrorAction SilentlyContinue }
Start-Sleep -Seconds 5
$still = @($procs | Where-Object { Get-Process -Id $_.ProcessId -ErrorAction SilentlyContinue })
if ($still.Count) { Write-Log ('pid {0} did not stop (stuck in a file operation?)' -f (($still | ForEach-Object { $_.ProcessId }) -join ',')) }
Start-ScheduledTask -TaskName 'SwitchWOA-Watch'
