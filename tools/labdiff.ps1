# Screenshot comparison helpers; shots live under the repository root (the parent of this tools folder).
$script:LabShotsDir = Join-Path (Split-Path $PSScriptRoot -Parent) ".agents\tasks\layer-test"
function Compare-Shots([string]$a,[string]$b,[int]$tol=6){
 $d=$script:LabShotsDir; $x=[System.Drawing.Bitmap]::FromFile("$d\$a.png"); $y=[System.Drawing.Bitmap]::FromFile("$d\$b.png")
 $n=0;$diff=0;$max=0
 for($j=70;$j -lt 1060;$j+=3){ for($i=352;$i -lt 1620;$i+=3){ $p=$x.GetPixel($i,$j);$q=$y.GetPixel($i,$j); $m=[Math]::Max([Math]::Abs($p.R-$q.R),[Math]::Max([Math]::Abs($p.G-$q.G),[Math]::Abs($p.B-$q.B))); $n++; if($m -gt $tol){$diff++}; if($m -gt $max){$max=$m} } }
 $x.Dispose();$y.Dispose(); "{0} vs {1}: {2} of {3} viewport samples differ by more than {4} (max channel diff {5})" -f $a,$b,$diff,$n,$tol,$max }
function Get-DiffBox([string]$a,[string]$b,[int]$tol=6){
 $d=$script:LabShotsDir; $x=[System.Drawing.Bitmap]::FromFile("$d\$a.png"); $y=[System.Drawing.Bitmap]::FromFile("$d\$b.png"); $x0=9999;$y0=9999;$x1=0;$y1=0;$n=0
 for($j=70;$j -lt 1060;$j+=1){ for($i=352;$i -lt 1620;$i+=1){ $p=$x.GetPixel($i,$j);$q=$y.GetPixel($i,$j); if([Math]::Max([Math]::Abs($p.R-$q.R),[Math]::Max([Math]::Abs($p.G-$q.G),[Math]::Abs($p.B-$q.B))) -gt $tol){$n++; $x0=[Math]::Min($x0,$i);$y0=[Math]::Min($y0,$j);$x1=[Math]::Max($x1,$i);$y1=[Math]::Max($y1,$j)} } }
 $x.Dispose();$y.Dispose(); "{0} vs {1}: {2} px differ, bounding box x {3}-{4}, y {5}-{6}" -f $a,$b,$n,$x0,$x1,$y0,$y1 }
