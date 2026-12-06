<#
  anim.ps1 - W8b2 load for DWM: a window that moves a box ~60 times a second, so DWM
  composes a new frame every refresh. ASCII only, Windows PowerShell 5.1.
  Started by Render.ps1 -Mode Perf (not elevated work; any user may run it).

  -Target primary : on the main screen
  -Target second  : on a screen that is not the main one
  -Target new     : 0.24.1: on a screen whose device name is not in -Exclude (the test
                    indirect display; Windows may make it the MAIN screen after "extend")
  -Seconds        : how long it runs
  -Out            : a text file; one line every 5 s with the paint rate of this window
#>
param(
  [ValidateSet('primary', 'second', 'new')][string]$Target = 'second',
  [string]$Exclude = '',
  [int]$Seconds = 60,
  [string]$Out = 'C:\Users\Public\swidd\anim.txt'
)
$ErrorActionPreference = 'Stop'
function Out-Line([string]$s) { Add-Content -Path $Out -Value $s -Encoding ascii }

Add-Type -Namespace SwoaAnim -Name Native -MemberDefinition @'
[DllImport("user32.dll")] public static extern bool SetProcessDPIAware();
[DllImport("winmm.dll")] public static extern uint timeBeginPeriod(uint p);
[DllImport("kernel32.dll")] public static extern IntPtr GetConsoleWindow();
[DllImport("user32.dll")] public static extern bool ShowWindow(IntPtr h, int c);
'@
$cw = [SwoaAnim.Native]::GetConsoleWindow()
if ($cw -ne [IntPtr]::Zero) { [void][SwoaAnim.Native]::ShowWindow($cw, 0) }
[void][SwoaAnim.Native]::SetProcessDPIAware()
[void][SwoaAnim.Native]::timeBeginPeriod(1)
Add-Type -AssemblyName System.Windows.Forms
Add-Type -AssemblyName System.Drawing

# The second screen may take a few seconds to appear after "extend".
$scr = $null
for ($i = 0; $i -lt 20 -and -not $scr; $i++) {
  $all = [System.Windows.Forms.Screen]::AllScreens
  $ex = @($Exclude -split ',' | Where-Object { $_ })
  if ($Target -eq 'primary') { $scr = [System.Windows.Forms.Screen]::PrimaryScreen }
  elseif ($Target -eq 'new') { $scr = @($all | Where-Object { $ex -notcontains $_.DeviceName }) | Select-Object -First 1 }
  else { $scr = @($all | Where-Object { -not $_.Primary }) | Select-Object -First 1 }
  if (-not $scr) { Start-Sleep -Milliseconds 500 }
}
$list = @([System.Windows.Forms.Screen]::AllScreens | ForEach-Object { '{0} {1}{2}' -f $_.DeviceName, $_.Bounds, $(if ($_.Primary) { ' primary' } else { '' }) })
Out-Line ('anim screens: ' + ($list -join '; '))
if (-not $scr) { Out-Line ('anim RESULT FAIL (no {0} screen; excluded: {1})' -f $Target, $Exclude); exit 2 }
Out-Line ('anim target: {0} {1} (excluded: {2})' -f $scr.DeviceName, $scr.Bounds, $Exclude)

$b = $scr.Bounds
$w = [Math]::Min(800, $b.Width - 40); $h = [Math]::Min(450, $b.Height - 40)
$form = New-Object System.Windows.Forms.Form
$form.Text = 'SwitchWOA W8b2 load'
$form.FormBorderStyle = 'None'
$form.StartPosition = 'Manual'
$form.TopMost = $true
$form.ShowInTaskbar = $false
$form.BackColor = [System.Drawing.Color]::FromArgb(20, 30, 60)
$form.Bounds = New-Object System.Drawing.Rectangle(($b.X + [int](($b.Width - $w) / 2)), ($b.Y + [int](($b.Height - $h) / 2)), $w, $h)
$prop = $form.GetType().GetProperty('DoubleBuffered', [System.Reflection.BindingFlags]'NonPublic,Instance')
$prop.SetValue($form, $true, $null)

$state = @{ X = 0.0; Dx = 6.0; Paints = 0; WinPaints = 0; T0 = [Environment]::TickCount; Win = [Environment]::TickCount }
$brush = New-Object System.Drawing.SolidBrush([System.Drawing.Color]::FromArgb(255, 200, 40))
$font = New-Object System.Drawing.Font('Segoe UI', 16)
$white = [System.Drawing.Brushes]::White
$form.Add_Paint({
  param($s, $e)
  $state.Paints++; $state.WinPaints++
  $g = $e.Graphics
  $g.FillRectangle($brush, [single]$state.X, [single](($h - 120) / 2), [single]120, [single]120)
  $g.DrawString(('frame {0}' -f $state.Paints), $font, $white, [single]10, [single]10)
})
$timer = New-Object System.Windows.Forms.Timer
$timer.Interval = 1
$timer.Add_Tick({
  $state.X += $state.Dx
  if ($state.X -lt 0 -or $state.X -gt ($w - 120)) { $state.Dx = -$state.Dx; $state.X += 2 * $state.Dx }
  $form.Invalidate()
  $now = [Environment]::TickCount
  if ($now - $state.Win -ge 5000) {
    $ms = $now - $state.Win
    Out-Line ('anim {0} s: {1} paints in {2} ms = {3:N1} fps' -f [int](($now - $state.T0) / 1000), $state.WinPaints, $ms, ($state.WinPaints * 1000.0 / $ms))
    $state.Win = $now; $state.WinPaints = 0
  }
  if ($now - $state.T0 -ge $Seconds * 1000) { $timer.Stop(); $form.Close() }
})
$form.Add_Shown({ $timer.Start() })
[System.Windows.Forms.Application]::Run($form)
$ms = [Environment]::TickCount - $state.T0
Out-Line ('anim end: {0} paints in {1} ms = {2:N1} fps' -f $state.Paints, $ms, ($state.Paints * 1000.0 / [Math]::Max(1, $ms)))
