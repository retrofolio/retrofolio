# 生成 D454 版外部交叉验证材料：两份源码合集 + 一份 D447→D454 变更补丁 + 源码 zip
$ErrorActionPreference = 'Stop'
Set-Location 'F:\esp32\typewriter-s3'
$out  = 'F:\esp32\typewriter-s3\docs'
$enc  = New-Object System.Text.UTF8Encoding($false)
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

$QUESTIONS = @(
 '本轮材料是 D447 之后连做 7 个版本（D448~D454）的结果，请只看"变了什么、有没有引入新缺陷"，不要重新给通用架构建议。',
 'D449 报告表（0x2A4B）NVS 缓存：key 用对端 MAC（m+12 位十六进制）、只存原始 120B 字节不存句柄。这个 key 在 RPA（可解析私有地址）场景下会不会命中错人？重烧/换固件后旧 blob 会不会被误用？',
 'D448 invalidateGattCache() 只在 unpair / forceFullDiscover / 换到另一把已保存键盘三处调用，其余断线重连一律复用。这个"只在确定换 peer 时清"的口径有没有漏（例如服务变更通知、订阅点写入连续失败）？',
 'D453 render_shift_x 改成按字节移位：位序是 MSB-first，dx 按 floor(dx/8) 拆整字节 + 余 0..7 位，跨字节进位取"前一字节"（低位方向）。请只从代码判断这个实现是否有边界错误（越界补白、dx 为负、dx 为 8 的整数倍），不需要给性能建议。',
 'D454 把 ime 词库降级原因拆成 no_mount / missing / corrupt 三态，判据是"卡是否挂载 + 两次 try_load 的返回码"。这个归因顺序有没有错判的组合（例如卡已挂载但目录不存在、主文件损坏但备文件缺失）？',
 'D451 词典全局锁：pdict_* 公开入口取递归互斥锁，render_dict 整帧持锁，/pdict 的 HTTP 处理段也在锁内但 httpd_resp_send 在锁外。请检查是否存在锁序反转或"持锁期间做文件 IO 导致主循环卡顿"的问题。',
 'D447 协作式局刷与 D448 的 wave>=8000ms 告警：波形在面板里跑时上层继续改 fb，参考 RAM 用 begin 时刻的 PSRAM 快照回写。请只针对"上层在波形期间触发全刷/深睡/U 盘交卡"这三条独占路径的互斥完备性给结论。',
 '若某条结论你没有源码行号支撑，请直接说"无证据、撤回"，不要用通用经验补足。'
)

function Emit-Bundle($title, $groups, $path) {
  $sb = New-Object System.Text.StringBuilder
  [void]$sb.AppendLine("# $title")
  [void]$sb.AppendLine("")
  [void]$sb.AppendLine("工程：Retrofolio 双屏墨水屏打字机（ESP32-S3，主屏 792x272 单 IC 墨水屏 5.79 寸 + 下屏 256x64 OLED，无触摸、无 RTOS 多任务渲染）")
  [void]$sb.AppendLine("固件版本：V2.2.454-D　构建：ESP-IDF v5.4.4　生成时间：" + (Get-Date -Format 'yyyy-MM-dd HH:mm'))
  [void]$sb.AppendLine("")
  [void]$sb.AppendLine("## 架构前提（请先读，避免按通用多任务/双 IC 方案套）")
  [void]$sb.AppendLine("1. 单 IC 792x272，不是双 IC；屏幕驱动只有 components/epd5in79，没有 display.c 之外的第二个驱动层。")
  [void]$sb.AppendLine("2. 渲染只在主循环里同步跑，不存在「渲染任务与主循环并发改 fb」；OLED 装饰任务只碰下屏。")
  [void]$sb.AppendLine("3. 唯一的多任务点是 HTTP 服务（httpd 任务）、BLE poll_task、天气/LLM/语音任务，共享态一律显式加锁。")
  [void]$sb.AppendLine("")
  [void]$sb.AppendLine("## 本轮希望交叉验证的点")
  $i = 0
  foreach ($q in $QUESTIONS) { $i++; [void]$sb.AppendLine("$i. $q") }
  [void]$sb.AppendLine("")
  [void]$sb.AppendLine("## 文件清单")
  foreach ($g in $groups) { foreach ($f in $g.Files) { [void]$sb.AppendLine("- " + $f.Rel) } }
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
  @{ Name = '（一）BLE 键盘主机：连接 / 发现 / 订阅 / 上报解析（含 D448 缓存失效、D449 报告表 NVS 缓存）'; Files = (Mk @(
      'components\blekbdhost\src\BleKbdHost.cpp',
      'components\blekbdhost\src\BleKbdHost.h',
      'components\blekbdhost\src\internal\BleKbdHid.cpp',
      'components\blekbdhost\src\internal\BleKbdHid.h',
      'main\ble_kb.cpp', 'main\ble_kb.h', 'main\hid_kb.c', 'main\hid_kb.h')) },
  @{ Name = '（二）墨水屏驱动：D447 协作式局刷（begin/busy/end）'; Files = (Mk @(
      'components\epd5in79\epd5in79.c',
      'components\epd5in79\include\epd5in79.h',
      'main\display.c', 'main\display.h')) },
  @{ Name = '（三）主循环与推屏决策'; Files = (Mk @('main\main.c')) },
  @{ Name = '（四）网络 / 存储 / 诊断支援（含 D451 词典锁、D454 诊断行）'; Files = (Mk @(
      'main\wifi_sta.c', 'main\wifi_sta.h',
      'main\wifi_ap.c',
      'main\sd_card.c', 'main\sd_card.h',
      'main\dict_sd.c', 'main\dict_sd.h',
      'main\app_dict.c', 'main\app_dict.h',
      'main\diag_log.c', 'main\diag_log.h',
      'main\settings_store.c', 'main\settings_store.h')) }
)
Emit-Bundle 'Retrofolio 固件源码合集 ① 连接与推屏（D454）' $g1 (Join-Path $out 'D454-源码合集-01-连接与推屏.md')

