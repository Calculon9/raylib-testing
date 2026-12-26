# Quiet drop test for matter fragmentation: converts the default scene's red body to matter, sets its substance, lifts it
# and lets it fall, saving frames after the impact. Usage: . .\tools\drop_test.ps1; Invoke-DropTest name brittleness cohesion
. "$PSScriptRoot\labquiet.ps1"
function Set-QuietField([int]$id, [int]$x, [int]$y, [string]$text) {
    Send-QuietClick $id $x $y
    Start-Sleep -Milliseconds 600
    Send-QuietKey $id 0x23
    for ($i = 0; $i -lt 30; $i++) { Send-QuietKey $id 0x08 }
    Send-QuietText $id $text
    Start-Sleep -Milliseconds 300
    Send-QuietKey $id 0x0D
    Start-Sleep 1
}
function Invoke-DropTest([string]$name, [string]$brittleness, [string]$cohesion) {
    $id = Start-QuietGame
    Start-Sleep 3
    Send-QuietClick $id 242 785; Start-Sleep 1.5            # 3D view
    Send-QuietClick $id 1257 745; Start-Sleep 1             # Select the red body
    Send-QuietClick $id 33 99; Start-Sleep 1                # PHYS tab
    Set-QuietField $id 212 188 "1.1,1.1,1.1"                # Size
    Set-QuietField $id 212 272 "3.4,2.6,1.2"                # Position
    Send-QuietClick $id 147 99; Start-Sleep 1               # COMP tab
    Send-QuietClick $id 245 543; Start-Sleep 1.5            # CONVERT
    Send-QuietClick $id 29 201; Start-Sleep 1               # Expand MATTER
    Set-QuietField $id 218 341 $brittleness
    Set-QuietField $id 218 369 $cohesion
    Send-QuietClick $id 33 99; Start-Sleep 1                # PHYS tab
    Set-QuietField $id 212 272 "3.4,2.6,7"                  # Lift it
    Send-QuietClick $id 1000 980; Start-Sleep 0.5           # Deselect (click the floor)
    for ($i = 0; $i -lt 90; $i++) {
        Send-QuietKey $id 0x27                              # Step the paused world
        Start-Sleep -Milliseconds 25
        if (@(62, 70, 80, 89) -contains $i) { Save-QuietShot $id ("{0}_{1}" -f $name, $i) }
    }
    Stop-Process -Id $id -Force
    Start-Sleep 1
}
