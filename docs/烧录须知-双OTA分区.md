# 烧录须知：双 OTA 分区布局（务必先读）

这是一份"踩过坑写下来"的速查卡。2026-12-15 烧 155 版时连错两次，代价是板子 NVS 与
SPIFFS 被清空，记在这里避免重犯。

> **D538（2026-12-23）分区已扩容并前移**，下表是新布局。旧布局见文末"六、旧布局与回退"。

## 一、双屏工程的分区布局（与单屏完全不同）

`F:\esp32\typewriter-s3\partitions.csv`：

| 分区 | 偏移 | 大小 | 说明 |
|---|---|---|---|
| bootloader | 0x0 | — | 第二级引导 |
| partition table | 0x8000 | 0x1000 | 分区表本身 |
| nvs | 0x9000 | 0x6000 | WiFi 凭据、输入法学习表、字体/字号偏好、王座存档 blob |
| phy_init | 0xf000 | 0x1000 | RF 校准 |
| *(空)* | 0x10000 | 0x10000 | 64 KB 安全带，未分配 |
| **ota_0** | **0x20000** | **0x3F0000** | 应用槽 A（3.94 MB） |
| **ota_1** | **0x410000** | **0x3F0000** | 应用槽 B（3.94 MB） |
| ota_data | 0x800000 | 0x2000 | 记录当前从哪个槽启动 |
| storage | 0x802000 | 0x7FE000 | SPIFFS：文稿正文/标题/日期元数据（8 MB） |

**没有 factory 分区。** 应用一定在 0x20000 或 0x410000，绝不可能是 0x10000。

对比：单屏工程 `typewriter-s3-single` 是单分区，`idf.py flash` 打印的应用偏移确实是 `0x10000`。
**这两份 build 输出不能互相套用** —— 第一次就是照着单屏的提示把 2.7 MB 写到 0x10000，
越界覆盖 ota_0 前 1.7 MB（当时 otadata 指向 ota_1，所以板子没死，纯属侥幸）。

扩容账：0x60 0000（6 MB 双槽）→ 0x7E 0000（7.88 MB 双槽），多出来的 896 KB 来自
bootloader 之后一直空着的 0x10000..0x100000 段；ota_data 与 storage 起点一个字节没动，
所以 SPIFFS 里的文稿不受影响，**扩容不需要重烧数据分区**。

## 二、正确的烧录方式

### 方式 A（推荐）：走 IDF，整套写

```
cd F:\esp32\typewriter-s3
idf.py -p COM28 flash
```
只写 bootloader / 分区表 / 当前构建的 app，不碰 nvs 与 storage。

### 方式 B：只换 app（用归档 bin）

先确认 otadata 指向哪个槽，或直接清 otadata 让 bootloader 回落到 ota_0：

```
# 写 ota_0
esptool --chip esp32s3 -p COM28 -b 460800 write_flash --flash_mode dio --flash_size 16MB --flash_freq 80m ^
    0x20000 backup\typewriter-s3_V2.2.538-D_part4mb.bin
# 清 otadata（0x800000，一个扇区），让引导回 ota_0
esptool --chip esp32s3 -p COM28 -b 460800 erase_region 0x800000 0x2000
```

### 方式 C：改分区表后必须整片重烧（D538 之后的做法）

分区表本身变了，OTA 救不回来，只能串口写四项：

```
0x0        build\bootloader\bootloader.bin
0x8000     build\partition_table\partition-table.bin
0x20000    build\typewriter-s3.bin
0x800000   build\ota_data_initial.bin
```

烧完先看一眼 `/diag` 版本，再翻一遍文库确认文稿还在，最后推一次 OTA 确认新 ota_1 通道可用。

### 绝对不要做

- ❌ `write_flash 0x10000 <app.bin>` —— 双屏没有 factory 槽，这是单屏的偏移。
- ❌ `--erase-all` —— 会把 bootloader、分区表、**nvs（WiFi 凭据 + 学习表 + 字体偏好）**、
  **storage（SPIFFS 里的文稿索引）** 一并擦掉。擦完只剩一片空白，串口一个字节都不打，
  因为连 bootloader 都没了。

