param([string]$dir,[string]$prefix)
. "$PSScriptRoot\labtype.ps1"
$env:GAME_USER_DIR = $dir # Scratch user data: the default scene, never the real saves in user\
Push-Location $dir; $p=Start-Process .\raylib-game.exe -WorkingDirectory (Get-Location) -PassThru -RedirectStandardOutput "$prefix.log" -RedirectStandardError "$prefix.err"; Pop-Location; Start-Sleep 7
Save-LabShot $p.Id "${prefix}_flat"
Send-LabClick $p.Id 242 785; Start-Sleep -Milliseconds 800
Send-LabClick $p.Id 211 813; Start-Sleep -Milliseconds 300; 1..8 | % { Send-LabKey $p.Id 0x08 }; Send-LabText $p.Id "60"; Send-LabKey $p.Id 0x0D; Start-Sleep -Milliseconds 1200
Save-LabShot $p.Id "${prefix}_3d"
$p.Id
