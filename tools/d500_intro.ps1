param([string]$Host_ = "<device-ip>", [int]$WaitSec = 13)
function K($k) { try { Invoke-WebRequest -Uri "http://$Host_/key?k=$k" -TimeoutSec 6 -UseBasicParsing | Out-Null } catch { "K_ERR $k" } }
function D() { try { (Invoke-WebRequest -Uri "http://$Host_/dino" -TimeoutSec 6 -UseBasicParsing).Content.Trim() -replace "`r?`n"," | " } catch { "ERR" } }
function GrabOled($name) { & "D:\Espressif\python_env\idf5.4_py3.11_env\Scripts\python.exe" "$env:TEMP\grab_oled.py" "$name.png" 4 | Out-Null }

"clock: " + (D)
Start-Sleep -Seconds $WaitSec
K 'space'
Start-Sleep -Milliseconds 300
for ($i = 0; $i -lt 10; $i++) {
    "  [t={0,4}ms] {1}" -f (300 + $i*220), (D)
    if ($i -eq 1) { GrabOled "d500_intro_step" }
    if ($i -eq 5) { GrabOled "d500_intro_step2" }
    Start-Sleep -Milliseconds 220
}
Start-Sleep -Seconds 3
GrabOled "d500_over"
"over: " + (D)
K 'esc'; Start-Sleep -Milliseconds 700
"back: " + (D)