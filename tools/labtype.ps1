. "$PSScriptRoot\labtools.ps1"
# Type text into the focused field of the test instance (digits . , - < > only), Backspace via "~".
function Send-LabText([int]$processId, [string]$text) {
    foreach ($c in $text.ToCharArray()) {
        switch ($c) {
            '~' { Send-LabKey $processId 0x08 }
            '.' { Send-LabKey $processId 0xBE }
            ',' { Send-LabKey $processId 0xBC }
            '-' { Send-LabKey $processId 0xBD }
            '<' { Send-LabKey $processId 0xBC $false $true }
            '>' { Send-LabKey $processId 0xBE $false $true }
            default { Send-LabKey $processId ([byte][char]$c) }
        }
    }
}
function Send-LabWheel([int]$processId, [int]$x, [int]$y, [int]$notches) {
    $rect = Get-LabRect $processId
    [GameWin]::SetCursorPos($rect.L + $x, $rect.T + $y) | Out-Null; Start-Sleep -Milliseconds 150
    [GameWin]::mouse_event(0x800, 0, 0, [uint32]([BitConverter]::ToUInt32([BitConverter]::GetBytes([int]($notches * 120)),0)), [UIntPtr]::Zero)
}
# Fast capture of the test instance without the focus delay, returning the stopwatch time (ms) of the capture.
function Save-LabShotFast([int]$processId, [string]$name, $watch) {
    $handle = (Get-Process -Id $processId).MainWindowHandle
    $rect = New-Object GameWin+RECT
    [GameWin]::GetWindowRect($handle, [ref]$rect) | Out-Null
    $bitmap = New-Object System.Drawing.Bitmap ($rect.R - $rect.L), ($rect.B - $rect.T)
    $graphics = [System.Drawing.Graphics]::FromImage($bitmap)
    $t = $watch.ElapsedMilliseconds
    $graphics.CopyFromScreen($rect.L, $rect.T, 0, 0, $bitmap.Size)
    $bitmap.Save("$script:LabShotsDir\$name.png")
    $graphics.Dispose(); $bitmap.Dispose()
    return $t
}
