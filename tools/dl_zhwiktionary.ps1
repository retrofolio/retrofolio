# zhwiktionary pages-articles dump：1MB 分片 + 8 并发 + 本地代理 7897，可续传
param(
    [int]$Workers = 8,
    [string]$Proxy = "http://127.0.0.1:7897"
)
$url  = "https://dumps.wikimedia.org/zhwiktionary/latest/zhwiktionary-latest-pages-articles.xml.bz2"
$out  = "F:\esp32\typewriter-s3\tools\dict_data\zhwiktionary-latest-pages-articles.xml.bz2"
$dir  = "F:\esp32\typewriter-s3\tools\dict_data\zhw_parts"
$size = 298561244
$cs   = 1048576
$n    = [math]::Ceiling($size / $cs)
$log  = "F:\esp32\typewriter-s3\tools\dict_data\zhw_dl.log"

New-Item -ItemType Directory -Force -Path $dir | Out-Null

$jobs = 1..$Workers | ForEach-Object {
    $k = $_
    Start-Job -ScriptBlock {
        param($k, $Workers, $url, $size, $cs, $n, $dir, $Proxy, $log)
        for ($i = $k - 1; $i -lt $n; $i += $Workers) {
            $s = [int64]$i * $cs
            $e = [math]::Min($s + $cs - 1, $size - 1)
            $want = $e - $s + 1
            $p = Join-Path $dir ("part_{0:d4}.bin" -f $i)
            if ((Test-Path $p) -and ((Get-Item $p).Length -ge $want)) { continue }
            for ($try = 1; $try -le 30; $try++) {
                $have = 0
                if (Test-Path $p) { $have = (Get-Item $p).Length }
                if ($have -ge $want) { break }
                $from = $s + $have
                $tmp = "$p.tmp"
                Remove-Item $tmp -Force -ErrorAction SilentlyContinue
                & curl.exe -s -L -x $Proxy --max-time 600 -r "$from-$e" $url -o $tmp 2>$null
                if ((Test-Path $tmp) -and ((Get-Item $tmp).Length -gt 0)) {
                    $fs = [System.IO.File]::Open($p, [System.IO.FileMode]::Append, [System.IO.FileAccess]::Write)
                    $add = [System.IO.File]::ReadAllBytes($tmp)
                    $fs.Write($add, 0, $add.Length)
                    $fs.Close()
                    Remove-Item $tmp -Force
                }
                Start-Sleep -Milliseconds 300
            }
        }
    } -ArgumentList $k, $Workers, $url, $size, $cs, $n, $dir, $Proxy, $log
}

while ($true) {
    $running = ($jobs | Where-Object { $_.State -eq 'Running' }).Count
    $sum = 0
    Get-ChildItem $dir -Filter part_*.bin -ErrorAction SilentlyContinue | ForEach-Object { $sum += $_.Length }
    Get-ChildItem $dir -Filter *.tmp -ErrorAction SilentlyContinue | ForEach-Object { $sum += $_.Length }
    $done = Get-ChildItem $dir -Filter part_*.bin -ErrorAction SilentlyContinue
    $full = ($done | Where-Object { $_.Length -ge $cs }).Count
    "$(Get-Date -Format s) workers=$running bytes=$sum chunks=$full/$n" | Out-File $log -Append
    if ($running -eq 0) { break }
    Start-Sleep -Seconds 20
}

"$(Get-Date -Format s) merging" | Out-File $log -Append
$fo = [System.IO.File]::Create($out)
for ($i = 0; $i -lt $n; $i++) {
    $p = Join-Path $dir ("part_{0:d4}.bin" -f $i)
    if (Test-Path $p) {
        $bytes = [System.IO.File]::ReadAllBytes($p)
        $fo.Write($bytes, 0, $bytes.Length)
    } else {
        "$(Get-Date -Format s) MISSING part $i" | Out-File $log -Append
    }
}
$fo.Close()
$final = (Get-Item $out).Length
"$(Get-Date -Format s) DONE size=$final expected=$size" | Out-File $log -Append
if ($final -eq $size) { Remove-Item $dir -Recurse -Force }