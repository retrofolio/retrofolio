$d = curl.exe -s -m 8 http://<device-ip>/diag
$lines = $d -split "`n"
$idx = -1
for ($k = 0; $k -lt $lines.Count; $k++) {
    if ($lines[$k] -match 'Runtime log') { $idx = $k; break }
}
if ($idx -lt 0) { "no runtime log section"; exit }
$end = [Math]::Min($idx + 80, $lines.Count - 1)
$lines[$idx..$end]