## 三、空片恢复流程（已被验证可用）

```powershell
esptool --chip esp32s3 -p COM28 -b 460800 write_flash --flash_mode dio --flash_freq 80m --flash_size 16MB `
  0x0      build\bootloader\bootloader.bin `
  0x8000   build\partition_table\partition-table.bin `
  0x20000  backup\typewriter-s3_V2.2.<ver>-D_<tag>.bin
```

三件套写完，板子即恢复启动（2026-12-15 实测：EPD 792x272 init ok、OLED 256x64 init ok、
SD 挂载、dict_sd cn=8500 en=8658 加载正常；2026-12-23 D538 换表后又验了一遍）。

## 四、擦除后的损失清单（下次先备份再动手）

`--erase-all` 之后实测丢失：

- NVS：WiFi STA 凭据（日志 `wifi_sta: STA init, configured=0`）、输入法学习表（原有 40 条）、
  字体族/字号偏好、模糊音开关。
- storage：SPIFFS 重新格式化，文稿索引归零（`doc_store: loaded 1 doc index(es)` → 擦后为 0/1 视 SD 回填）。
- **SD 卡不受影响**：`/DOCS`、`/IME`、`/FONTS` 三个目录都还在，词库 bundle 274,416 B 校验通过。

## 五、怎么确认烧进去的是哪一版

**启动日志里没有版本串**（`FW_VERSION_STR` 只在关于页显示），`app_init: Compile time` 还可能是
旧值 —— ESP-IDF 的 app_desc 只有该编译单元重编时才刷新，增量构建时读到的是第一次编译的时间。

可靠办法（二选一）：

```powershell
# 1) 直接读 bin 里的版本串
$b=[System.IO.File]::ReadAllBytes('backup\xxx.bin')
([regex]::Matches([System.Text.Encoding]::ASCII.GetString($b),'V2\.2\.\d+-[DS]') | %{$_.Value} | Select-Object -Unique)

# 2) 设备上：关于页看 FW_VERSION_STR，或 curl http://<ip>/diag 看 version 行
```

2026-12-15 实例：155 版 bin 的 app_desc 仍显示 `Dec  1 2026 10:52:27`，但 bin 内字符串确是
`V2.2.155-D`，板子跑的就是 155。

## 六、旧布局与回退

D538 之前的表（`backup\part-20261223-pre388\partitions.csv.bak`）：

| 分区 | 偏移 | 大小 |
|---|---|---|
| ota_0 | 0x100000 | 0x380000 |
| ota_1 | 0x480000 | 0x380000 |
| ota_data | 0x800000 | 0x2000 |
| storage | 0x802000 | 0x7FE000 |

要退回旧布局（例如用 452 老固件救砖），必须**先退回旧分区表**。否则老 bin 写到 0x100000
会落在**新表 ota_0 的中段**（相对 ota_0 起点 0x20000 的 0xE0000 处），把当前 ota_0 镜像
写成半截垃圾，而引导仍会按 otadata 去 ota_0 找镜像，于是启动失败。
（勘误：本节早先写成"落在 ota_1 前半截"，是错的 —— 0x100000 在新表的 ota_0 内部。）

步骤：

```
0x0      backup\part-20261223-pre388\bootloader_old.bin
0x8000   backup\part-20261223-pre388\partition-table_old.bin
0x100000 backup\n2-pre538\app_ota0_v452.bin          # 2 号机 452 原固件
0x800000 backup\part-20261223-pre388\ota_data_initial_old.bin
```

storage 不用动（起点没变）。若担心，可先 `0x802000 backup\storage_20261223_pre538.bin` 覆盖回来。

## 七、串口读 flash 的坑

`read_flash` 用 921600 或 460800 读长数据会中途报
`A fatal error occurred: Corrupt data, expected 0x1000 bytes but received 0xff0 bytes` 并中断
（2 号机 460800 读到 2.92 MB 就断）。稳妥做法：降到 **230400** 并分段读，每段 0xE0000，
逐段检查文件长度、失败重试。写 flash 用 460800 没问题（hash 校验会挡住坏写）。