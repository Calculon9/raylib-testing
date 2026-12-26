# Joins the side-panel crop of several screenshots into one strip; shots live under the repository root.
$script:LabShotsDir = Join-Path (Split-Path $PSScriptRoot -Parent) ".agents\tasks\layer-test"
function New-Strip([string[]]$names,[string]$out){
 $w=300;$h=420; $bmp=New-Object System.Drawing.Bitmap ($w*$names.Count),$h; $g=[System.Drawing.Graphics]::FromImage($bmp)
 for($i=0;$i -lt $names.Count;$i++){ $s=[System.Drawing.Bitmap]::FromFile("$script:LabShotsDir\$($names[$i]).png")
  $g.DrawImage($s,[System.Drawing.Rectangle]::new($i*$w,0,$w,$h),[System.Drawing.Rectangle]::new(1626,90,300,420),[System.Drawing.GraphicsUnit]::Pixel); $s.Dispose() }
 $bmp.Save("$script:LabShotsDir\$out.png"); $g.Dispose();$bmp.Dispose() }
