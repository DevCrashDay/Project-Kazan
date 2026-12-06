param(
  [Parameter(Mandatory=$true)][string]$Path,
  [Parameter(Mandatory=$true)][string]$Pattern,
  [int]$Last = 0,
  [int]$First = 0
)
$m = Select-String -Path $Path -Pattern $Pattern
Write-Host ("[" + $Pattern + "] matches=" + @($m).Count)
$sel = $m
if ($Last -gt 0)  { $sel = $m | Select-Object -Last $Last }
if ($First -gt 0) { $sel = $m | Select-Object -First $First }
foreach ($x in $sel) { Write-Host $x.Line }
