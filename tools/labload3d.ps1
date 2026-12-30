param([string]$dir,[string]$file,[string]$prefix)
. "$PSScriptRoot\labtype.ps1"
$env:GAME_USER_DIR = $dir # Scratch user data (its saves\ is rewritten below): never the real saves in user\
if(Test-Path "$dir\saves"){ Remove-Item "$dir\saves" -Recurse -Force }; New-Item -ItemType Directory "$dir\saves" | Out-Null; Copy-Item $file "$dir\saves\quicksave.json"
Push-Location $dir; $p=Start-Process .\raylib-game.exe -WorkingDirectory (Get-Location) -PassThru -RedirectStandardOutput "$prefix.log" -RedirectStandardError "$prefix.err"; Pop-Location; Start-Sleep 7
Send-LabClick $p.Id 242 785; Start-Sleep -Milliseconds 300; Send-LabClick $p.Id 1770 500; Start-Sleep -Milliseconds 1500
Save-LabShot $p.Id $prefix; $p.CloseMainWindow() | Out-Null; Start-Sleep 2; if(!$p.HasExited){ Stop-Process -Id $p.Id }
