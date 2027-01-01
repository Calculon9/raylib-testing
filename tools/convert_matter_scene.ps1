# Brings a scene saved before the matter piece existed up to the current format: every 3D matter body record (no "shape",
# a "matter" component) gets the {"shape":"matter"} entry in its "pieces" (docs/guide/matter.md). A copy of the file is kept
# beside it as <file>.before_matter_piece. Running it again changes nothing (a converted record no longer matches).
# Usage: powershell -File tools\convert_matter_scene.ps1 -Path user\saves\quicksave.json
param([Parameter(Mandatory = $true)][string]$Path)
$text = [IO.File]::ReadAllText($Path)
# A 3D body record is one line starting {"sid":N,"pos": (its shape keys are absent for a matter body).
$pattern = '(?m)^(\s*\{"sid":\d+,)("pos":[^\r\n]*"matter":\{)'
$count = ([regex]::Matches($text, $pattern)).Count
if ($count -eq 0)
{
    "$Path : no old matter bodies"
    return
}
Copy-Item -LiteralPath $Path -Destination ($Path + '.before_matter_piece') -Force
$converted = [regex]::Replace($text, $pattern, '$1"pieces":[{"shape":"matter"}],$2')
[IO.File]::WriteAllText($Path, $converted, (New-Object Text.UTF8Encoding $false))
"$Path : converted $count matter bodies"
