$d = curl.exe -s -m 8 http://<device-ip>/diag
$lines = $d -split "`n"
"== 版本 =="
$lines | Where-Object { $_ -match 'version:|built:' } | ForEach-Object { $_.Trim() }
"== 连接时间线 =="
$lines | Where-Object { $_ -match 'link->|Ready|Timing|GATT cache|connect ->|connected|subs|chars|map ' } | ForEach-Object { $_.Trim() }
"== 最近 20 行 =="
$tail = $lines | Where-Object { $_.Trim() -ne '' } | Select-Object -Last 20
$tail | ForEach-Object { $_.Trim() }