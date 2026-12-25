param([string]$Port='COM32',[int]$Seconds=240,[string]$Out='F:\esp32\typewriter-s3\tools\fonts_out\serial_capture.txt')
$p = New-Object System.IO.Ports.SerialPort($Port,115200,'None',8,'One')
$p.ReadTimeout = 500
try { $p.Open() } catch { "open fail: $($_.Exception.Message)"; exit 1 }
$fs = [IO.File]::Open($Out,[IO.FileMode]::Append,[IO.FileAccess]::Write)
$w = New-Object IO.StreamWriter($fs)
$w.WriteLine("=== capture start $(Get-Date -Format o) ===")
$w.Flush()
$sw=[Diagnostics.Stopwatch]::StartNew()
while ($sw.ElapsedMilliseconds -lt ($Seconds*1000)) {
  try { $s=$p.ReadExisting(); if ($s) { $w.Write($s); $w.Flush() } } catch {}
  Start-Sleep -Milliseconds 50
}
$w.WriteLine("=== capture end $(Get-Date -Format o) ===")
$w.Flush(); $w.Close(); $p.Close()