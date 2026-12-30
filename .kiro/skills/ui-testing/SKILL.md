---
name: ui-testing
description: Run the game quietly in the background and check UI behaviour, selection, panels or the viewport without stealing focus. Use when a change needs an in-game UI check, a screenshot, or clicks, drags and keys sent to the game.
---
# UI testing in the running game

## Start and stop
```powershell
. .\tools\labquiet.ps1
$p = @(Start-QuietGame)[-1]        # Debug build, launched behind other windows; returns the process id
# @(Start-QuietGame -Config Release)[-1] runs the Release build (for timings)
# ... checks ...
Get-Process raylib-game -ErrorAction SilentlyContinue | Stop-Process
```
The game runs with its own scratch user folder (`build\scratch\quiet_user`, `-UserDir` to change it), so a check starts in the default scene and never reads or writes the real saves and settings in `user\`. To check a scene, copy it to `build\scratch\quiet_user\saves\quicksave.json` first.

## Cheapest check first
1. **Text:** `Get-QuietUiState $p` presses Ctrl+F12 and returns one `UI STATE:` line from `build\quiet_log.txt`:
   header, sub-line, tab, chosen piece, selection, hover, status. Use it whenever text answers the question.
2. **Cropped image:** `Save-QuietShot $p name -Region LeftPanelHeader|LeftPanel|RightPanel|StatusBar|Viewport`, or
   `-Rect x,y,w,h`, optionally `-Scale 0.5`. Saved to `.agents\tasks\layer-test\name.png`; view with read_file.
3. **Full window** (`Save-QuietShot $p name`): only when the whole layout matters.
Also check `build\quiet_err.txt` for errors.

## Input helpers
- `Send-QuietClick $p x y [$ctrl] [$shift] [-Alt]`, `Send-QuietDrag $p x1 y1 x2 y2 [steps] [$ctrl] [$shift]`,
  `Send-QuietMove $p x y`, `Send-QuietWheel $p x y notches`, `Send-QuietKey $p vk [$ctrl] [$shift]` (Ctrl+Z: `0x5A $true`),
  `Send-QuietMouse $p msg x y flags` (right button: 0x0204 down, 0x0205 up).

## Coordinates (default scene and window size)
| Target | Coordinates |
|---|---|
| Entity Manager tabs | PHYS (33,99), FLAGS (90,99), COMP (147,99), LOOK (200,99), COLLIDER (53,124), TREE (126,124) |
| Default tilted view | 2D body (580,545), 3D red body (1257,745) |
| Panel scroll | `Send-QuietWheel $p 150 400 -5` |
| Flat camera view | FLAT button (60,785) |

## Gestures
- Click selects a body; Ctrl or Shift click toggles; drag on empty space is a marquee (Ctrl or Shift adds).
- Plain click on an already-selected body, or Alt+click on any body, chooses the collider piece under the pointer.
- Shift+drag on a selected 3D body turns it. Ctrl+Z / Ctrl+Y undo and redo.
- Create menu: `Send-QuietMove` to the spot, then right button down/up; click ENTITY, then a shape or a FUNCTIONAL
  item (rotor, gear, portal). In flat view at (800,600) the menu's ENTITY row is at (893,648) and gear at (1070,805).
- New bodies go in the root world, which is not simulated: put them in a nested world (e.g. World 1) to see physics.
