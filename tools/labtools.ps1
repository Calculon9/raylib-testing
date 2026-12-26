# Throwaway helpers for a second game instance started for testing (it is addressed by process id, so the user's
# running game is never touched).
. "$PSScriptRoot\gametools.ps1"
# Screenshots are saved under the repository root (the parent of this tools folder).
$script:LabShotsDir = Join-Path (Split-Path $PSScriptRoot -Parent) ".agents\tasks\layer-test"
function Get-LabRect([int]$processId) {
    $handle = (Get-Process -Id $processId).MainWindowHandle
    [GameWin]::SetForegroundWindow($handle) | Out-Null
    Start-Sleep -Milliseconds 250
    $rect = New-Object GameWin+RECT
    [GameWin]::GetWindowRect($handle, [ref]$rect) | Out-Null
    return $rect
}
function Save-LabShot([int]$processId, [string]$name) {
    $rect = Get-LabRect $processId
    $bitmap = New-Object System.Drawing.Bitmap ($rect.R - $rect.L), ($rect.B - $rect.T)
    $graphics = [System.Drawing.Graphics]::FromImage($bitmap)
    $graphics.CopyFromScreen($rect.L, $rect.T, 0, 0, $bitmap.Size)
    $bitmap.Save("$script:LabShotsDir\$name.png")
    $graphics.Dispose(); $bitmap.Dispose()
}
function Send-LabClick([int]$processId, [int]$x, [int]$y) {
    $rect = Get-LabRect $processId
    [GameWin]::SetCursorPos($rect.L + $x, $rect.T + $y) | Out-Null; Start-Sleep -Milliseconds 150
    [GameWin]::mouse_event(2, 0, 0, 0, [UIntPtr]::Zero); Start-Sleep -Milliseconds 70
    [GameWin]::mouse_event(4, 0, 0, 0, [UIntPtr]::Zero)
}
# Count the viewport pixels of the pole's and the hull's colour at full and at half brightness (within a tolerance).
function Measure-PoleShades([string]$name) {
    $shot = [System.Drawing.Bitmap]::FromFile("$script:LabShotsDir\$name.png")
    $full = 0; $half = 0
    for ($y = 60; $y -lt [Math]::Min($shot.Height, 1060); $y += 2) {
        for ($x = 350; $x -lt [Math]::Min($shot.Width, 1620); $x += 2) {
            $p = $shot.GetPixel($x, $y)
            if ([Math]::Abs($p.R - 156) -le 3 -and $p.G -le 3 -and $p.B -le 3) { $full++ }
            elseif ([Math]::Abs($p.R - 78) -le 3 -and $p.G -le 3 -and $p.B -le 3) { $half++ }
            elseif ([Math]::Abs($p.R - 85) -le 3 -and [Math]::Abs($p.G - 50) -le 3 -and [Math]::Abs($p.B - 85) -le 3) { $half++ }
        }
    }
    $shot.Dispose()
    return "$name : full-red samples $full, half-brightness samples $half"
}
# Press key `vk` (with Ctrl and/or Shift held) in the test instance only.
function Send-LabKey([int]$processId, [byte]$vk, [bool]$ctrl = $false, [bool]$shift = $false) {
    Get-LabRect $processId | Out-Null
    $scanKey = [byte][GameWin]::MapVirtualKey($vk, 0)
    if ($ctrl) { [GameWin]::keybd_event(0x11, [byte][GameWin]::MapVirtualKey(0x11, 0), 0, [UIntPtr]::Zero) }
    if ($shift) { [GameWin]::keybd_event(0x10, [byte][GameWin]::MapVirtualKey(0x10, 0), 0, [UIntPtr]::Zero) }
    Start-Sleep -Milliseconds 40
    # Delete, Insert and the arrows are extended keys (flag 1), or Windows reports them as the keypad's.
    $extended = [uint32]0; if ($vk -eq 0x2E -or $vk -eq 0x2D -or ($vk -ge 0x25 -and $vk -le 0x28)) { $extended = 1 }
    [GameWin]::keybd_event($vk, $scanKey, $extended, [UIntPtr]::Zero); Start-Sleep -Milliseconds 80
    [GameWin]::keybd_event($vk, $scanKey, (2 -bor $extended), [UIntPtr]::Zero)
    if ($shift) { [GameWin]::keybd_event(0x10, [byte][GameWin]::MapVirtualKey(0x10, 0), 2, [UIntPtr]::Zero) }
    if ($ctrl) { [GameWin]::keybd_event(0x11, [byte][GameWin]::MapVirtualKey(0x11, 0), 2, [UIntPtr]::Zero) }
    Start-Sleep -Milliseconds 120
}
# Drag with the left button from (x1, y1) to (x2, y2) in window coordinates, in `steps` moves.
function Send-LabDrag([int]$processId, [int]$x1, [int]$y1, [int]$x2, [int]$y2, [int]$steps = 12) {
    $rect = Get-LabRect $processId
    [GameWin]::SetCursorPos($rect.L + $x1, $rect.T + $y1) | Out-Null; Start-Sleep -Milliseconds 150
    [GameWin]::mouse_event(2, 0, 0, 0, [UIntPtr]::Zero); Start-Sleep -Milliseconds 80
    for ($i = 1; $i -le $steps; $i++) {
        $x = $x1 + [int](($x2 - $x1) * $i / $steps); $y = $y1 + [int](($y2 - $y1) * $i / $steps)
        [GameWin]::SetCursorPos($rect.L + $x, $rect.T + $y) | Out-Null; Start-Sleep -Milliseconds 30
    }
    Start-Sleep -Milliseconds 80
    [GameWin]::mouse_event(4, 0, 0, 0, [UIntPtr]::Zero)
}
