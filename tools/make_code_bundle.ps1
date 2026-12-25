# 生成给外部模型（Gemini 等）交叉验证用的源码合集
$ErrorActionPreference = 'Stop'
Set-Location 'F:\esp32\typewriter-s3'
$out = 'F:\esp32\typewriter-s3\docs'
$enc = New-Object System.Text.UTF8Encoding($false)
$root = (Get-Location).Path

function Mk($list) {
  $list | ForEach-Object {
    $p = (Resolve-Path $_).Path
    [pscustomobject]@{
      Full = $p
      Rel  = ($p -replace [regex]::Escape($root + '\'), '')
      Len  = (Get-Item $p).Length
    }
  }
}

function Emit-Bundle($title, $groups, $path) {
  $sb = New-Object System.Text.StringBuilder
  [void]$sb.AppendLine("# $title")
  [void]$sb.AppendLine("")
  [void]$sb.AppendLine("工程：Retrofolio 双屏墨水屏打字机（ESP32-S3，主屏 792x272 墨水屏 5.79 寸 + 下屏 256x64 OLED）")
  [void]$sb.AppendLine("固件版本：V2.2.447-D　构建：ESP-IDF v5.4.4　生成时间：" + (Get-Date -Format 'yyyy-MM-dd HH:mm'))
  [void]$sb.AppendLine("")
  [void]$sb.AppendLine("## 本次希望交叉验证的点")
  [void]$sb.AppendLine("1. D447 协作式局刷（epd_partial_win_begin / busy / end）有无状态机漏洞：波形在跑时上层继续改 fb、上层再次触发推屏、以及全刷/快刷/深睡/洗屏/U 盘交卡等独占路径的互斥是否完备。")
  [void]$sb.AppendLine("2. 参考 RAM 基线回写用的是 begin 时刻的 PSRAM 快照而非当前 fb，这个取舍在 0xFF OTP 波形下是否正确，会不会累积残影或差分错位。")
  [void]$sb.AppendLine("3. D442~D446 的 BLE 回连优化（connect timeout/retries、一次全量发现复用、订阅点与报告表缓存）有无遗漏的重入或缓存失效路径。")
  [void]$sb.AppendLine("4. WiFi 按需策略（进页面抬 STA、3 分钟空闲断开、PS_NONE 窗口）与 BLE 建链的射频共存取舍是否合理。")
  [void]$sb.AppendLine("")
  [void]$sb.AppendLine("## 文件清单")
  foreach ($g in $groups) {
    foreach ($f in $g.Files) { [void]$sb.AppendLine("- " + $f.Rel) }
  }
  [void]$sb.AppendLine("")
  foreach ($g in $groups) {
    [void]$sb.AppendLine("---")
    [void]$sb.AppendLine("")
    [void]$sb.AppendLine("# " + $g.Name)
    [void]$sb.AppendLine("")
    foreach ($f in $g.Files) {
      $txt = [IO.File]::ReadAllText($f.Full, [Text.Encoding]::UTF8)
      $ext = [IO.Path]::GetExtension($f.Full)
      $lang = ''
      if ($ext -eq '.cpp') { $lang = 'cpp' } elseif ($ext -eq '.c' -or $ext -eq '.h') { $lang = 'c' }
      [void]$sb.AppendLine("## " + $f.Rel + "  (" + [math]::Round($f.Len / 1KB, 1) + " KB)")
      [void]$sb.AppendLine('```' + $lang)
      [void]$sb.AppendLine($txt.TrimEnd())
      [void]$sb.AppendLine('```')
      [void]$sb.AppendLine("")
    }
  }
  [IO.File]::WriteAllText($path, $sb.ToString(), $enc)
  "写出 " + (Split-Path $path -Leaf) + "  " + [math]::Round((Get-Item $path).Length / 1KB, 0) + " KB"
}

$g1 = @(
  @{ Name = '（一）BLE 键盘主机：NimBLE 连接 / 发现 / 订阅 / 上报解析'; Files = (Mk @(
      'components\blekbdhost\src\BleKbdHost.cpp',
      'components\blekbdhost\src\BleKbdHost.h',
      'components\blekbdhost\src\internal\BleKbdHid.cpp',
      'components\blekbdhost\src\internal\BleKbdHid.h',
      'components\blekbdhost\src\internal\BleKbdLabels.h',
      'main\ble_kb.cpp', 'main\ble_kb.h', 'main\hid_kb.c', 'main\hid_kb.h')) },
  @{ Name = '（二）墨水屏驱动：含 D447 协作式局刷'; Files = (Mk @(
      'components\epd5in79\epd5in79.c',
      'components\epd5in79\include\epd5in79.h',
      'components\epd5in79\epd_waveform.c',
      'components\epd5in79\include\epd_waveform.h',
      'main\display.c', 'main\display.h')) },
  @{ Name = '（三）主循环与推屏决策'; Files = (Mk @('main\main.c')) },
  @{ Name = '（四）网络 / 电源 / 存储 / 诊断等支撑'; Files = (Mk @(
      'main\wifi_sta.c', 'main\wifi_sta.h',
      'main\settings_store.c', 'main\settings_store.h',
      'main\feedback.c', 'main\feedback.h',
      'main\diag_log.c', 'main\diag_log.h',
      'main\board_config.h',
      'main\usb_msc.c', 'main\usb_msc.h')) }
)
Emit-Bundle 'Retrofolio 固件源码合集 ① 连接与推屏（D447）' $g1 (Join-Path $out 'D447-源码合集-01-连接与推屏.md')

$g2 = @(
  @{ Name = '（一）界面状态机与渲染'; Files = (Mk @('main\ui.c', 'main\ui.h', 'main\render.c', 'main\render.h')) },
  @{ Name = '（二）编辑器与输入法'; Files = (Mk @(
      'main\editor.c', 'main\editor.h',
      'main\ime.c', 'main\ime.h',
      'main\ime_history.c', 'main\ime_history.h',
      'main\ime_adopt.c', 'main\ime_adopt.h',
      'main\dict_sd.c', 'main\dict_sd.h', 'main\dict.h')) },
  @{ Name = '（三）下屏 OLED 与应用模块'; Files = (Mk @(
      'main\oled_view.c', 'main\oled_view.h',
      'main\oled_fx.c', 'main\oled_fx.h',
      'main\oled_game.c', 'main\oled_game.h',
      'main\app_tarot.c', 'main\app_tarot.h',
      'main\weather.c', 'main\weather.h',
      'main\app_book.c', 'main\app_book.h',
      'main\app_todo.c', 'main\app_todo.h',
      'main\qr_view.c', 'main\qr_view.h')) }
)
Emit-Bundle 'Retrofolio 固件源码合集 ② 界面与输入（D447）' $g2 (Join-Path $out 'D447-源码合集-02-界面与输入.md')

# 完整源码 zip（不含 build / managed_components / backup）
$zip = Join-Path $out 'typewriter-s3-D447-src.zip'
if (Test-Path $zip) { Remove-Item $zip -Force }
$staging = Join-Path $env:TEMP ('tw447_' + [guid]::NewGuid().ToString('N').Substring(0, 8))
New-Item -ItemType Directory -Path $staging | Out-Null
Copy-Item -Recurse main, components -Destination $staging
New-Item -ItemType Directory -Path (Join-Path $staging 'docs') -Force | Out-Null
New-Item -ItemType Directory -Path (Join-Path $staging 'tools') -Force | Out-Null
Copy-Item (Join-Path $out 'D447-源码合集-*.md') -Destination (Join-Path $staging 'docs')
Copy-Item (Join-Path $root 'docs\*.md') -Destination (Join-Path $staging 'docs') -ErrorAction SilentlyContinue
Get-ChildItem (Join-Path $root 'tools') -File | Where-Object { $_.Extension -in '.ps1','.py','.bat','.txt' } | Copy-Item -Destination (Join-Path $staging 'tools')
Copy-Item CMakeLists.txt, sdkconfig.defaults, build_d387.bat, flash_d439.bat -Destination $staging -ErrorAction SilentlyContinue
Compress-Archive -Path (Join-Path $staging '*') -DestinationPath $zip -CompressionLevel Optimal
Remove-Item -Recurse -Force $staging
"写出 " + (Split-Path $zip -Leaf) + "  " + [math]::Round((Get-Item $zip).Length / 1KB, 0) + " KB"