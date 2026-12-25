param([string]$Host_ = "<device-ip>")
function K($k) { try { Invoke-WebRequest -Uri "http://$Host_/key?k=$k" -TimeoutSec 6 -UseBasicParsing | Out-Null } catch { "K_ERR $k" } }
function SendTxt($s) {
    foreach ($c in $s.ToCharArray()) {
        $kk = if ($c -eq ' ') { 'space' } else { [string]$c }
        K $kk
        Start-Sleep -Milliseconds 90
    }
}
function GrabOled($n) { & "D:\Espressif\python_env\idf5.4_py3.11_env\Scripts\python.exe" "$env:TEMP\grab_oled.py" "$n.png" 4 | Out-Null }
function GrabFb($n) { & "D:\Espressif\python_env\idf5.4_py3.11_env\Scripts\python.exe" "$env:TEMP\grab.py" "$n.png" 2 | Out-Null }

"--- drop food ---"
SendTxt "drop food"; K 'enter'; Start-Sleep -Milliseconds 1500
GrabFb "adv3_drop"; GrabOled "adv3_drop_oled"
"--- get food ---"
SendTxt "get food"; Start-Sleep -Milliseconds 200
K 'enter'; Start-Sleep -Milliseconds 1200
GrabFb "adv4_get"; GrabOled "adv4_get_oled"
"完成"