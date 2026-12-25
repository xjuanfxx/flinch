# Tests the real setup on a computer without After Effects, for GitHub Actions: it installs
# and deletes things in Program Files. Usage: test.ps1 <Flinch-Setup.exe> <folder for the pictures>
param([string]$Setup, [string]$Out)
if (-not $env:CI) { throw "Only for GitHub Actions." }
$Setup = (Resolve-Path $Setup).Path
New-Item -ItemType Directory -Force $Out | Out-Null
$Out = (Resolve-Path $Out).Path
$script:failed = $false
function Check([string]$What, [bool]$Ok) {
  if ($Ok) { "ok    $What" } else { "FAIL  $What"; $script:failed = $true }
}
function Invoke-Setup([string[]]$Arguments) {
  $p = Start-Process $Setup $Arguments -PassThru
  if (-not $p.WaitForExit(60000)) { $p.Kill(); return "it did not end" }
  $p.ExitCode
}

Add-Type -AssemblyName System.Drawing
Add-Type @'
using System; using System.Runtime.InteropServices;
public static class Win {
  [DllImport("user32.dll", CharSet = CharSet.Unicode)] public static extern IntPtr FindWindowW(string c, IntPtr t);
  [DllImport("user32.dll")] public static extern bool PostMessageW(IntPtr h, uint m, IntPtr w, IntPtr l);
  [DllImport("user32.dll")] public static extern bool GetClientRect(IntPtr h, int[] r);
  [DllImport("user32.dll")] public static extern bool PrintWindow(IntPtr h, IntPtr dc, uint flags);
  [DllImport("user32.dll")] public static extern IntPtr SetThreadDpiAwarenessContext(IntPtr c);
}
'@
[Win]::SetThreadDpiAwarenessContext([IntPtr]-4) | Out-Null
function Wait-Until([scriptblock]$Test, [int]$Seconds = 20) {
  $end = (Get-Date).AddSeconds($Seconds)
  while ((Get-Date) -lt $end) { if (& $Test) { return $true }; Start-Sleep -Milliseconds 100 }
  $false
}
function Open-Setup([string[]]$Arguments) {
  $script:process = if ($Arguments) { Start-Process $Setup $Arguments -PassThru } else { Start-Process $Setup -PassThru }
  if (-not (Wait-Until { [Win]::FindWindowW("FlinchSetup", [IntPtr]::Zero) -ne [IntPtr]::Zero })) { throw "The window did not open." }
  $script:window = [Win]::FindWindowW("FlinchSetup", [IntPtr]::Zero)
  $r = New-Object int[] 4
  [Win]::GetClientRect($window, $r) | Out-Null
  $script:size = $r[2], $r[3]
  Start-Sleep 2
}
function Click([int]$X, [int]$Y) {  # in units of a window 640 wide
  $s = $size[0] / 640
  $at = [IntPtr](([int]($Y * $s) -shl 16) -bor [int]($X * $s))
  [Win]::PostMessageW($window, 0x201, [IntPtr]1, $at) | Out-Null
  [Win]::PostMessageW($window, 0x202, [IntPtr]0, $at) | Out-Null
}
function Save-Picture([string]$Name) {
  $b = New-Object Drawing.Bitmap $size[0], $size[1]
  $g = [Drawing.Graphics]::FromImage($b)
  $dc = $g.GetHdc()
  [Win]::PrintWindow($window, $dc, 3) | Out-Null
  $g.ReleaseHdc($dc)
  $b.Save("$Out\$Name.png")
}
function Test-Browser([string]$Address) {
  $found = Wait-Until {
    $script:browser = @(Get-CimInstance Win32_Process | Where-Object { $_.Name -ne "explorer.exe" -and $_.CommandLine -match $Address })
    $browser.Count -gt 0 }
  # Closed, so that the next address starts it again.
  $browser | ForEach-Object { Stop-Process -Name ($_.Name -replace "\.exe$") -Force -ErrorAction SilentlyContinue }
  Start-Sleep 1
  $found
}
function Close-Setup {
  [Win]::PostMessageW($window, 0x100, [IntPtr]0x1B, [IntPtr]0) | Out-Null
  $process.WaitForExit(5000) | Out-Null
  $process.HasExited
}

Check "without After Effects it says so" ((Invoke-Setup "--silent") -eq 2)

$adobe = "$env:ProgramFiles\Adobe"
foreach ($year in 2020, 2024, 2026) {
  $support = "$adobe\Adobe After Effects $year\Support Files"
  New-Item -ItemType Directory -Force "$support\Plug-ins" | Out-Null
  Copy-Item "$env:SystemRoot\System32\PING.EXE" "$support\AfterFX.exe"
}
function Plugin([int]$Year) { "$adobe\Adobe After Effects $Year\Support Files\Plug-ins\Flinch\Flinch.aex" }
$entry = "HKLM:\SOFTWARE\Microsoft\Windows\CurrentVersion\Uninstall\Flinch"
$copy = "$env:ProgramFiles\Flinch\Flinch-Setup.exe"

$open = Start-Process "$adobe\Adobe After Effects 2026\Support Files\AfterFX.exe" "-t 127.0.0.1" -PassThru -WindowStyle Hidden
Check "with After Effects open it does not install" ((Invoke-Setup "--silent") -eq 3 -and -not (Test-Path (Plugin 2024)))
$open.Kill(); $open.WaitForExit()

Check "it installs without a window" ((Invoke-Setup "--silent") -eq 0)
Check "in every version" ((Test-Path (Plugin 2024)) -and (Test-Path (Plugin 2026)))
Check "but not in 2020" (-not (Test-Path (Plugin 2020)))
Check "it is in Settings > Apps" ((Test-Path $entry) -and (Test-Path $copy))
Check "it uninstalls without a window" ((Invoke-Setup "--uninstall", "--silent") -eq 0)
Check "nothing is left" (-not (Test-Path (Plugin 2024)) -and -not (Test-Path (Plugin 2026)) -and -not (Test-Path $entry))

Open-Setup
Save-Picture "home"
Click 46 258   # leaves 2024 out
Start-Sleep 1
Click 530 432  # Install
Check "the window installs" (Wait-Until { (Test-Path (Plugin 2026)) -and (Test-Path $entry) })
Start-Sleep 2
Save-Picture "done"
Check "only where it was asked to" (-not (Test-Path (Plugin 2024)))
Click 516 26   # GitHub
Check "GitHub opens in the browser" (Test-Browser 'github\.com/xjuanfxx/flinch("|\s|$)')
Click 60 442   # the author
Check "the author's name opens the profile" (Test-Browser 'github\.com/xjuanfxx/?("|\s|$)')
Click 530 432  # Close
Check "it closes" ($process.WaitForExit(5000))

# As Settings > Apps does it, with the copy it kept.
$Setup = $copy
Open-Setup "--uninstall"
Save-Picture "uninstall"
Click 530 432  # Uninstall
Check "it uninstalls from Settings > Apps" (Wait-Until { -not (Test-Path (Plugin 2026)) -and -not (Test-Path $entry) })
Start-Sleep 2
Save-Picture "uninstalled"
Check "it closes again" (Close-Setup)
Check "its own copy goes away" (Wait-Until { -not (Test-Path $copy) })
if ($failed) { exit 1 }
