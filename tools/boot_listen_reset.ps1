param([int]$Sec = 25)
$out = "F:\esp32\typewriter-s3\tools\boot-153.log"
$sp = New-Object System.IO.Ports.SerialPort "COM28",115200,None,8,1
try { $sp.Open() } catch { Write-Output "OPEN FAIL: $_"; exit 1 }
# 先占住串口，再用 RTS 脉冲复位 EN（esptool hard reset 同一路径），捕获完整启动头
$sp.RtsEnable = $true
Start-Sleep -Milliseconds 120
$sp.RtsEnable = $false
Start-Sleep -Milliseconds 120
$sw = [Diagnostics.Stopwatch]::StartNew()
$buf = ""
while ($sw.Elapsed.TotalSeconds -lt $Sec) {
    if ($sp.BytesToRead -gt 0) { $buf += $sp.ReadExisting() }
    Start-Sleep -Milliseconds 150
}
$sp.Close()
Set-Content -LiteralPath $out -Value $buf -Encoding utf8
Write-Output "captured $($buf.Length) bytes -> $out"
