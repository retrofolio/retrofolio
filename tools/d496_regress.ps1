param([string]$Host_ = "<device-ip>", [string]$Tmp = "$env:TEMP")
function K($k) { try { Invoke-WebRequest -Uri "http://$Host_/key?k=$k" -TimeoutSec 6 -UseBasicParsing | Out-Null } catch { "K_ERR $k" } }
function D() { try { (Invoke-WebRequest -Uri "http://$Host_/dino" -TimeoutSec 6 -UseBasicParsing).Content.Trim() -replace "`r?`n"," | " } catch { "ERR" } }
function FbHash() {
    $p = Join-Path $Tmp "fb_probe.pbm"
    try { Invoke-WebRequest -Uri "http://$Host_/fb" -OutFile $p -TimeoutSec 25 -UseBasicParsing | Out-Null } catch { return "FB_ERR" }
    $h = (Get-FileHash $p -Algorithm SHA1).Hash
    "$h len=$((Get-Item $p).Length)"
}
"fb_before: " + (FbHash)
K 'space'; Start-Sleep -Milliseconds 400
# 连跳三次
for ($i=0; $i -lt 3; $i++) { K 'space'; Start-Sleep -Milliseconds 500 }
"play: " + (D)
Start-Sleep -Seconds 3
"died: " + (D)
# OVER 态按空格重开
K 'space'; Start-Sleep -Milliseconds 500
"retry: " + (D)
Start-Sleep -Seconds 3
"died2: " + (D)
K 'esc'; Start-Sleep -Milliseconds 800
"exit: " + (D)
"fb_after: " + (FbHash)
"--- diag top ---"
$diag = (Invoke-WebRequest -Uri "http://$Host_/diag" -TimeoutSec 15 -UseBasicParsing).Content
$diag -split "`n" | Select-String -Pattern 'version:|#1 |#2 |#3 ' | Select-Object -First 5 | ForEach-Object { $_.Line }