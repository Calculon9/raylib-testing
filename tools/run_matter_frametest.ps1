# Run the matter frame test (MatterBench_FrameTestStep) in a build's exe, shown without taking focus, and print its lines.
# Usage: powershell -File tools\run_matter_frametest.ps1 -Config Release
param([string]$Config = "Release", [switch]$Profile)
. "$PSScriptRoot\labquiet.ps1"
# The repository root is the parent of this tools folder; build outputs stay under build\.
$repoRoot = Split-Path $PSScriptRoot -Parent
$exe = Join-Path $repoRoot "build\$Config\raylib-game\raylib-game.exe"
$log = Join-Path $repoRoot "build\frametest_$($Config.ToLower())_log.txt"
$env:MATTER_FRAMETEST = "1"
$env:GAME_USER_DIR = Join-Path $repoRoot "build\scratch\bench_user" # Scratch user data: the real saves in user\ stay out of it
if ($Profile) { $env:RAYLIB_LOG = "+profile" }
$foreground = [QuietHost]::GetForegroundWindow()
$p = Start-Process -FilePath $exe -WorkingDirectory (Split-Path $exe) -WindowStyle Minimized -RedirectStandardOutput $log -RedirectStandardError "$log.err" -PassThru
$handle = [IntPtr]::Zero
for ($i = 0; $i -lt 200 -and $handle -eq [IntPtr]::Zero; $i++) { Start-Sleep -Milliseconds 100; $handle = [QuietHost]::FindGameWindow([uint32]$p.Id, "raylib game template") }
$style = [QuietHost]::GetWindowLongPtr($handle, -20).ToInt64()
[QuietHost]::SetWindowLongPtr($handle, -20, [IntPtr]($style -bor 0x08000000)) | Out-Null
[QuietHost]::ShowWindow($handle, 4) | Out-Null
[QuietHost]::SetWindowPos($handle, [IntPtr]1, 0, 0, 0, 0, 0x13) | Out-Null
if ([QuietHost]::GetForegroundWindow() -ne $foreground) { [QuietHost]::SetForegroundWindow($foreground) | Out-Null }
Remove-Item Env:MATTER_FRAMETEST, Env:GAME_USER_DIR
if ($Profile) { Remove-Item Env:RAYLIB_LOG }
if (-not $p.WaitForExit(600000)) { Stop-Process -Id $p.Id }
Select-String -Path $log -Pattern "MATTER FRAME" | ForEach-Object { $_.Line -replace '^\S*\[\w+\]\S* ', '' }
