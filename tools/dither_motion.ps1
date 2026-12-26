# Capture a burst of a small flat area of a running game window and measure how the dither pattern moves between
# captures: the shift (dx, dy) in window pixels that best maps one capture onto the next.
param([int]$ProcessId, [int]$X = 600, [int]$Y = 860, [int]$Size = 64, [int]$Count = 12, [int]$GapMs = 60)
. "$PSScriptRoot\labtools.ps1"
Add-Type -AssemblyName System.Drawing
$rect = Get-LabRect $ProcessId
$frames = @()
for ($i = 0; $i -lt $Count; $i++) {
    $bmp = New-Object System.Drawing.Bitmap $Size, $Size
    $g = [System.Drawing.Graphics]::FromImage($bmp)
    $g.CopyFromScreen($rect.L + $X, $rect.T + $Y, 0, 0, $bmp.Size)
    $g.Dispose()
    $a = New-Object 'int[]' ($Size * $Size)
    for ($py = 0; $py -lt $Size; $py++) {
        for ($px = 0; $px -lt $Size; $px++) {
            $c = $bmp.GetPixel($px, $py)
            $a[$py * $Size + $px] = $c.R + $c.G + $c.B
        }
    }
    $bmp.Dispose()
    $frames += , $a
    Start-Sleep -Milliseconds $GapMs
}
for ($i = 1; $i -lt $frames.Count; $i++) {
    $A = $frames[$i - 1]; $B = $frames[$i]
    $same = 0
    for ($k = 0; $k -lt $A.Length; $k++) { if ($A[$k] -eq $B[$k]) { $same++ } }
    if ($same -eq $A.Length) { "capture $i : unchanged"; continue }
    $best = ""; $bestErr = [double]::MaxValue
    foreach ($dy in @(-3, 0, 3, 6)) {
        foreach ($dx in @(-3, 0, 3, 6)) {
            $err = 0
            for ($py = 7; $py -lt $Size - 7; $py++) {
                for ($px = 7; $px -lt $Size - 7; $px++) {
                    $err += [Math]::Abs($B[$py * $Size + $px] - $A[($py - $dy) * $Size + ($px - $dx)])
                }
            }
            if ($err -lt $bestErr) { $bestErr = $err; $best = "($dx, $dy)" }
        }
    }
    "capture $i : changed; best shift $best, leftover difference $bestErr"
}
