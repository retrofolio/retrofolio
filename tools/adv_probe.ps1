param([string]$Host_ = "<device-ip>")
function K($k) { try { Invoke-WebRequest -Uri "http://$Host_/key?k=$k" -TimeoutSec 6 -UseBasicParsing | Out-Null } catch { "K_ERR $k" } }
function Grab() {
    & "D:\Espressif\python_env\idf5.4_py3.11_env\Scripts\python.exe" "$env:TEMP\grab.py" "adv_probe.png" 2 | Out-Null
    & "D:\Espressif\python_env\idf5.4_py3.11_env\Scripts\python.exe" "$env:TEMP\grab_oled.py" "adv_probe_oled.png" 4 | Out-Null
}
# 回首页：多按几次 esc
1..3 | ForEach-Object { K 'esc'; Start-Sleep -Milliseconds 250 }
Start-Sleep -Milliseconds 400
Grab
"抓完"