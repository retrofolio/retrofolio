param([string]$Host_ = "<device-ip>")
function K($k) { try { Invoke-WebRequest -Uri "http://$Host_/key?k=$k" -TimeoutSec 5 -UseBasicParsing | Out-Null } catch {} }
function Shot($n) { & "D:\Espressif\python_env\idf5.4_py3.11_env\Scripts\python.exe" "$env:TEMP\grab.py" "$n.png" 2 | Out-Null }
function Oled($n) { & "D:\Espressif\python_env\idf5.4_py3.11_env\Scripts\python.exe" "$env:TEMP\grab_oled.py" "$n.png" 4 | Out-Null }

K 'esc'; Start-Sleep -Milliseconds 350; K 'esc'; Start-Sleep -Milliseconds 350; K 'esc'; Start-Sleep -Milliseconds 600
K 'right'; Start-Sleep -Milliseconds 200; K 'right'; Start-Sleep -Milliseconds 200; K 'right'; Start-Sleep -Milliseconds 200
K 'enter'; Start-Sleep -Milliseconds 700
1..5 | ForEach-Object { K 'right'; Start-Sleep -Milliseconds 200 }
K 'enter'; Start-Sleep -Milliseconds 700
K 'right'; Start-Sleep -Milliseconds 200
K 'enter'; Start-Sleep -Milliseconds 1200
K 'enter'; Start-Sleep -Milliseconds 1100
Shot "s1_adv"; Oled "s1_adv_oled"
"--- 试按 1 拾取 ---"
K '1'; Start-Sleep -Milliseconds 1600
Shot "s2_pick"; Oled "s2_pick_oled"
"完成"