$g2 = @(
  @{ Name = '（一）界面状态机与渲染（含 D453 字节级平移、D452 对齐检查框）'; Files = (Mk @('main\ui.c', 'main\ui.h', 'main\render.c', 'main\render.h')) },
  @{ Name = '（二）编辑器与输入法'; Files = (Mk @(
      'main\editor.c', 'main\editor.h',
      'main\ime.c', 'main\ime.h',
      'main\dict_sd.c', 'main\dict_sd.h', 'main\dict.h')) },
  @{ Name = '（三）字库 provider 与下屏（含 D454 字库状态诊断）'; Files = (Mk @(
      'main\font_provider.c', 'main\font_provider.h',
      'main\oled_view.c', 'main\oled_view.h')) }
)
Emit-Bundle 'Retrofolio 固件源码合集 ② 界面与输入（D454）' $g2 (Join-Path $out 'D454-源码合集-02-界面与输入.md')

# ── 变更补丁：D447 备份 -> 当前（只收 D448~D454 动过的文件，fw_version.h 的 180KB 版本说明不收）──
$oldMain = 'F:\esp32\typewriter-s3\backup\src-20261222-d447'
$diffPairs = @(
  @{ a = "$oldMain\main.c";           b = 'main\main.c';           n = 'main/main.c' },
  @{ a = "$oldMain\render.c";         b = 'main\render.c';         n = 'main/render.c' },
  @{ a = "$oldMain\ui.c";             b = 'main\ui.c';             n = 'main/ui.c' },
  @{ a = "$oldMain\ui.h";             b = 'main\ui.h';             n = 'main/ui.h' },
  @{ a = "$oldMain\wifi_ap.c";        b = 'main\wifi_ap.c';        n = 'main/wifi_ap.c' },
  @{ a = "$oldMain\app_dict.c";       b = 'main\app_dict.c';       n = 'main/app_dict.c' },
  @{ a = "$oldMain\app_dict.h";       b = 'main\app_dict.h';       n = 'main/app_dict.h' },
  @{ a = "$oldMain\dict_sd.c";        b = 'main\dict_sd.c';        n = 'main/dict_sd.c' },
  @{ a = "$oldMain\dict_sd.h";        b = 'main\dict_sd.h';        n = 'main/dict_sd.h' },
  @{ a = "$oldMain\editor.c";         b = 'main\editor.c';         n = 'main/editor.c' },
  @{ a = "$oldMain\font_provider.c";  b = 'main\font_provider.c';  n = 'main/font_provider.c' },
  @{ a = "$oldMain\font_provider.h";  b = 'main\font_provider.h';  n = 'main/font_provider.h' },
  @{ a = "$oldMain\ble_kb.h";         b = 'main/ble_kb.h';         n = 'main/ble_kb.h' },
  @{ a = "$oldMain\blekbdhost\BleKbdHost.cpp"; b = 'components\blekbdhost\src\BleKbdHost.cpp'; n = 'components/blekbdhost/src/BleKbdHost.cpp' }
)
$sb = New-Object System.Text.StringBuilder
[void]$sb.AppendLine("# Retrofolio D447 → D454 变更补丁（供交叉验证）")
[void]$sb.AppendLine("")
[void]$sb.AppendLine("生成时间：" + (Get-Date -Format 'yyyy-MM-dd HH:mm') + "　基线：backup\src-20261222-d447（V2.2.447-D）　目标：V2.2.454-D")
[void]$sb.AppendLine("")
[void]$sb.AppendLine("说明：本文件只含这 7 个版本真正改动过的文件，统一 diff（-U5）。")
[void]$sb.AppendLine("main/fw_version.h（版本说明，180KB）未收；epd5in79.c / epd5in79.h 因从 main/ 迁到 components/epd5in79/ 也被排除，驱动内容 D447 后未再改动。")
[void]$sb.AppendLine("")
[void]$sb.AppendLine("## 版本一句话索引")
[void]$sb.AppendLine("- D448　BLE GATT 缓存失效（换 peer 才清）+ 收敛 coex 偏好 + 局刷 wave>=8s 告警")
[void]$sb.AppendLine("- D449　报告表 0x2A4B 按对端 MAC 存 NVS，重连不再重读（重连 2651ms → 1151ms）")
[void]$sb.AppendLine("- D450　APP_MASK_ALL 统一、ime_en_plain 不再白压 83KB 快照、editor_clear 保留剪贴板、ui_init 去重")
[void]$sb.AppendLine("- D451　词典全局态跨任务互斥（/pdict HTTP vs 主循环）")
[void]$sb.AppendLine("- D452　排版偏移页加对齐检查框（细框=面板边缘，粗框=内容落点）")
[void]$sb.AppendLine("- D453　render_shift_x 逐像素 → 按字节移位（等价，~2ms → ~0.2ms）")
[void]$sb.AppendLine("- D454　SD 故障提示按原因拆分 + /diag 补 ime / font 两行")
[void]$sb.AppendLine("")
foreach ($p in $diffPairs) {
  $body = & git -c core.safecrlf=false diff --no-index --unified=5 -- $p.a $p.b 2>$null
  [void]$sb.AppendLine("---")
  [void]$sb.AppendLine("")
  [void]$sb.AppendLine("## " + $p.n)
  [void]$sb.AppendLine('```diff')
  foreach ($line in $body) { [void]$sb.AppendLine(($line -replace '\\+', '/')) }
  [void]$sb.AppendLine('```')
  [void]$sb.AppendLine("")
}
$diffPath = Join-Path $out 'D454-变更补丁-D447toD454.md'
[IO.File]::WriteAllText($diffPath, $sb.ToString(), $enc)
"写出 " + (Split-Path $diffPath -Leaf) + "  " + [math]::Round((Get-Item $diffPath).Length / 1KB, 0) + " KB"

