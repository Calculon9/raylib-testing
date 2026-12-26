# Throwaway helpers for driving the running game window during a test: focus it, send keys and clicks, screenshot it.
Add-Type -AssemblyName System.Drawing
if (-not ("GameWin" -as [type])) {
Add-Type @'
using System; using System.Runtime.InteropServices;
public static class GameWin {
  [StructLayout(LayoutKind.Sequential)] public struct RECT { public int L, T, R, B; }
  [DllImport("user32.dll")] public static extern bool GetWindowRect(IntPtr h, out RECT r);
  [DllImport("user32.dll")] public static extern bool SetForegroundWindow(IntPtr h);
  [DllImport("user32.dll")] public static extern bool SetCursorPos(int x, int y);
  [DllImport("user32.dll")] public static extern void mouse_event(uint f, int x, int y, uint d, UIntPtr e);
  [DllImport("user32.dll")] public static extern void keybd_event(byte vk, byte scan, uint flags, UIntPtr extra);
  [DllImport("user32.dll")] public static extern uint MapVirtualKey(uint code, uint type);
}
'@
}
# Screenshots are saved under the repository root (the parent of this tools folder).
$script:LabShotsDir = Join-Path (Split-Path $PSScriptRoot -Parent) ".agents\tasks\layer-test"
function Get-GameRect {
    $handle = (Get-Process raylib-game).MainWindowHandle
    [GameWin]::SetForegroundWindow($handle) | Out-Null
    Start-Sleep -Milliseconds 250
    $rect = New-Object GameWin+RECT
    [GameWin]::GetWindowRect($handle, [ref]$rect) | Out-Null
    return $rect
}
function Save-GameShot([string]$name) {
    $rect = Get-GameRect
    $bitmap = New-Object System.Drawing.Bitmap ($rect.R - $rect.L), ($rect.B - $rect.T)
    $graphics = [System.Drawing.Graphics]::FromImage($bitmap)
    $graphics.CopyFromScreen($rect.L, $rect.T, 0, 0, $bitmap.Size)
    $bitmap.Save("$script:LabShotsDir\$name.png")
    $graphics.Dispose(); $bitmap.Dispose()
}
function Send-GameKey([byte]$vk, [bool]$ctrl = $false) {
    Get-GameRect | Out-Null
    $scanKey = [byte][GameWin]::MapVirtualKey($vk, 0)
    if ($ctrl) { [GameWin]::keybd_event(0x11, [byte][GameWin]::MapVirtualKey(0x11, 0), 0, [UIntPtr]::Zero) }
    [GameWin]::keybd_event($vk, $scanKey, 0, [UIntPtr]::Zero); Start-Sleep -Milliseconds 80
    [GameWin]::keybd_event($vk, $scanKey, 2, [UIntPtr]::Zero)
    if ($ctrl) { [GameWin]::keybd_event(0x11, [byte][GameWin]::MapVirtualKey(0x11, 0), 2, [UIntPtr]::Zero) }
}
function Send-GameClick([int]$x, [int]$y) {
    $rect = Get-GameRect
    [GameWin]::SetCursorPos($rect.L + $x, $rect.T + $y) | Out-Null; Start-Sleep -Milliseconds 150
    [GameWin]::mouse_event(2, 0, 0, 0, [UIntPtr]::Zero); Start-Sleep -Milliseconds 70
    [GameWin]::mouse_event(4, 0, 0, 0, [UIntPtr]::Zero)
}
