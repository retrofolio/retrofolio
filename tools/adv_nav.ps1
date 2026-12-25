param([string]$Host_ = "<device-ip>", [string]$Act = "")
function K($k) { try { Invoke-WebRequest -Uri "http://$Host_/key?k=$k" -TimeoutSec 6 -UseBasicParsing | Out-Null } catch { "K_ERR $k" } }
function GrabFb($n) { & "D:\Espressif\python_env\idf5.4_py3.11_env\Scripts\python.exe" "$env:TEMP\grab.py" "$n.png" 2 | Out-Null }
function GrabOled($n) { & "D:\Espressif\python_env\idf5.4_py3.11_env\Scripts\python.exe" "$env:TEMP\grab_oled.py" "$n.png" 4 | Out-Null }

switch ($Act) {
    "clean" { 1..8 | ForEach-Object { K 'bsp'; Start-Sleep -Milliseconds 120 }; Start-Sleep -Milliseconds 600; GrabFb "nav_clean" }
    "home"  { K 'esc'; Start-Sleep -Milliseconds 500; K 'esc'; Start-Sleep -Milliseconds 500; K 'esc'; Start-Sleep -Milliseconds 900; GrabFb "nav_home"; GrabOled "nav_home_oled" }
    "right" { K 'right'; Start-Sleep -Milliseconds 700; GrabFb "nav_right" }
    "enter" { K 'enter'; Start-Sleep -Milliseconds 900; GrabFb "nav_enter" }
    "shot"  { GrabFb "nav_shot"; GrabOled "nav_shot_oled" }
}