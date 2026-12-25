# Retrofolio 双屏版 — 刷新策略源码包（外部评审用）

> ⚠ 本文是 D154 时期的外部评审包，`EPD_FAST_DIFF` 口径已变（现为 1）。
> **锁屏/屏保必须走自定义快刷 LUT**（D335）的结论与取证链见
> [`锁屏刷新-为何必须走快刷LUT.md`](./锁屏刷新-为何必须走快刷LUT.md)。

固件 **V2.2.154-D**，ESP-IDF v5.4.4，主控 ESP32-S3（LILYGO T-Energy S3）。
本包只含刷新链路相关源码，不含 UI 渲染 / 输入法 / 网络代码。

---

## 1. 硬件前提

| 项 | 值 |
|---|---|
| 主屏 | 5.79″ 792×272 墨水屏，**双级联 SSD1683**（每片独立控一半像素，各自有 LUT 与 RAM） |
| 接口 | SPI3，8 MHz，mode 0，单 CS，MOSI 11 / SCK 12 / DC 9 / RST 8 / BUSY 7（**高=忙**） |
| 副屏 | SSD1322 OLED 256×64，仅做状态显示，不参与本策略 |
| 帧缓冲 | 792×272/8 = 26,928 B，单平面；快刷时另有一份 OLD 平面（上一帧）放 PSRAM |

要点：**两颗 SSD1683 必须各自写 LUT**（主片命令 `0x32`、从片 `0xB2`），只写主片会导致左右两半波形不一致、接缝发暗。

---

## 2. 文件地图（对应行号是包内文件真实行号）

| 文件 | 关键位置 | 作用 |
|---|---|---|
| `main/board_config.h` | **:118** `#define EPD_FAST_DIFF 0` | 双屏/单屏刷新路线总开关。**双屏当前为 0** |
| `main/main.c` | **:186** `be_fast()` | 打字路后端胶水，按上面这个宏二选一 |
| `main/main.c` | **:178~198** | 其余后端胶水：`be_base`(GC 0xF7) / `be_partial`(OTP 窗口局刷) / `be_partial_otp`(OTP 全屏 0xFF) |
| `main/main.c` | **:240~346** `refresh()` | **刷新路由状态机**，五级优先级 + 两套残影计数 |
| `main/main.c` | **:50 / :55** | `PARTIAL_MAX 120`（界面路）/ `PARTIAL_TYPE_MAX 180`（打字路） |
| `components/epd5in79/epd5in79.c` | **:566** `epd_display_fast()` | 自定义波形快刷主实现（裸 `0x0C` + 双平面差分） |
| `components/epd5in79/epd5in79.c` | **:528** `epd_display_partial_win()` | 厂商 OTP 局刷波形（**当前实际走这条，≈0.62 s**） |
| `components/epd5in79/epd5in79.c` | **:439** `epd_display_base()` | GC 黑白全刷 `0xF7`，≈1.86 s |
| `components/epd5in79/epd5in79.c` | **:628** `epd_sleep()` | 深睡；注意：**全工程无调用点** |
| `components/epd5in79/epd_waveform.c` | **:32** `epd_wave_defaults()` | 波形参数默认值（帧频/驱动帧数/电压） |
| `components/epd5in79/epd_waveform.c` | **:52** `epd_wave_build()` | 拼 233 字节 LUT（5 block × 6 group × 7 字节 + tail） |
| `docs/DC偏置与残影治理.md` | — | 残影机理、风险分级、四条治理策略与验收判据 |
| `docs/fastwave_params_archive.md` | — | 快刷参数存档、归档 bin 的 SHA256、电压红线、回退方法 |

---

## 3. 刷新路由（`refresh()`，按优先级）

```
1  ui->force_base        → GC 全刷 0xF7        ≈1860 ms   手动双 Shift
2  count >= limit        → GC 全刷 0xF7        ≈1860 ms   界面 120 次 / 打字 180 次
3  page_changed          → OTP 全屏局刷 0xFF   ≈ 620 ms   跨页强制
4  modal 开合            → OTP 全屏局刷 0xFF   ≈ 620 ms   弹窗叠换
5  typing                → be_fast()                       见下
6  其他（菜单在同页移动） → OTP 窗口局刷 0xFF   ≈ 620 ms
```

第 5 支的内部逻辑：

```c
#if EPD_FAST_DIFF
    return epd_display_fast(ctx, fb, s_fb_prev);      // 快刷 ≈105 ms，双屏现已关闭
#else
    return epd_display_partial_win(ctx, fb, -1, -1);  // 厂商 OTP 局刷 ≈620 ms，双屏现状
#endif
```

两套计数器不混账：界面路 `s_partial_n`、打字路 `s_type_n`，任一分支触发全刷后**两者同时清零**。
`dirty_rows / full_rows` 只写日志，自 2026-11-25「方案 A」起不再参与判定。

---

## 4. 快刷的帧账（`epd_display_fast`）