# ── 完整源码 zip ──
$zip = Join-Path $out 'typewriter-s3-D454-src.zip'
if (Test-Path $zip) { Remove-Item $zip -Force }
$staging = Join-Path $env:TEMP ('tw454_' + [guid]::NewGuid().ToString('N').Substring(0, 8))
New-Item -ItemType Directory -Path $staging | Out-Null
Copy-Item -Recurse main, components -Destination $staging
New-Item -ItemType Directory -Path (Join-Path $staging 'docs') -Force | Out-Null
New-Item -ItemType Directory -Path (Join-Path $staging 'tools') -Force | Out-Null
Copy-Item (Join-Path $out 'D454-*.md') -Destination (Join-Path $staging 'docs')
Get-ChildItem (Join-Path $root 'tools') -File | Where-Object { $_.Extension -in '.ps1','.py','.bat','.txt' } | Copy-Item -Destination (Join-Path $staging 'tools')
Copy-Item CMakeLists.txt, sdkconfig.defaults, build_d387.bat -Destination $staging -ErrorAction SilentlyContinue
Compress-Archive -Path (Join-Path $staging '*') -DestinationPath $zip -CompressionLevel Optimal
Remove-Item -Recurse -Force $staging
"写出 " + (Split-Path $zip -Leaf) + "  " + [math]::Round((Get-Item $zip).Length / 1KB, 0) + " KB"