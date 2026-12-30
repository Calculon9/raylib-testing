# Quiet test helpers for a SEPARATE game instance (addressed by process id, so the user's running game is never touched).
#
# Unlike labtools.ps1 these never move the user's real mouse cursor, never take the keyboard focus and never bring the
# window to the front: input is POSTED to the game window as ordinary Windows messages (the window's own message queue),
# and a screenshot is the window's own picture (PrintWindow) rather than a grab of the screen. Coordinates are the same as
# labtools.ps1's: pixels from the top-left of the WINDOW (title bar included), so every known coordinate carries over.
#
# Usage:  . .\tools\labquiet.ps1; $id = Start-QuietGame; Send-QuietClick $id 242 785; Save-QuietShot $id name
Add-Type -AssemblyName System.Drawing
if (-not ("QuietHost" -as [type])) {
Add-Type @'
using System; using System.Runtime.InteropServices;
public static class QuietHost {
  [StructLayout(LayoutKind.Sequential)] public struct RECT { public int L, T, R, B; }
  [StructLayout(LayoutKind.Sequential)] public struct POINT { public int X, Y; }
  [DllImport("user32.dll")] public static extern bool GetWindowRect(IntPtr h, out RECT r);
  [DllImport("user32.dll")] public static extern bool GetClientRect(IntPtr h, out RECT r);
  [DllImport("user32.dll")] public static extern bool ClientToScreen(IntPtr h, ref POINT p);
  [DllImport("user32.dll")] public static extern bool PostMessage(IntPtr h, uint msg, IntPtr w, IntPtr l);
  [DllImport("user32.dll")] public static extern uint MapVirtualKey(uint code, uint type);
  [DllImport("user32.dll")] public static extern bool PrintWindow(IntPtr h, IntPtr hdc, uint flags);
  [DllImport("user32.dll")] public static extern bool ShowWindow(IntPtr h, int cmd);
  [DllImport("user32.dll")] public static extern bool SetWindowPos(IntPtr h, IntPtr after, int x, int y, int cx, int cy, uint flags);
  [DllImport("user32.dll")] public static extern IntPtr GetForegroundWindow();
  [DllImport("user32.dll")] public static extern bool GetCursorPos(out POINT p);
  [DllImport("user32.dll")] public static extern bool SetForegroundWindow(IntPtr h);
  public delegate bool EnumProc(IntPtr h, IntPtr l);
  [DllImport("user32.dll")] public static extern bool EnumWindows(EnumProc p, IntPtr l);
  [DllImport("user32.dll")] public static extern uint GetWindowThreadProcessId(IntPtr h, out uint pid);
  [DllImport("user32.dll", CharSet = CharSet.Unicode)] public static extern int GetWindowText(IntPtr h, System.Text.StringBuilder s, int n);
  // The top-level window of process `pid` whose title is `title` (a process can own a console window as well as the game's).
  public static IntPtr FindGameWindow(uint pid, string title) {
    IntPtr found = IntPtr.Zero;
    EnumWindows((h, l) => {
      uint p; GetWindowThreadProcessId(h, out p);
      if (p == pid) { var sb = new System.Text.StringBuilder(256); GetWindowText(h, sb, 256); if (sb.ToString() == title) { found = h; return false; } }
      return true;
    }, IntPtr.Zero);
    return found;
  }
  [DllImport("user32.dll", EntryPoint = "GetWindowLongPtrW")] public static extern IntPtr GetWindowLongPtr(IntPtr h, int index);
  [DllImport("user32.dll", EntryPoint = "SetWindowLongPtrW")] public static extern IntPtr SetWindowLongPtr(IntPtr h, int index, IntPtr value);
}
'@
}
# The repository root is the parent of this tools folder, so the scripts work from any checkout or worktree.
$script:QuietRoot = Split-Path $PSScriptRoot -Parent
$script:QuietShots = Join-Path $script:QuietRoot ".agents\tasks\layer-test"

# The window handle of the instance `processId`.
function Get-QuietWindow([int]$processId) {
    return [QuietHost]::FindGameWindow([uint32]$processId, "raylib game template")
}

