param([string]$Host_ = "<device-ip>", [int]$WaitSec = 21)
function K($k) { try { Invoke-WebRequest -Uri "http://$Host_/key?k=$k" -TimeoutSec 6 -UseBasicParsing | Out-Null } catch {} }
function D() { try { (Invoke-WebRequest -Uri "http://$Host_/dino" -TimeoutSec 6 -UseBasicParsing).Content.Trim() -replace "`r?`n"," | " } catch { "ERR" } }
function GrabOled($name) { & "D:\Espressif\python_env\idf5.4_py3.11_env\Scripts\python.exe" "$env:TEMP\grab_oled.py" "$name.png" 4 | Out-Null }

"clock: " + (D)
Start-Sleep -Seconds $WaitSec
K 'space'
Start-Sleep -Milliseconds 250
"--- 走回起点 ---"
for ($i = 0; $i -lt 6; $i++) { "  {0}" -f (D); Start-Sleep -Milliseconds 300 }
"--- 到位后原地等（不动 3 秒） ---"
Start-Sleep -Seconds 3
"  ready态: " + (D)
GrabOled "d502_ready"
"  ready态(抓完): " + (D)
"--- 再按空格开跑 ---"
K 'space'
for ($i = 0; $i -lt 5; $i++) { "  {0}" -f (D); Start-Sleep -Milliseconds 350 }
GrabOled "d502_run"
"--- 等撞死 ---"
Start-Sleep -Seconds 4
"  {0}" -f (D)
GrabOled "d502_over"
"--- 重开（应直接回到ready） ---"
K 'space'; Start-Sleep -Milliseconds 400
"  {0}" -f (D)
K 'esc'; Start-Sleep -Milliseconds 600
"  esc后: " + (D)