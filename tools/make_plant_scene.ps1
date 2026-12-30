# Write the fluids test plant (saves/plant.json) for the Debug and Release builds: one 3D world, 16 x 12 cells, holding
#  - a reactor of reacting "reagent" at 300 kPa that heats up and bursts at 450 kPa (about 50 s after the world starts
#    running), piped to a buffer tank through a shut valve (open it on the FLUID card to relieve the reactor);
#  - a water tower on a two-layer pedestal piped to a tank on the floor through a shut valve (gravity flow);
#  - a sealed water tank at 600 kPa beside a crate (break it with the Blast tool, or lower its Burst, to see the jet);
#  - a walled pit flooded 0.7 m deep with three boxes: a light crate (floats), a heavy one (sinks) and a "diver" with
#    health (drowns after its 10 s of breath);
#  - a wall of world cells behind the reactor, to break with the Blast tool (a world cell is a metre, more than the
#    reactor's burst reaches).
# Every body is named (LABEL); turn on the toolbar's Names toggle to see them.
# The world starts running (the reactor bursts about 50 s after loading; pause the world to stop it). Usage: powershell -File tools\make_plant_scene.ps1
$ErrorActionPreference = 'Stop'
$root = Split-Path $PSScriptRoot -Parent
$inv = [Globalization.CultureInfo]::InvariantCulture
function F([double]$v) { $v.ToString('0.######', $inv) }
function V([double[]]$a) { '[' + (($a | ForEach-Object { F $_ }) -join ',') + ']' }

# --- The world's grid: 16 x 12 present cells; solid floor-layer cells (2D) and the volume's own cells (layers 1+) ---
$cols = 16; $rows = 12; $layers = 5
$solid = New-Object 'bool[]' ($cols * $rows)
$volume = New-Object 'int[]' ($cols * $rows * ($layers - 1)) # Layer 1 up: 0 empty, 1 the palette's tile
function Solid([int]$x, [int]$y) { $script:solid[$y * $cols + $x] = $true }
function Cube([int]$x, [int]$y, [int]$z) { if ($z -eq 0) { Solid $x $y } else { $script:volume[(($z - 1) * $rows + $y) * $cols + $x] = 1 } }
# The pit: a ring of floor-layer cells round columns 11..13, rows 2..4.
for ($x = 10; $x -le 14; $x++) { Solid $x 1; Solid $x 5 }
for ($y = 2; $y -le 4; $y++) { Solid 10 $y; Solid 14 $y }
# The water tower's pedestal: columns 8..9, rows 7..8, layers 0 and 1 (its top 2 m up).
foreach ($x in 8, 9) { foreach ($y in 7, 8) { Cube $x $y 0; Cube $x $y 1 } }
# The wall behind the reactor: columns 1..5 of row 6, layers 0..1.
for ($x = 1; $x -le 5; $x++) { Cube $x 6 0; Cube $x 6 1 }

# Run-length text "index:count,..." of an int sequence.
function Runs([int[]]$values) {
    $out = New-Object Collections.Generic.List[string]; $run = $values[0]; $n = 0
    foreach ($v in $values) { if ($v -ne $run) { $out.Add("${run}:$n"); $run = $v; $n = 0 }; $n++ }
    $out.Add("${run}:$n"); $out -join ','
}
$cellIndex = $solid | ForEach-Object { if ($_) { 1 } else { 0 } }
$cellsJson = '{"palette":[{},{"flags":["solid","present"],"tile":"terracotta"}],"runs":"' + (Runs $cellIndex) + '"}'
$volumeJson = '{"palette":["terracotta"],"runs":"' + (Runs $volume) + '"}'

# The flood: 0.7 of water in the pit's nine cells.
$spill = New-Object Collections.Generic.List[string]
for ($y = 2; $y -le 4; $y++) { for ($x = 11; $x -le 13; $x++) { $spill.Add("$x,$y,0,0,0.7") } }
$spillsJson = '{"fluids":["water"],"cells":[' + ($spill -join ',') + ']}'

