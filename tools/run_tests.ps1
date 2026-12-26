# Configure, build and run the headless engine tests in tests/ (CMake preset "debug-tests", CTest).
# Usage: powershell -File tools\run_tests.ps1 [-Filter <ctest name regex>] [-NoBuild]
# Build output goes to build\Tests. Exits non-zero if the build or any test fails.
param([string]$Filter = "", [switch]$NoBuild)
# The repository root is the parent of this tools folder; presets are read from there.
$repoRoot = Split-Path $PSScriptRoot -Parent
Set-Location $repoRoot
# The presets already inject the UCRT64 PATH; this covers a shell that has not read them.
$env:PATH = "C:/Tools/msys64/ucrt64/bin;$env:PATH"
if (-not $NoBuild) {
    cmake --preset debug-tests | Out-Null
    if ($LASTEXITCODE -ne 0) { Write-Error "configure failed"; exit 1 }
    cmake --build --preset tests
    if ($LASTEXITCODE -ne 0) { Write-Error "build failed"; exit 1 }
}
if ($Filter) { ctest --preset tests -R $Filter } else { ctest --preset tests }
exit $LASTEXITCODE
