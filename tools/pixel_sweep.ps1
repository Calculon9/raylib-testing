# Type each size into the LOOK tab's Pixel size field of a test instance (Ctrl+click opens a slider field for typing)
# and capture the window after each.
param([int]$ProcessId, [string]$Prefix, [int[]]$Sizes = @(2, 3, 4, 5, 6, 7, 8))
. "$PSScriptRoot\labtools.ps1"
foreach ($size in $Sizes) {
    Get-LabRect $ProcessId | Out-Null
    [GameWin]::keybd_event(0x11, [byte][GameWin]::MapVirtualKey(0x11, 0), 0, [UIntPtr]::Zero) # Ctrl down
    Start-Sleep -Milliseconds 60
    Send-LabClick $ProcessId 212 695
    Start-Sleep -Milliseconds 120
    [GameWin]::keybd_event(0x11, [byte][GameWin]::MapVirtualKey(0x11, 0), 2, [UIntPtr]::Zero) # Ctrl up
    Start-Sleep -Milliseconds 300
    for ($i = 0; $i -lt 6; $i++) { Send-LabKey $ProcessId 0x08 }
    foreach ($ch in ([string]$size).ToCharArray()) { Send-LabKey $ProcessId ([byte][char]$ch) }
    Send-LabKey $ProcessId 0x0D
    Start-Sleep -Milliseconds 900
    Save-LabShot $ProcessId "$Prefix$size"
}
