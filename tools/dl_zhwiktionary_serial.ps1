# zhwiktionary dump 单连接续传下载（带 UA，低频重试，避免 429）
$url = "https://dumps.wikimedia.org/zhwiktionary/latest/zhwiktionary-latest-pages-articles.xml.bz2"
$out = "F:\esp32\typewriter-s3\tools\dict_data\zhwiktionary-latest-pages-articles.xml.bz2"
$log = "F:\esp32\typewriter-s3\tools\dict_data\zhw_dl.log"
$size = 298561244
$ua = "RetrofolioDictBuilder/1.0 (personal offline dictionary build)"

for ($i = 1; $i -le 2000; $i++) {
    $have = 0
    if (Test-Path $out) { $have = (Get-Item $out).Length }
    if ($have -ge $size) { break }
    "$(Get-Date -Format s) try=$i have=$([math]::Round($have/1MB,2))MB" | Out-File $log -Append
    & curl.exe -s -L -C - -A $ua --max-time 1200 --speed-time 90 --speed-limit 800 -o $out $url 2>$null
    Start-Sleep -Seconds 20
}
$final = (Get-Item $out).Length
"$(Get-Date -Format s) DONE size=$final expected=$size" | Out-File $log -Append