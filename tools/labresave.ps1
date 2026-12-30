param([string]$dir,[string]$file,[string]$out)
. "$PSScriptRoot\labtype.ps1"
$env:GAME_USER_DIR = $dir # Scratch user data (its saves\ is rewritten below): never the real saves in user\
if(Test-Path "$dir\saves"){ Remove-Item "$dir\saves" -Recurse -Force }; New-Item -ItemType Directory "$dir\saves" | Out-Null; Copy-Item $file "$dir\saves\quicksave.json"
Push-Location $dir; $p=Start-Process .\raylib-game.exe -WorkingDirectory (Get-Location) -PassThru -RedirectStandardOutput "resave.log" -RedirectStandardError "resave.err"; Pop-Location; Start-Sleep 7
Send-LabClick $p.Id 323 128; Start-Sleep -Milliseconds 1500; Copy-Item "$dir\saves\quicksave.json" $out -Force; $p.CloseMainWindow() | Out-Null; Start-Sleep 2; if(!$p.HasExited){ Stop-Process -Id $p.Id }
