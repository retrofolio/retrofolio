# 连设备热点 -> 推送词库/字库 -> 切回原 WiFi
# 设计为脱离 Agent 会话独立运行：中途电脑无外网也不影响，用 try/finally 保证切回。
$ErrorActionPreference = 'Continue'
$log = 'F:\esp32\typewriter-s3\tools\push-sd-result.log'
$py  = 'D:\Espressif\python_env\idf5.4_py3.11_env\Scripts\python.exe'
$push = 'F:\esp32\typewriter-s3\tools\push_sd_all.py'
$wifiHome = 'ZTE-dKudA7'   # 注意：不要用 $home，PowerShell 自动变量 $HOME 会覆盖它

"=== start $(Get-Date -Format 'HH:mm:ss') ===" | Out-File $log -Encoding utf8

try {
    netsh wlan connect name="retrofolio" ssid="retrofolio" | Out-Null
    $ok = $false
    for ($i = 0; $i -lt 20; $i++) {
        Start-Sleep -Seconds 1
        $ssid = (netsh wlan show interfaces | Select-String '^\s*SSID\s*:' | Select-Object -First 1)
        if ($ssid -and $ssid.ToString() -match 'retrofolio') { $ok = $true; break }
    }
    "assoc: $ok ($i s)" | Out-File $log -Append -Encoding utf8

    if ($ok) {
        Start-Sleep -Seconds 2
        $ping = Test-Connection -ComputerName 192.168.4.1 -Count 2 -Quiet
        "ping 192.168.4.1: $ping" | Out-File $log -Append -Encoding utf8
        if ($ping) {
            & $py $push 192.168.4.1 2>&1 | Out-File $log -Append -Encoding utf8
        } else {
            "AP 不通，跳过推送" | Out-File $log -Append -Encoding utf8
        }
    }
}
catch {
    "EXC: $_" | Out-File $log -Append -Encoding utf8
}
finally {
    netsh wlan connect name="$wifiHome" | Out-Null
    "=== done $(Get-Date -Format 'HH:mm:ss'), reconnect $wifiHome ===" | Out-File $log -Append -Encoding utf8
}