# --- Bodies ---
$common = '"vel":[0,0,0],"spin":[0,0,0],"restitution":0.2,"friction":0.6,"roles":["body"],"collides_with":["wall","body","projectile"],"capabilities":[],"constraints":[],"visible":true,"selectable":true,"sleep_timer":0'
$steel = '"palette":[{"density":2.7777779,"hardness":2000,"brittleness":0.3,"cohesion":0.5,"melting_point":1000,"variation":0.5,"grip":1,"bounce":1}],"looks":[{"texture":"","colour":[0,0,0,0],"variety":0}],"breaks":0'
# A hollow matter cube of n cells of 0.1 a side (walls one cell thick), as matter-component runs [material,count,...].
function HollowCube([int]$n) {
    $runs = New-Object Collections.Generic.List[int]; $run = -1; $count = 0
    for ($z = 0; $z -lt $n; $z++) { for ($y = 0; $y -lt $n; $y++) { for ($x = 0; $x -lt $n; $x++) {
        $m = if ($x -eq 0 -or $y -eq 0 -or $z -eq 0 -or $x -eq $n - 1 -or $y -eq $n - 1 -or $z -eq $n - 1) { 1 } else { 0 }
        if ($m -ne $run) { if ($count -gt 0) { $runs.Add($run); $runs.Add($count) }; $run = $m; $count = 0 }
        $count++ } } }
    $runs.Add($run); $runs.Add($count); '[' + ($runs -join ',') + ']'
}
# The gas (mol) of a headspace at a pressure (kPa) and temperature (K): n = p V / (R T).
function Gas([double]$capacity, [double]$liquid, [double]$kpa, [double]$kelvin) { $kpa * ($capacity - $liquid) / (8.314e-3 * $kelvin) }
# A container: a hollow matter cube of n cells centred at (x, y, z) holding a FLUID.
function Container([int]$sid, [int]$n, [double]$x, [double]$y, [double]$z, [int[]]$fill, [string]$fluidJson, [string]$name) {
    $h = $n * 0.05
    '{"sid":' + $sid + ',"pos":' + (V $x, $y, $z) + ',"rot":[0,0,0,1],' + $common + ',"fill":' + (V $fill) + ',"line":[24,30,35,255],' +
    '"components":{"matter":{"cell_size":0.1,"origin":' + (V (-$h), (-$h), (-$h)) + ',"dims":[' + "$n,$n,$n" + '],"cells":' + (HollowCube $n) + ',' + $steel + '},"fluid":' + $fluidJson + ',"label":{"text":"' + $name + '"}}}'
}
function Fluid([string]$type, [double]$capacity, [double]$liquid, [double]$kpa, [double]$burst, [int]$pipeTo, [double]$pipeArea, [double]$valve) {
    $s = '{"type":"' + $type + '","capacity":' + (F $capacity) + ',"liquid":' + (F $liquid) + ',"gas":' + (F (Gas $capacity $liquid $kpa 293.15)) + ',"temperature":293.15'
    if ($burst -gt 0) { $s += ',"burst":' + (F $burst) }
    if ($pipeArea -gt 0) { $s += ',"pipe_to":' + $pipeTo + ',"pipe_area":' + (F $pipeArea) + ',"valve":' + (F $valve) }
    $s + '}'
}
function Box([int]$sid, [double[]]$half, [double[]]$pos, [double]$mass, [int[]]$fill, [string]$name, [string]$health) {
    $components = '{"label":{"text":"' + $name + '"}' + $(if ($health) { ',"health":' + $health } else { '' }) + '}'
    '{"sid":' + $sid + ',"shape":"box","half":' + (V $half) + ',"pos":' + (V $pos) + ',"rot":[0,0,0,1],' + $common.Replace('"capabilities":[]', $(if ($health) { '"capabilities":["damageable"]' } else { '"capabilities":[]' })) +
        ',"mass":' + (F $mass) + ',"fill":' + (V $fill) + ',"line":[24,30,35,255],"components":' + $components + '}'
}
# Inner volumes: a cube of n cells has (n - 2) x 0.1 m inside.
function Inner([int]$n) { [Math]::Pow(($n - 2) * 0.1, 3) }
$bodies = @(
    # Reactor (sid 10): reagent, 300 kPa, bursts at 450; its pipe to the buffer (11) is shut.
    (Container 10 15 3.0 3.0 0.75 @(150, 70, 40, 255) (Fluid 'reagent' (Inner 15) 1.5 300 450 11 0.01 0) 'Reactor'),
    # Buffer tank (sid 11): air only.
    (Container 11 12 6.0 3.0 0.6 @(90, 110, 120, 255) (Fluid 'water' (Inner 12) 0 101.325 0 0 0 0) 'Buffer tank'),
    # Water tower (sid 12) on its pedestal (top 2 m up), piped to the floor tank (13) through a shut valve.
    (Container 12 12 9.0 8.0 2.6 @(70, 110, 160, 255) (Fluid 'water' (Inner 12) 0.8 101.325 0 13 0.01 0) 'Water tower'),
    # Floor tank (sid 13).
    (Container 13 15 12.5 8.5 0.75 @(70, 110, 160, 255) (Fluid 'water' (Inner 15) 0.2 101.325 0 0 0 0) 'Floor tank'),
    # Pressurised tank (sid 14) at 600 kPa, and the crate its jet would hit (sid 15).
    (Container 14 12 3.0 9.5 0.6 @(120, 120, 130, 255) (Fluid 'water' (Inner 12) 0.6 600 0 0 0 0) 'Pressurised tank'),
    (Box 15 @(0.3, 0.3, 0.3) @(4.6, 9.5, 0.3) 0.2 @(160, 120, 70, 255) 'Crate' ''),
    # The pit: a light crate, a heavy crate and a diver with health.
    (Box 16 @(0.3, 0.3, 0.3) @(11.5, 2.5, 1.4) 0.05 @(190, 150, 90, 255) 'Light crate' ''),
    (Box 17 @(0.25, 0.25, 0.25) @(13.4, 2.6, 1.4) 1.0 @(90, 90, 100, 255) 'Heavy crate' ''),
    (Box 18 @(0.15, 0.15, 0.15) @(12.5, 4.0, 1.2) 0.2 @(200, 40, 40, 255) 'Diver' '{"current":100,"max":100}')
)

