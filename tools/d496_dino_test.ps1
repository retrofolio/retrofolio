param([string]$Host_ = "<device-ip>", [int]$Frames = 12, [int]$IntervalMs = 400)
function K($k) { try { Invoke-WebRequest -Uri "http://$Host_/key?k=$k" -TimeoutSec 6 -UseBasicParsing | Out-Null } catch {} }
function D() { try { (Invoke-WebRequest -Uri "http://$Host_/dino" -TimeoutSec 6 -UseBasicParsing).Content.Trim() } catch { "ERR" } }

"before: " + (D)
K 'space'
Start-Sleep -Milliseconds 350
for ($i = 0; $i -lt $Frames; $i++) {
    $s = D -replace "`r?`n", " | "
    "[{0,2}] {1}" -f $i, $s
    Start-Sleep -Milliseconds $IntervalMs
}
"--- diag restart ---"
$diag = (Invoke-WebRequest -Uri "http://$Host_/diag" -TimeoutSec 15 -UseBasicParsing).Content
$diag -split "`n" | Select-String -Pattern 'version:|Restart history|#\d |rst=|Crumb|key ' | Select-Object -First 24 | ForEach-Object { $_.Line }