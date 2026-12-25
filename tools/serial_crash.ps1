param(
    [string]$ComPort = "COM28",
    [int]$Baud = 115200,
    [string]$OutFile = "F:\esp32\typewriter-s3\tools\fonts_out\serial_crash.txt",
    [string]$TriggerUrl = "http://<device-ip>/key?k=space",
    [int]$Seconds = 8
)

$sp = New-Object System.IO.Ports.SerialPort $ComPort, $Baud, 'None', 8, 'One'
$sp.ReadTimeout = 300
$sp.DtrEnable = $false
$sp.RtsEnable = $false
try { $sp.Open() } catch { "OPEN_FAIL: $($_.Exception.Message)"; exit 1 }
"PORT OPEN $ComPort @ $Baud"
$sb = New-Object System.Text.StringBuilder
$sw = [Diagnostics.Stopwatch]::StartNew()
$triggered = $false
while ($sw.Elapsed.TotalSeconds -lt $Seconds) {
    if (-not $triggered -and $sw.Elapsed.TotalSeconds -gt 1.5) {
        try {
            Invoke-WebRequest -Uri $TriggerUrl -TimeoutSec 5 -UseBasicParsing | Out-Null
            "TRIGGER SENT: $TriggerUrl"
        } catch { "TRIGGER_ERR: $($_.Exception.Message)" }
        $triggered = $true
    }
    try {
        $chunk = $sp.ReadExisting()
        if ($chunk) { [void]$sb.Append($chunk) }
    } catch { }
    Start-Sleep -Milliseconds 60
}
$sp.Close()
$text = $sb.ToString()
$text | Set-Content -Path $OutFile -Encoding utf8
"CAPTURED BYTES: $($text.Length) -> $OutFile"
"===== TAIL ====="
$lines = $text -split "`n"
$lines | Select-Object -Last 60