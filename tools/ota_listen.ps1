param([int]$Sec = 120)
$out = "F:\esp32\typewriter-s3\tools\boot-ota-verify.log"
$sp = New-Object System.IO.Ports.SerialPort "COM28",115200,None,8,1
try { $sp.Open() } catch { Write-Output "OPEN FAIL: $_"; exit 1 }
$sw = [Diagnostics.Stopwatch]::StartNew()
$buf = ""
while ($sw.Elapsed.TotalSeconds -lt $Sec) {
    if ($sp.BytesToRead -gt 0) { $buf += $sp.ReadExisting() }
    Start-Sleep -Milliseconds 200
}
$sp.Close()
Set-Content -LiteralPath $out -Value $buf -Encoding utf8
Write-Output "captured $($buf.Length) bytes -> $out"
