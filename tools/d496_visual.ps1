param([string]$Host_ = "<device-ip>", [string]$Out = "F:\esp32\typewriter-s3\tools\fonts_out")
function K($k) { try { Invoke-WebRequest -Uri "http://$Host_/key?k=$k" -TimeoutSec 6 -UseBasicParsing | Out-Null } catch { "K_ERR $k" } }
function GrabOled($name) {
    & "D:\Espressif\python_env\idf5.4_py3.11_env\Scripts\python.exe" "$env:TEMP\grab_oled.py" "$name.png" 4 | Out-Null
}
function FbHash() {
    try {
        $r = Invoke-WebRequest -Uri "http://$Host_/fb" -TimeoutSec 20 -UseBasicParsing
        $ms = New-Object System.IO.MemoryStream
        $r.Content.CopyTo($ms)
        $bytes = $ms.ToArray()
        $sha = [System.Security.Cryptography.SHA1]::Create().ComputeHash($bytes)
        "{0} len={1}" -f ([BitConverter]::ToString($sha) -replace '-',''), $bytes.Length
    } catch { "FB_ERR $($_.Exception.Message)" }
}
"fb_before: " + (FbHash)
# 从首页时钟态进跑酷
K 'space'
Start-Sleep -Milliseconds 700
GrabOled "d496_play_a"
Start-Sleep -Milliseconds 600
GrabOled "d496_play_b"
Start-Sleep -Seconds 3
GrabOled "d496_over"
Start-Sleep -Milliseconds 300
try { (Invoke-WebRequest -Uri "http://$Host_/dino" -TimeoutSec 6 -UseBasicParsing).Content.Trim() } catch {}
K 'esc'
Start-Sleep -Milliseconds 900
GrabOled "d496_back_clock"
"fb_after: " + (FbHash)
try { (Invoke-WebRequest -Uri "http://$Host_/dino" -TimeoutSec 6 -UseBasicParsing).Content.Trim() } catch {}