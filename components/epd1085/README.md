# epd1085 — 10.85″ 双 UC8279d SPI 墨水屏驱动

为 10.85 寸 **QYEG1085BNU79DF0（1360×480，左右两颗 UC8279d 各 680×480）** 准备的
ESP-IDF 驱动骨架。命令序列对照商家 STM32F103 例程 `EPD_W21/EPAPER.c`，等屏到货后
上机校准即可接入。

## 接线（T-Energy S3 ↔ 升压板 DESPI-C02 ↔ 屏）

| 信号 | S3 GPIO | 说明 |
|---|---|---|
| MOSI | 11 | 与 5.79 相同 |
| SCK | 12 | 与 5.79 相同 |
| CS1 | 10 | 左半（master）片选 |
| CS2 | 6 | 右半（slave）片选；原 5.79 的 PWR 脚改用途 |
| DC | 9 | 命令/数据，两颗共用 |
| RST | 8 | 硬复位 |
| BUSY | 7 | 忙状态 |
| 3V3 / GND | — | 高压由 DESPI-C02 产生，本驱动不输出 PWR |

SPI 模式 0、MSB first、首版 8MHz；同一时刻只拉低一个 CS。SD 卡仍复用 SPI3，
MISO=GPIO1，初始化时经 `epd1085_pins_t.miso` 传入。

## 帧缓冲

1bpp，bit=1 白 / bit=0 黑。整帧 81600 字节，每行 170 字节；驱动内部按左右半屏
（各 85 字节/行）拆分，分 16 行一块推送。

- 内部 RAM 紧张：`epd1085_fb_alloc_psram()` 把整帧放 PSRAM（本驱动为 CPU 推送，可用）；
- 必须 DMA 内部缓冲时用 `epd1085_fb_alloc_internal()`。

## 上机待确认（代码内 TODO）

1. **BUSY 极性**：按 STM32 例程口径高=空闲、低=忙，与 5.79 驱动相反，首屏验证。
2. **左右方向 / 镜像**：两颗为独立完整控制器，预期无需镜像；若左右反了交换 half。
3. **局部窗口**：当前只实现全屏局刷，0x91/0x90 窗口路径后续按需添加。
4. 温度值用固定档位（快刷 0x4B / 局刷 0x6E），因接线无 MISO 跳过读芯片温度。

## 接入步骤（屏到货后）

1. `main/CMakeLists.txt`：REQUIRES 中把 `epd5in79` 换成 `epd1085`。
2. `main.c`：`epd_t/epd_pins_t` 换成 `epd1085_t/epd1085_pins_t`，填 cs1/cs2（无 pwr），
   后端胶水回调（be_clear/be_base/be_partial…）改指向 `epd1085_*`。
3. `main/display.c`：新增 1360×480 的 `display_metrics_t`（边距、行距、每行字数重算）。
4. 帧缓冲分配按上面策略选 PSRAM 或内部。
5. 业务层（IME、编辑器、蓝牙、文件、状态机）不动。
