# Retrofolio

一台双屏墨水屏打字机。ESP32-S3 驱动 792×272 主屏与 256×64 OLED 副屏，
自带中文拼音输入法与 95000 条词库，能离线写作、存稿、查词典、玩几个小游戏。

项目定位是**可改造的自制硬件**：固件开源，外壳与转接板可自行打印与打样，
买成品的人买的是外壳与组装服务，而不是软件。

- 固件许可：**GNU GPL v3.0**（见 `LICENSE`）
- 第三方署名：见 `NOTICE.md`
- 当前版本：`V2.2.590-D`

---

## 特性

**写作**

- 792×272 墨水屏，1bit，正文 16/24px 多档字库，支持 SD 卡扩展字库
- 中文全拼输入法：95000 条词库、首音节模糊匹配、head 词续选、
  数字键 1–9 选词、空格选首候选、候选翻页
- 长按退格连删、Ctrl+Backspace 删词、PgUp/PgDn 整页回看
- 多稿管理、自动存盘、周期落盘、书签与目录

**系统**

- BLE 蓝牙键盘直连（也可接 USB 键盘）
- SD 卡存放文稿、字库、词库、EPUB
- 本地 WiFi 热点：固件 OTA、文稿导出、词库/字库推送、扫码配网
- 锁屏壁纸、屏保全屏动效、电池电量与待机管理

**附加**

- 离线词典、EPUB 阅读器
- 4 个小游戏（快艇骰子、扫雷、墨铁王朝、巨洞探险）
- 塔罗、待办、天气关怀

---

## 硬件

| 部件 | 规格 |
|---|---|
| 主控 | ESP32-S3，16 MB Flash，8 MB PSRAM |
| 主屏 | 5.79 寸 792×272 墨水屏（`epd5in79` 组件驱动） |
| 副屏 | 256×64 单色 OLED（I2C） |
| 存储 | microSD（FAT32），存放文稿 / 词库 / 字库 / 书籍 |
| 输入 | BLE 键盘（默认 63 键，可换其他 HID 键盘） |
| 供电 | 锂电 + Type-C 充电，带电量检测 |

转接板原理图、接线、BOM、装配顺序见 `docs/`：
`adapter_board_pinout.md`、`adapter_board_BOM.md`、`adapter_wiring.html`、
`assembly_order_guide.md`、`HARDWARE_BOM.md`。

---

## 构建

需要 **ESP-IDF v5.4.4**（其他 v5.4.x 理论上兼容，未验证）。

```bash
# 1. 安装并导出 ESP-IDF 环境
. $IDF_PATH/export.sh          # Windows: %IDF_PATH%\export.bat

# 2. 设置目标芯片
idf.py set-target esp32s3

# 3. 编译
idf.py build

# 4. 烧录（把 COMx 换成实际串口）
idf.py -p COMx flash monitor
```

仓库根目录的 `build_d387.bat` 是开发时的构建脚本，里面的 `IDF_TOOLS_PATH` /
`esp-idf` 路径是作者本机配置，**仅供参考，不要直接照抄**。

烧录与双 OTA 分区的注意事项见 `docs/烧录须知-双OTA分区.md`。

---

## 生成词库与字库

固件词库与 SD 卡字库都是生成物，不在 git 里存上游原始数据。
按下面步骤可以完整复现（这是 GPL-3.0 意义上"对应源码"的部分）。

### 1. 准备生成期依赖

```bash
# 往 tools/.deps 装依赖，避免污染全局环境
pip install --target tools/.deps pypinyin jieba wordfreq
```

还需要下载第三方词表到 `tools/thirdparty/`（各源许可与快照 commit 见 `NOTICE.md`
与 `tools/thirdparty/README.md`）：

- rime-ice 快照 `927e1cf1d3eeb9bf4be85e3f684dba4dd485b6f6` 的 `cn_dicts/` 与 `en_dicts/`
- SUBTLEX-CH 词频表（Ghent University）

### 2. 解析上游词表

```bash
python tools/parse_thirdparty_dict.py
# 产出 tools/thirdparty/parsed/zh_rimeice.txt 等中间文本
```

### 3. 打分并生成词库

```bash
# Windows
set PYTHONPATH=tools\.deps
# macOS / Linux
export PYTHONPATH=tools/.deps

python tools/gen_words_jp.py --target 95000 --write
```

产出：

- `main/words.h` —— 板上层 3000 条（编译进固件）
- `tools/dict_out/dict.bin` —— SD 层 92000 条（推送到设备 `/sdcard/ime/dict.bin`）

打分口径与常量在 `tools/rank_words.py`；审计用 `tools/audit_dict.py`：

```bash
python tools/audit_dict.py
```

### 4. 生成字库

```bash
python tools/gen_builtin_font.py     # 重建内置 24px 点阵（思源黑体）
python tools/gen_font_bundle_ofl.py  # 生成 SD 卡字库 bundle
```

字库依赖 `freetype-py`、`numpy`、`Pillow`，字体文件路径在脚本顶部，
需自行准备 `NOTICE.md` 里列出的那几个开源字体。

### 5. 推送到设备

设备开热点后：

```bash
curl -X POST --data-binary "@build/typewriter-s3.bin" http://192.168.4.1/ota
curl -X POST --data-binary "@tools/dict_out/dict.bin"  http://192.168.4.1/dict
```

设备 IP 以其屏幕显示或路由器分配为准。

---

## 目录结构

```
main/           固件源码（编辑器、输入法、UI、各 app、驱动）
components/     epd5in79 等自建组件
epd5in79/       墨水屏驱动
tools/          词库/字库生成脚本、真机探针、审计工具
docs/           设计文档与踩坑记录
backup/         固件与词库归档（含 SHA256）
build/          构建产物（不进 git）
tests/          输入法纯逻辑 host 测试
assets/         图标、封面等素材
```

---

## 许可

固件与词库以 **GPL-3.0** 发布。你可以自由使用、修改、再分发，包括商业用途；
分发二进制时必须同时提供源码，并保留 `LICENSE` 与 `NOTICE.md`。

词库衍生自雾凇拼音 rime-ice（GPL-3.0）等源，字库来自思源黑体等开源字体，
完整署名与修改说明见 `NOTICE.md`。

外壳的 3D 模型与转接板的 Gerber **不在本仓库**，不随固件开源。

---

## 关于成品

如果你是从作者处购买整机：固件源码就是本仓库，随时可取；OTA 通过设备热点在本机推送，
不依赖任何云服务。设备不联网也能完整使用。