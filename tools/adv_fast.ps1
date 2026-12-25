param([string]$Host_ = "<device-ip>")
function K($k) { try { Invoke-WebRequest -Uri "http://$Host_/key?k=$k" -TimeoutSec 5 -UseBasicParsing | Out-Null } catch {} }
function Shot($n) { & "D:\Espressif\python_env\idf5.4_py3.11_env\Scripts\python.exe" "$env:TEMP\grab.py" "$n.png" 2 | Out-Null }
function Oled($n) { & "D:\Espressif\python_env\idf5.4_py3.11_env\Scripts\python.exe" "$env:TEMP\grab_oled.py" "$n.png" 4 | Out-Null }

"--- 回首页 ---"
K 'esc'; Start-Sleep -Milliseconds 350; K 'esc'; Start-Sleep -Milliseconds 350; K 'esc'; Start-Sleep -Milliseconds 600
"--- 应用 -> 游戏 -> 巨洞 ---"
K 'right'; Start-Sleep -Milliseconds 200; K 'right'; Start-Sleep -Milliseconds 200; K 'right'; Start-Sleep -Milliseconds 200
K 'enter'; Start-Sleep -Milliseconds 700
1..5 | ForEach-Object { K 'right'; Start-Sleep -Milliseconds 200 }
K 'enter'; Start-Sleep -Milliseconds 700
K 'right'; Start-Sleep -Milliseconds 200
K 'enter'; Start-Sleep -Milliseconds 1100
K 'enter'; Start-Sleep -Milliseconds 1000
K 'right'; Start-Sleep -Milliseconds 1200
Shot "r_a_four"; Oled "r_a_four_oled"
"--- 拿两件，剩 3 槽 ---"
K '1'; Start-Sleep -Milliseconds 1300
K '1'; Start-Sleep -Milliseconds 1400
Shot "r_b_three"; Oled "r_b_three_oled"
"完成"