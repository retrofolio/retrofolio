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

"--- 回首页 ---"
K 'esc'; Start-Sleep -Milliseconds 400; K 'esc'; Start-Sleep -Milliseconds 400; K 'esc'; Start-Sleep -Milliseconds 800
"--- 进巨洞 ---"
K 'right'; Start-Sleep -Milliseconds 300; K 'enter'; Start-Sleep -Milliseconds 900
K 'enter'; Start-Sleep -Milliseconds 1500
GrabOled "d503_a_start"
"--- 放干粮 + 放钥匙（四槽）---"
SendTxt "drop food"; K 'enter'; Start-Sleep -Milliseconds 1400
SendTxt "drop keys"; K 'enter'; Start-Sleep -Milliseconds 1600
GrabOled "d503_b_four"; GrabFb "d503_b_four_fb"
"--- 按 Esc 进菜单再退出（刷新一帧）---"
K 'esc'; Start-Sleep -Milliseconds 500; K 'esc'; Start-Sleep -Milliseconds 900
GrabOled "d503_c_four2"
"--- 拾回钥匙 + 干粮 ---"
SendTxt "get keys"; K 'enter'; Start-Sleep -Milliseconds 1400
SendTxt "get food"; K 'enter'; Start-Sleep -Milliseconds 1600
GrabOled "d503_d_three"; GrabFb "d503_d_three_fb"
"完成"