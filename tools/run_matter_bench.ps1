# Run the matter benchmark (world/matter_bench.h) in a build's exe and save its lines.
# Usage: powershell -File tools\run_matter_bench.ps1 -Config Release -Out build\matter_bench_release.txt
param([string]$Config = "Debug", [string]$Out = "")
# The repository root is the parent of this tools folder; build outputs stay under build\.
$repoRoot = Split-Path $PSScriptRoot -Parent
$exe = Join-Path $repoRoot "build\$Config\raylib-game\raylib-game.exe"
$log = Join-Path $repoRoot "build\bench_$($Config.ToLower())_log.txt"
$env:MATTER_BENCH = "1"
$env:GAME_USER_DIR = Join-Path $repoRoot "build\scratch\bench_user" # Scratch user data: the real saves in user\ stay out of it
$p = Start-Process -FilePath $exe -WorkingDirectory (Split-Path $exe) -WindowStyle Minimized `
    -RedirectStandardOutput $log -RedirectStandardError "$log.err" -PassThru
for ($i = 0; $i -lt 90; $i++) {
    Start-Sleep -Seconds 2
    if ((Test-Path $log) -and (Select-String -Path $log -Pattern "MATTER BENCH: done" -Quiet)) { break }
}
Stop-Process -Id $p.Id -ErrorAction SilentlyContinue
Remove-Item Env:MATTER_BENCH, Env:GAME_USER_DIR
$lines = Select-String -Path $log -Pattern "MATTER BENCH" | ForEach-Object { $_.Line -replace '^\S*\[\w+\]\S* ', '' }
if ($Out) { $lines | Set-Content $Out }
$lines
