#pragma once

/* ════════════════════════════════════════════════════════════════════════
 * 工程归属 / 防污染标记（#345）
 *
 * 本工程：Retrofolio 双屏写作机，主屏 = 微雪 5.79" 792×272 黑白墨水屏，
 *         驱动组件 components/epd5in79（epd5in79.h）；副屏 = SSD1322 256×64 OLED。
 *
 * 禁止串入以下其他工程的驱动 / 引脚 / 高度常量（历史上曾误切到 10.85 驱动链）：
 *   - components/epd1085（10.85" 1360×480 UC8279D×2 双片选，独立工程 F:\10.85 Eink\epd1085-test）；
 *     该目录在本工程保留但不链接，main 不得引用 epd1085.h / epd1085_* 符号。
 *   - 0.91" SSD1306 128×32 OLED 驱动（独立工程 F:\esp32\oled091-test），与本工程 SSD1322 副屏无关。
 *   - 4.26" SSD1677 / 4.7" ESP32-S31 等其他墨水屏工程的初始化序列与尺寸宏。
 *
 * 换屏时：先在本文件与 components/ 下新增对应驱动，再改 display 后端回调；
 *         不得直接把别的工程 main.c / board_config.h / CMakeLists 覆盖进来。
 * ════════════════════════════════════════════════════════════════════════ */

// ── 板型选择 ────────────────────────────────────────────────────────────────
// 0 = 当前在用裸 DevKit（基线，现网固件）；1 = LILYGO T-Energy S3（移植目标板）。
// 换板移植时切 1；屏/外设脚位按板型展开。
#define BOARD_T_ENERGY  1

/* ── 有线 USB 键盘 HID Host 开关 ────────────────────────────────────────────
 * USB Host 与内置 USB-Serial-JTAG 共用 GPIO19/20 内部 PHY，二者互斥。
 * 旧板 console 走 UART0 CH340，PHY 空闲给 Host，Host 开；
 * T-Energy 新板无串口桥，console 必须走 USJ（占 19/20），Host 先关，
 * 仅保留 BLE 键盘 + 板载按键。待新板 OTG Host 对外供 VBUS 方案实测后再评估开启。 */
#if BOARD_T_ENERGY
#define USB_HOST_ENABLE  0
#else
#define USB_HOST_ENABLE  1
#endif

// ── ESP32-S3-N16R8 ↔ 微雪 5.79" 墨水屏 接线表（首版草案，接线时核对）──────────
// 屏 VCC  → 3.3V（模块板载电平转换，S3 IO 为 3.3V，勿接 5V）
// 屏 GND  → GND
#define EPD_PIN_MOSI   11   // DIN  (MOSI)
#define EPD_PIN_SCK    12   // CLK  (SCK)
#define EPD_PIN_CS     10   // CS   片选，低有效
#define EPD_PIN_DC     9    // DC   数据/命令
#define EPD_PIN_RST    8    // RST  复位
#define EPD_PIN_BUSY   7    // BUSY 忙状态输入
#define EPD_PIN_PWR    6    // PWR 电源使能；官方例程初始化时拉高，需接屏 PWR 脚并置高

/* ── #81 OLED 副屏（SSD1322 256x64，4-SPI）──
 * 独立 SPI2_HOST 总线（不与墨水屏 SPI3 共享 SCK/MOSI），五根信号全插主板空孔，
 * 主屏线不动。实物核对（2026-11-17）：下排 13/15 被现有线占用，46/3 为 strapping 避开。
 * CN1 4-SPI 脚位：1 GND / 2 VDD(3.3V) / 4 SCLK / 5 SDIN / 14 D/C / 15 /RST / 16 /CS。
 * 板型差异：T-Energy S3 的 GPIO16 未上排针，SCK 挪到 GPIO21（官方 PINMAP 复核）。 */
#if BOARD_T_ENERGY
#define OLED_PIN_SCK    21
#else
#define OLED_PIN_SCK    16
#endif
#define OLED_PIN_MOSI   5
#define OLED_PIN_CS     14
#define OLED_PIN_DC     18
#define OLED_PIN_RST    17

/* ── 外接操作键（脱键盘导航，预留）──
 * 内部上拉、低有效：按键一端接 GPIO，另一端接 GND；松开读高、按下读低。
 * 确认键：短按=回车确认(KB_ACT_NEWLINE)，长按=返回 Esc(KB_ACT_ESC)；
 * 下一键：短按=下一个(KB_ACT_DOWN)，长按=上一个(KB_ACT_UP)；两键同按=基底全刷。
 * T-Energy 上 39=MTCK、40=MTDO（JTAG）；本项目日志走 UART0、不用 JTAG，可作普通 GPIO。
 * KEY_BTN_ENABLE=0 时不初始化 GPIO、不入队事件，现网行为不变。 */
#define KEY_CONFIRM_PIN  39
#define KEY_NEXT_PIN     40
#define KEY_BTN_ENABLE   1

