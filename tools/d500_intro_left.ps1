param([string]$Host_ = "<device-ip>", [int]$WaitSec = 24)
function K($k) { try { Invoke-WebRequest -Uri "http://$Host_/key?k=$k" -TimeoutSec 6 -UseBasicParsing | Out-Null } catch {} }
function D() { try { (Invoke-WebRequest -Uri "http://$Host_/dino" -TimeoutSec 6 -UseBasicParsing).Content.Trim() -replace "`r?`n"," | " } catch { "ERR" } }
"clock(等恐龙走到最右): " + (D)
Start-Sleep -Seconds $WaitSec
K 'space'
Start-Sleep -Milliseconds 150
"intro中: " + (D)
& "D:\Espressif\python_env\idf5.4_py3.11_env\Scripts\python.exe" "$env:TEMP\grab_oled.py" "d500_intro_left.png" 4 | Out-Null
"抓完: " + (D)