$world = '{"sid":2,"kind":"world","engine":"3d","parent":1,"gravity":0,"height_gravity":9.8,"flags":["visible","draggable"],"mode":"running",' +
    '"fill":[232,224,198,255],"line":[96,108,56,150],"frame":{"origin":[2,2],"u":[1,0],"v":[0,1],"local_min":[0,0],"local_max":[' + "$cols,$rows" + ']},' +
    '"grid":{"origin":[0,0],"columns":' + $cols + ',"rows":' + $rows + ',"layers":' + $layers + '},"container":{"restitution":0.4,"friction":0.8},' +
    '"cells":' + $cellsJson + ',"volume":' + $volumeJson + ',"spills":' + $spillsJson + ',"entities":[],"bodies":[' + ($bodies -join ',') + '],"sleep_pairs":[],"noted_gone":[]}'
# The root world as every build makes it (its grid must match: 500 x 500 from -250).
$rootWorld = '{"sid":1,"kind":"root","engine":"2d","gravity":0,"height_gravity":9.8,"flags":[],"mode":"paused","fill":[0,0,0,0],"line":[0,0,0,0],' +
    '"frame":{"origin":[0,0],"u":[1,0],"v":[0,1],"local_min":[0,0],"local_max":[500,500]},"grid":{"origin":[-250,-250],"columns":500,"rows":500},' +
    '"container":{"restitution":0.4,"friction":0.8},"cells":{"palette":[{}],"runs":"0:250000"},"entities":[],"sleep_pairs":[],"noted_gone":[]}'
$scene = '{"schema_version":6,"meta":{"app":"raylib-game","world_count":2,"entity_count":' + $bodies.Count + '},' +
    '"camera":{"focus":[10,8],"zoom":1.6,"rotation":0,"tilt":1.0,"distance":24},"worlds":[' + $rootWorld + ',' + $world + ']}'

# The reacting fluid the reactor holds (it gives off heat while held).
$reagent = '{ "schema_version": 1, "density": 1.2, "viscosity": 0.002, "colour": [230, 140, 40, 180], "damage_per_second": 5, "specific_heat": 3000, "heat": 10000 }'
Set-Content -Path (Join-Path $root 'src\engine\fluids\reagent.json') -Value $reagent
foreach ($config in 'Debug', 'Release') {
    $dir = Join-Path $root "build\$config\raylib-game"
    if (Test-Path $dir) {
        New-Item -ItemType Directory -Force -Path "$dir\saves", "$dir\fluids" | Out-Null
        [IO.File]::WriteAllText("$dir\saves\plant.json", $scene)
        Set-Content -Path "$dir\fluids\reagent.json" -Value $reagent
        "wrote $dir\saves\plant.json"
    }
}