帧频 `fr = 0x05` → 125 Hz，实测 `8112 µs/帧`（代码里 `epd_wave_fr_period_us()` 是这张表的唯一来源）。

```
frames = reset_tp + drive_tp + settle_tp
       =    0     +    12    +     1      = 13 帧
13 × 8.112 ms = 105.5 ms   ← 波形时间
```

端到端（按键到上屏）还需加：LUT 双片重载 + 双平面 SPI 推送（8 MHz 下单平面 ≈54 ms，两平面 ≈81 ms），实测落在 **190 ms 量级**；日志格式：

```
fast: load <LUT>ms spi <推帧>ms prep <窗口设置>ms wave <波形>ms
```

三个档位的实测对照：

| 路径 | 波形 | 端到端 |
|---|---|---|
| 快刷（13 帧 @125 Hz） | 105.5 ms | ≈190 ms |
| OTP 局刷（0xFF） | 482 ms | ≈620 ms |
| GC 全刷（0xF7） | ~1700 ms | 1853–1930 ms |

---

## 5. LUT 实际内容（`epd_wave_build`）

只填三组，`LUTWW` 空着：

| block | 含义 | 内容 | 帧数 |
|---|---|---|---|
| `LUTBW` | 白→黑 | `VSL` × 12 + `VSS` × 1 | 13 |
| `LUTWB` | 黑→白 | `VSH1` × 12 + `VSS` × 1 | 13 |
| `LUTBB` | 黑→黑 | `VSH1` × 1（`touch_bb`） | 1 |
| `LUTWW` | 白→白 | 空（`balance_idle=false`） | 0 |

对齐的电压档（手册上限，无余量）：

```
VSH1 = 0x4B = +17 V     VSL = 0x3A = −17 V
VSH2 = 0xA8 = +5 V      VCOM = 0x08 = −0.2 V（0x00 非法，会反色+闪烁）
VGH  = 0x17 = +20 V     EOPT = 0x22（2 个放电扫描帧）
```

> **±18 V 及以上 = 快速永久损伤**，这条是硬红线。

---

## 6. 已知问题（评审重点，按严重度）

1. **`LUTBB` 是唯一单向充电源。** `touch_bb` 让每个「黑→黑」像素每刷一次就吃 1 帧 `VSH1(+17 V)`，没有负向补偿。静态黑区（边框、状态栏、已输入段落）会随刷新次数线性累积正电荷。注意：`BW/WB` 两组本身帧数是对称的（各 12 帧、极性相反），所以「让 W→B 和 B→W 面积抵消」这条其实已经满足，真正的不平衡在 BB。
2. **只有计数兜底，没有空闲触发。** 停手后不会自动洗屏，得等计数撞到 120/180 才全刷；长时间连续输入时会一路扛到阈值。
3. **休眠前不刷白。** `be_sleep` 只注册了回调，全工程无调用点；`enter_standby()` 只推一帧基底全刷屏保，然后就不管了。断电静置期残留电场会继续「焖」。
4. **`balance_idle` 不可用。** 零净电荷填充（半 `VSH1` 半 `VSL`）代码是完整存在的，但上游实测会整幅破图，本工程注释标「未启用」，不要直接打开。
5. **电压卡在 ±17 V 上限**，波形任何加帧尝试都没有电压余量可换。
6. **注释与参数不一致**：`epd_display_fast()` 上方注释写「默认 drive10」，实际 `epd_wave_defaults()` 是 `drive_tp = 12`（13 帧）。属历史遗留，不影响行为。

---

## 7. 想请评审的四件事

1. 13 帧 @125 Hz 的紧预算下，**有没有比「加 1 帧 VSL 对冲」更省帧的电荷对称做法**（例如用 `reset_tp=1` + `drive_tp=11` 重新分配，保持总帧数不变）。
2. `LUTBB` 从「1 帧 VSH1」改成「1 帧 VSH1 + 1 帧 VSL」是否足够把静态黑区的净冲量压回 0；还是必须按像素历史做跨帧补偿。
3. **双片级联**时，两片各自 `0x32`/`0xB2` 独立写 LUT、独立 RAM 镜像（从片 X 递减：`chip col = 99 − buf col`；两片 Y 都递减：`chip row = 271 − buf row`），是否存在相位不同步 / 接缝处电荷分布不均的风险。
4. 洗屏目标用 **OTP 全屏局刷 `0xFF`（0.62 s）替代 GC `0xF7`（1.86 s）** 是否有长期副作用——这个决策来自 2026-11 的实测（快刷累积态下直接跑 GC 长波形会发灰/重影），属于经验结论，缺理论支撑。

---

## 8. 许可

`epd_waveform.c` 与 `epd_display_fast()` 移植自
**bootdsc/Fastwave-Eink-Driver**（Apache-2.0），
<https://github.com/bootdsc/Fastwave-Eink-Driver>，
端口目录 `ports/ssd1683-crowpanel-579/`。