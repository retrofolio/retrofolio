param([string]$Host_ = "<device-ip>")
function K($k) { try { Invoke-WebRequest -Uri "http://$Host_/key?k=$k" -TimeoutSec 6 -UseBasicParsing | Out-Null } catch { "K_ERR $k" } }
function GrabOled($n) { & "D:\Espressif\python_env\idf5.4_py3.11_env\Scripts\python.exe" "$env:TEMP\grab_oled.py" "$n.png" 4 | Out-Null }
function GrabFb($n) { & "D:\Espressif\python_env\idf5.4_py3.11_env\Scripts\python.exe" "$env:TEMP\grab.py" "$n.png" 2 | Out-Null }
K 'esc'; Start-Sleep -Milliseconds 900
GrabOled "adv1_room_oled"; GrabFb "adv1_room"
"1) 房间态已抓"
K '1'; Start-Sleep -Milliseconds 1200
GrabOled "adv2_get_oled"; GrabFb "adv2_get"
"2) 拾取后已抓"