# Where the window's client area starts inside the window rectangle (the title bar and borders), so a coordinate measured
# from the window's top-left becomes the client coordinate the game receives.
function Get-QuietOffset([IntPtr]$handle) {
    $rect = New-Object QuietHost+RECT
    [QuietHost]::GetWindowRect($handle, [ref]$rect) | Out-Null
    $origin = New-Object QuietHost+POINT
    [QuietHost]::ClientToScreen($handle, [ref]$origin) | Out-Null
    return @{ X = $origin.X - $rect.L; Y = $origin.Y - $rect.T; Rect = $rect; Origin = $origin }
}

# Start a test instance without taking focus: launched minimised (so it never activates), then shown without activation
# and sent to the bottom of the window order, behind everything. Returns the process id. -Config Release runs the Release
# build instead of the Debug one. The game gets its OWN user data folder (-UserDir, by default build\scratch\quiet_user), so a
# check never reads or writes the real saves and settings in user\: it starts in the default scene. To test with a scene,
# copy it to <UserDir>\saves\quicksave.json first; to look at the real ones, pass -UserDir with the repository's user\ folder.
function Start-QuietGame([ValidateSet("Debug", "Release")][string]$Config = "Debug", [string]$UserDir = "") {
    if (-not $UserDir) { $UserDir = Join-Path $script:QuietRoot "build\scratch\quiet_user" }
    New-Item -ItemType Directory -Force -Path $UserDir | Out-Null
    $env:GAME_USER_DIR = $UserDir
    $exe = Join-Path $script:QuietRoot "build\$Config\raylib-game\raylib-game.exe"
    $log = Join-Path $script:QuietRoot "build\quiet_log.txt"
    $err = Join-Path $script:QuietRoot "build\quiet_err.txt"
    $foreground = [QuietHost]::GetForegroundWindow()     # The window the user has, to give the foreground back to
    $p = Start-Process -FilePath $exe -WorkingDirectory (Split-Path $exe) -WindowStyle Minimized `
        -RedirectStandardOutput $log -RedirectStandardError $err -PassThru
    Remove-Item Env:GAME_USER_DIR -ErrorAction SilentlyContinue # Only this child takes it
    $handle = [IntPtr]::Zero
    # The game's own window (its title), not the console window the process may show first.
    for ($i = 0; $i -lt 200 -and $handle -eq [IntPtr]::Zero; $i++) {
        Start-Sleep -Milliseconds 100
        $handle = [QuietHost]::FindGameWindow([uint32]$p.Id, "raylib game template")
    }
    # WS_EX_NOACTIVATE (0x08000000): the window can never take the foreground, whatever the game does at start-up.
    $style = [QuietHost]::GetWindowLongPtr($handle, -20).ToInt64()                                  # GWL_EXSTYLE
    [QuietHost]::SetWindowLongPtr($handle, -20, [IntPtr]($style -bor 0x08000000)) | Out-Null
    [QuietHost]::ShowWindow($handle, 4) | Out-Null                    # SW_SHOWNOACTIVATE
    # HWND_BOTTOM (1), keep size and position (SWP_NOSIZE | SWP_NOMOVE | SWP_NOACTIVATE = 0x0001 | 0x0002 | 0x0010)
    [QuietHost]::SetWindowPos($handle, [IntPtr]1, 0, 0, 0, 0, 0x13) | Out-Null
    # If anything still took the foreground, hand it straight back to the window the user had.
    if ([QuietHost]::GetForegroundWindow() -ne $foreground) { [QuietHost]::SetForegroundWindow($foreground) | Out-Null }
    Start-Sleep -Seconds 6
    # The game may take the foreground once it has finished loading: hand it back again, then let the game see the pointer
    # once (a click right after start-up would otherwise be read at a stale pointer position).
    if ([QuietHost]::GetForegroundWindow() -ne $foreground) { [QuietHost]::SetForegroundWindow($foreground) | Out-Null }
    Send-QuietMove $p.Id 640 400
    Start-Sleep -Milliseconds 400
    return $p.Id
}

# The MK_* flags a mouse message carries (left button, Ctrl, Shift), as the game's window procedure reads them.
function Get-QuietMouseFlags([bool]$left, [bool]$ctrl, [bool]$shift) {
    $flags = 0
    if ($left) { $flags = $flags -bor 0x0001 }
    if ($shift) { $flags = $flags -bor 0x0004 }
    if ($ctrl) { $flags = $flags -bor 0x0008 }
    return $flags
}

# Post one mouse message at window coordinates (x, y).
function Send-QuietMouse([int]$processId, [uint32]$message, [int]$x, [int]$y, [int]$flags) {
    $handle = Get-QuietWindow $processId
    $off = Get-QuietOffset $handle
    $cx = $x - $off.X; $cy = $y - $off.Y
    $lparam = [IntPtr](($cy -shl 16) -bor ($cx -band 0xFFFF))
    [QuietHost]::PostMessage($handle, $message, [IntPtr]$flags, $lparam) | Out-Null
}

# Move the game's idea of the pointer (its own, not the user's).
function Send-QuietMove([int]$processId, [int]$x, [int]$y, [bool]$ctrl = $false, [bool]$shift = $false) {
    Send-QuietMouse $processId 0x0200 $x $y (Get-QuietMouseFlags $false $ctrl $shift)
}

# Press and release the left button at (x, y); Ctrl, Shift and Alt are held as real key messages around it (Alt is the
# left Alt, VK_LMENU 0xA4, which a click reads as "also choose the collider piece under the pointer").
function Send-QuietClick([int]$processId, [int]$x, [int]$y, [bool]$ctrl = $false, [bool]$shift = $false, [bool]$alt = $false) {
    if ($ctrl) { Send-QuietKeyState $processId 0xA2 $true }
    if ($shift) { Send-QuietKeyState $processId 0xA0 $true }
    if ($alt) { Send-QuietKeyState $processId 0xA4 $true }
    Send-QuietMove $processId $x $y $ctrl $shift
    Start-Sleep -Milliseconds 250                      # Several frames: the game must see the pointer here before the press
    Send-QuietMouse $processId 0x0201 $x $y (Get-QuietMouseFlags $true $ctrl $shift)   # WM_LBUTTONDOWN
    Start-Sleep -Milliseconds 100
    Send-QuietMouse $processId 0x0202 $x $y (Get-QuietMouseFlags $false $ctrl $shift)  # WM_LBUTTONUP
    Start-Sleep -Milliseconds 80
    if ($alt) { Send-QuietKeyState $processId 0xA4 $false }
    if ($shift) { Send-QuietKeyState $processId 0xA0 $false }
    if ($ctrl) { Send-QuietKeyState $processId 0xA2 $false }
}

# Drag with the left button from (x1, y1) to (x2, y2) in `steps` moves.
function Send-QuietDrag([int]$processId, [int]$x1, [int]$y1, [int]$x2, [int]$y2, [int]$steps = 12,
                        [bool]$ctrl = $false, [bool]$shift = $false, [bool]$alt = $false) {
    if ($ctrl) { Send-QuietKeyState $processId 0xA2 $true }
    if ($shift) { Send-QuietKeyState $processId 0xA0 $true }
    if ($alt) { Send-QuietKeyState $processId 0xA4 $true }
    Send-QuietMove $processId $x1 $y1 $ctrl $shift
    Start-Sleep -Milliseconds 120
    Send-QuietMouse $processId 0x0201 $x1 $y1 (Get-QuietMouseFlags $true $ctrl $shift)
    Start-Sleep -Milliseconds 100
    for ($i = 1; $i -le $steps; $i++) {
        $x = [int]($x1 + (($x2 - $x1) * $i / $steps)); $y = [int]($y1 + (($y2 - $y1) * $i / $steps))
        Send-QuietMouse $processId 0x0200 $x $y (Get-QuietMouseFlags $true $ctrl $shift)
        Start-Sleep -Milliseconds 40
    }
    Start-Sleep -Milliseconds 100
    Send-QuietMouse $processId 0x0202 $x2 $y2 (Get-QuietMouseFlags $false $ctrl $shift)
    Start-Sleep -Milliseconds 100
    if ($alt) { Send-QuietKeyState $processId 0xA4 $false }
    if ($shift) { Send-QuietKeyState $processId 0xA0 $false }
    if ($ctrl) { Send-QuietKeyState $processId 0xA2 $false }
}

# Mouse wheel notches over (x, y) (positive up). The wheel message carries SCREEN coordinates, so the point is converted.
function Send-QuietWheel([int]$processId, [int]$x, [int]$y, [int]$notches, [bool]$ctrl = $false, [bool]$shift = $false) {
    $handle = Get-QuietWindow $processId
    $off = Get-QuietOffset $handle
    if ($ctrl) { Send-QuietKeyState $processId 0xA2 $true }
    if ($shift) { Send-QuietKeyState $processId 0xA0 $true }
    Send-QuietMove $processId $x $y $ctrl $shift
    Start-Sleep -Milliseconds 100
    $screenX = $off.Origin.X + ($x - $off.X); $screenY = $off.Origin.Y + ($y - $off.Y)
    $delta = [int]($notches * 120)
    $wparam = [IntPtr](([int64]($delta -band 0xFFFF) -shl 16) -bor (Get-QuietMouseFlags $false $ctrl $shift))
    $lparam = [IntPtr](($screenY -shl 16) -bor ($screenX -band 0xFFFF))
    [QuietHost]::PostMessage($handle, 0x020A, $wparam, $lparam) | Out-Null
    Start-Sleep -Milliseconds 120
    if ($shift) { Send-QuietKeyState $processId 0xA0 $false }
    if ($ctrl) { Send-QuietKeyState $processId 0xA2 $false }
}

# Post a key down or up for virtual key `vk` (scan code from the keyboard layout; arrows, Delete and the like are
# "extended" keys and carry that flag).
function Send-QuietKeyState([int]$processId, [int]$vk, [bool]$down) {
    $handle = Get-QuietWindow $processId
    $scan = [QuietHost]::MapVirtualKey([uint32]$vk, 0)
    $extended = @(0x21, 0x22, 0x23, 0x24, 0x25, 0x26, 0x27, 0x28, 0x2D, 0x2E, 0xA3, 0xA5) -contains $vk
    $lparam = 1 -bor ($scan -shl 16)
    if ($extended) { $lparam = $lparam -bor (1 -shl 24) }
    if (-not $down) { $lparam = $lparam -bor (1 -shl 30) -bor (1 -shl 31) }
    [QuietHost]::PostMessage($handle, $(if ($down) { 0x0100 } else { 0x0101 }), [IntPtr]$vk, [IntPtr][int64]$lparam) | Out-Null
}

# A key press (down, a short pause, up) with optional Ctrl and Shift held, as labtools' Send-LabKey does.
function Send-QuietKey([int]$processId, [int]$vk, [bool]$ctrl = $false, [bool]$shift = $false) {
    if ($ctrl) { Send-QuietKeyState $processId 0xA2 $true }
    if ($shift) { Send-QuietKeyState $processId 0xA0 $true }
    Send-QuietKeyState $processId $vk $true
    Start-Sleep -Milliseconds 70
    Send-QuietKeyState $processId $vk $false
    Start-Sleep -Milliseconds 60
    if ($shift) { Send-QuietKeyState $processId 0xA0 $false }
    if ($ctrl) { Send-QuietKeyState $processId 0xA2 $false }
}

# Type text into the focused field (digits . , - and letters; Backspace is "~").
function Send-QuietText([int]$processId, [string]$text) {
    foreach ($c in $text.ToCharArray()) {
        switch ($c) {
            '~' { Send-QuietKey $processId 0x08 }
            '.' { Send-QuietKey $processId 0xBE }
            ',' { Send-QuietKey $processId 0xBC }
            '-' { Send-QuietKey $processId 0xBD }
            default { Send-QuietKey $processId ([int][char]::ToUpper($c)) }
        }
    }
}

# Named window-coordinate regions (x, y, w, h) for cheap cropped shots: Save-QuietShot -Region <name>.
$script:QuietRegions = @{
    LeftPanelHeader = @(8, 30, 290, 105)     # Entity Manager header block + tabs
    LeftPanel       = @(8, 30, 290, 530)
    RightPanel      = @(1628, 30, 290, 530)
    StatusBar       = @(358, 28, 1257, 24)
    Viewport        = @(350, 60, 1275, 1005)
}
# Save the window's own picture (PrintWindow, full content). With no options it is the whole window as labtools' shots
# are; -Region (a name from $QuietRegions) or -Rect x,y,w,h (window coordinates) crops it, and -Scale (e.g. 0.5) shrinks the
# result, so an agent can look at one area cheaply.
function Save-QuietShot([int]$processId, [string]$name, [string]$Region = "", [int[]]$Rect = $null, [double]$Scale = 1.0) {
    $handle = Get-QuietWindow $processId
    $winRect = New-Object QuietHost+RECT
    [QuietHost]::GetWindowRect($handle, [ref]$winRect) | Out-Null
    $bitmap = New-Object System.Drawing.Bitmap ($winRect.R - $winRect.L), ($winRect.B - $winRect.T)
    $graphics = [System.Drawing.Graphics]::FromImage($bitmap)
    $hdc = $graphics.GetHdc()
    [QuietHost]::PrintWindow($handle, $hdc, 2) | Out-Null     # PW_RENDERFULLCONTENT: the composed picture, even when covered
    $graphics.ReleaseHdc($hdc)
    $graphics.Dispose()
    if ($Region -ne "") { $Rect = $script:QuietRegions[$Region] }
    if ($Rect -or $Scale -ne 1.0) {
        if (-not $Rect) { $Rect = @(0, 0, $bitmap.Width, $bitmap.Height) }
        # Clamp the crop to the window, then draw it (scaled) into a new bitmap of the output size.
        $x = [Math]::Max(0, $Rect[0]); $y = [Math]::Max(0, $Rect[1])
        $w = [Math]::Min($Rect[2], $bitmap.Width - $x); $h = [Math]::Min($Rect[3], $bitmap.Height - $y)
        $outW = [Math]::Max(1, [int]($w * $Scale)); $outH = [Math]::Max(1, [int]($h * $Scale))
        $cropped = New-Object System.Drawing.Bitmap $outW, $outH
        $g = [System.Drawing.Graphics]::FromImage($cropped)
        $g.InterpolationMode = [System.Drawing.Drawing2D.InterpolationMode]::HighQualityBicubic
        $g.DrawImage($bitmap, (New-Object System.Drawing.Rectangle 0, 0, $outW, $outH),
                     (New-Object System.Drawing.Rectangle $x, $y, $w, $h), [System.Drawing.GraphicsUnit]::Pixel)
        $g.Dispose(); $bitmap.Dispose(); $bitmap = $cropped
    }
    $bitmap.Save("$script:QuietShots\$name.png")
    $bitmap.Dispose()
}
# The game's UI state as text (cheaper than a screenshot): presses Ctrl+F12, which logs one "UI STATE: header='..' sub='..'
# tab=.. chosen_piece='..' hover='..' status='..'" line, and returns the newest such line from the log.
function Get-QuietUiState([int]$processId) {
    $log = Join-Path $script:QuietRoot "build\quiet_log.txt"
    Send-QuietKey $processId 0x7B $true                    # Ctrl+F12 (VK_F12)
    for ($i = 0; $i -lt 20; $i++) {
        Start-Sleep -Milliseconds 100
        $line = @(Select-String -Path $log -Pattern "UI STATE:" -SimpleMatch -ErrorAction SilentlyContinue)[-1]
        if ($line) { return $line.Line.Substring($line.Line.IndexOf("UI STATE:")) }
    }
}# The user's cursor position and foreground window now, to prove a test left them alone.
function Get-QuietUserState {
    $p = New-Object QuietHost+POINT
    [QuietHost]::GetCursorPos([ref]$p) | Out-Null
    return @{ CursorX = $p.X; CursorY = $p.Y; Foreground = [QuietHost]::GetForegroundWindow() }
}
