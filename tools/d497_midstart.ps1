param([string]$Host_ = "<device-ip>", [int]$WaitSec = 13)
function K($k) { try { Invoke-WebRequest -Uri "http://$Host_/key?k=$k" -TimeoutSec 6 -UseBasicParsing | Out-Null } catch { "K_ERR $k" } }
function D() { try { (Invoke-WebRequest -Uri "http://$Host_/dino" -TimeoutSec 6 -UseBasicParsing).Content.Trim() -replace "`r?`n"," | " } catch { "ERR" } }
function GrabOled($name) { & "D:\Espressif\python_env\idf5.4_py3.11_env\Scripts\python.exe" "$env:TEMP\grab_oled.py" "$name.png" 4 | Out-Null }

"clock before: " + (D)
"等 $WaitSec 秒让恐龙走到页面上部中间…"
Start-Sleep -Seconds $WaitSec
GrabOled "d497_clock_mid"
"clock at spawn: " + (D)
K 'space'
Start-Sleep -Milliseconds 250
for ($i=0; $i -lt 6; $i++) {
    "  [t={0}ms] {1}" -f (250 + $i*300), (D)
    if ($i -eq 2) { GrabOled "d497_play_mid" }
    Start-Sleep -Milliseconds 300
}
Start-Sleep -Seconds 3
GrabOled "d497_over_mid"
"after die: " + (D)
K 'esc'; Start-Sleep -Milliseconds 700
GrabOled "d497_back"
"after esc: " + (D)