/* ── SD 卡（SPI 复用 SPI3 大屏总线）──
 * SCK12/MOSI11 与墨水屏共享同一 SPI3；MISO=GPIO1、CS=GPIO2 独立。
 * 模块 VCC 只接 3.3V、与主板共地；SD CS 与屏 CS 分时选通，总线不冲突。
 * SD_CARD_ENABLE=0 时不初始化、不挂载，现网行为不变。 */
#define SD_CARD_ENABLE   1
#define SD_PIN_MISO      1
#define SD_PIN_CS        2

/* ── 电池电量检测（IO3 = ADC1_CH2，板载 ×2 分压）──
 * 官方例程口径：电池电压 mV = ADC 脚测得 mV × 2。曲线拟合校准后分段映射 SOC。
 * 充电状态：HX6610S 的 CHRG(6)/STDBY(7) 在板上只接板载指示灯，未引到主控 GPIO。
 * 当前固件纯软件判外接 USB（USJ 收到主机 SOF 帧视为接电脑），接 USB 期间冻结显示
 * 电量、不按抬高电压跳满；BAT_CHRG_PIN 为预留飞线脚——将来从 CHRG 脚引一根线到
 * 空闲 GPIO（开漏、内部上拉，充电中拉低），填脚号后充电标识与软件判据相或；-1 = 未接。 */
#define BAT_ADC_ENABLE      1
#define BAT_ADC_PIN         3
#define BAT_ADC_CHANNEL     2          // ADC1_CH2（GPIO3）
#define BAT_DIVIDER_RATIO   2          // 分压比：Vbat = Vpin × 2
#define BAT_CHRG_PIN       -1          // 预留：CHRG 飞线 GPIO；-1 = 未接
#define BAT_CHRG_ACTIVE_LOW 1          // CHRG 充电中拉低（开漏）

/* 点亮验证开关：1=启动时初始化 OLED 副屏并跑测试图案（#81-A3 接线通电用）；
 * 0=不接入，现网固件行为不变。硬件接线与脚位核对完成前保持 0。 */
#define OLED1322_TEST   0

/* T192 快刷只读探针开关：1=基底全刷后跑一轮 calib/seqscan（串口出帧周期/固定成本数据），
 * 全程空波形画面不变，结束自动恢复 OTP 基线；0=不接入，现网固件行为不变。 */
/* ── INMP441 I2S 麦克风（#253 在线语音输入）──
 * 探针工程 probe-tenergy 已验证脚位与声道：BCLK=GPIO4、WS=GPIO13、DIN=GPIO38（FSPI_WP，
 * 板载上拉）；LR 接地定左声道，VCC 3.3V、GND 共地，勿接 5V。32bit 帧内 24bit 左对齐，
 * STEREO 采集软件抽左声道（偶索引）。MIC_ENABLE=0 时不初始化 I2S，现网行为不变。 */
#define MIC_ENABLE       1
#define MIC_PIN_BCLK     4
#define MIC_PIN_WS       13
#define MIC_PIN_DIN      38
#define MIC_SAMPLE_RATE  16000
#define MIC_MAX_SEC      60          /* 单段录音上限，百度短语音 ≤60s */

#define EPD_FAST_PROBE  0

/* T194 自定义波形真差分快刷开关：1=局刷走 epd_display_fast（双平面差分 + 裸 0x0C，
 * 默认 drive12/125Hz，源极轨顶格 ±17V）；0=厂商 OTP 局刷（0xFF）保守路径。
 *
 * 2026-11-24 决策（D 双屏）：双屏靠双屏布局解决跟手，不再承担快刷烧屏/残影风险，
 * 本开关切 0，全部刷新走官方 OTP partial / GC base。单屏 S 工程保持 1 不变。
 * 快刷完整参数、归档基线与回退方法见 docs/fastwave_params_archive.md；
 *
 * #413（2026-12-15）：D 双屏改为**常开编译（=1）+ 运行期开关**。
 * 编译开关只管"快刷代码是否编进来"（s_fb_prev 是否分配、epd_wash 可用），
 * 是否真走快刷由 ui->refresh_fast 决定（设置页"实验功能 → 刷新策略"，
 * 默认 0=默认 OTP 局刷，与切 0 时的体验一致）；关掉只是不调用，不是不编译。
 * 这样切换不需要重烧固件，极化平衡洗屏也始终可用。 */
#define EPD_FAST_DIFF   1

/* ── 调试：全黑帧固定停留（验屏全黑均匀度 / 查残留墨点用）──
 * 1 = 基底建立后推一整屏纯黑（GC 全刷上屏），随后停在死循环、不进 UI 状态机；
 *     串口见 "BLACK HOLD" 日志。验完务必改回 0，否则正常系统进不去。
 * 0 = 关闭，现网行为不变。 */
#define EPD_BLACK_HOLD  0
