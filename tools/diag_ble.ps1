$d = curl.exe -s -m 8 http://<device-ip>/diag
$lines = $d -split "`n"
"== 匹配行 =="
$lines | Where-Object { $_ -match 'ble|BLE|bkhost|GATT|saved|started|connect|wake|scan' } | ForEach-Object { $_.Trim() }
"== 头部 =="
$lines | Select-Object -First 14 | ForEach-Object { $_.Trim() }