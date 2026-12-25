# 快刷（Fastwave 自定义波形）参数存档

> 归档日期：2026-11-24
> 决策：**双屏 D 版切回官方 OTP 保守驱动**（双屏靠双屏布局解决跟手，不再承担快刷风险）；**单屏 S 版维持当前快刷**。本档永久保留快刷全部参数、代码位置与回退方法，后续需要再调用/对比时照此恢复。

## 1. 快刷固件归档基线

| 路线 | 固件 | 路径 | 大小 | SHA256 | 状态 |
|---|---|---|---|---|---|
| 双屏 D | V2.2.81-D fast | `backup\dual\typewriter-s3_V2.2.81-D_fast.bin` | 2860992 B | `9132F4B64E53CB0F2E0D1B7C4797651A24781A2AF90FE10E7968E642FE5E5EB3` | 已烧 COM25 |
| 单屏 S | V2.2.35-S fast | `backup\single\typewriter-s3_V2.2.35-S_fast.bin` | 2588384 B | `0E00688C2E19D296B9A912E6D5AB2CBA7C41B6E8E5DFE477CDC99F023341B4DC` | 未上机 |

两份 fast 档与对应无后缀基线 bin 哈希一致（同源复制留标记）。

## 2. 波形默认参数（双/单屏一致）

来源：`components/epd5in79/epd_waveform.c` → `epd_wave_defaults()`。

| 参数 | 值 | 含义 / 档位对照 |
|---|---|---|
| `fr` | `0x05` | 帧频 125Hz（本部件最快合法帧频；实测周期 8112us） |
| `reset_tp` | `0` | 反极性回弹相帧数 0（trail chase 下会复现暗闪，默认不打） |
| `drive_tp` | `12` | 驱动相 12 帧；reset0 下 13 帧 ≈105ms |
| `settle_tp` | `1` | 松弛相（VSS 保持）1 帧 |
| `rp` | `1` | 组重复次数 |
| `sr_ab` | `1` | A+B 状态重复 |
| `invert` | `false` | 翻转哪条轨驱黑（探针定） |
| `touch_bb` | `true` | 已黑像素单帧 VSH1 反极性巩固，防长局刷链黑位褪灰（+1 帧 ~8ms） |
| `balance_idle` | `false` | 未变像素等幅 +VSH1/−VSL 平衡对（本档关闭，未启用） |
| `volt_mask` | `VCOM \| SRC`（8\|4=12） | 写 VCOM(0x2C) + 源极三字节(0x04)；EOPT(0x3F) 不随附 |
| `vsh1` | `0x4B` | **+17V**（手册上限；`0x41`=15V，+13% 驱动） |
| `vsh2` | `0xA8` | +5V（POR） |
| `vsl` | `0x3A` | **−17V**（手册上限；`0x32`=−15V） |
| `vcom` | `0x08` | −0.2V（偏置最小合法档；`0x00` 非法） |
| `vgh` | `0x17` | 20V |
| `eopt` | `0x22` | 2 放电扫描帧（默认掩码不写） |

### 电压红线（务必遵守）

- 规格上限 **±17V**；**±18V 或更高 = 快速永久损坏，scrub 救不回**，禁止再加档。
- 合法源极档位仅 ±15 / ±16 / ±17；17 已是 boost，到顶即停。
- 对照官方 OTP 电压（`restore_volts_otp`）：VSH1=`0x41`(15V)、VSH2=`0xA8`(5V)、VSL=`0x32`(−15V)、VCOM=`0x40`。

## 3. 快刷激活序列

位置：`components/epd5in79/epd5in79.c` → `epd_display_fast()`。

1. 首帧在 RAM 拼默认波形表 `s_fast_ws[233]`，`wave_load(dual, VCOM|SRC)`；
2. `ensure_rails_for(0x0C)`：轨未上则先抬一次，后续帧留轨上不循环抬降；
3. 双平面差分：`push_new_image(fb)`（NEW）、`push_ref_image(fb_prev)`（OLD）；
4. `0x21` 写 `0x00, 0x10`；
5. `0x22` 写 `0x0C`（裸 DISPLAY，留轨上），`0x20` 激活，`wait_busy_tight(8000)`；
6. 滚动差分基准：`fb_prev ← fb`，下一帧以上一帧为 OLD。

软件基准帧 `s_fb_prev`（26928B）放 PSRAM；原内部 RAM 翻转缓冲 `s_rot`（26928B）已于 D84 路线 B 删除，fb 直送底层 DMA（旧版 D81–D83 含 s_rot，回退旧 bin 时仍在）。

## 4. 刷新路由与兜底阈值（`main/main.c` 现行）

| 常量 | 值 | 用途 |
|---|---|---|
| `PARTIAL_MAX` | 120 | 界面路（菜单/文库/设置）局刷计数，到限退基底全刷 |
| `PARTIAL_TYPE_MAX` | 180 | 打字路快刷计数，到限退基底全刷 |
| `DIRTY_FULL_ROWS` | 96 | 同页脏行跨度达此值退全屏局刷/全刷 |

路由顺序：手动 GC（force_base）→ 计数/整屏兜底 base（0xF7）→ 跨页 OTP 局刷（0xFF）→ 弹窗开合 OTP 局刷 → 打字路快刷（`be_fast`）→ 界面路 OTP 局刷。

> 已知待收紧项：120/180 兜底阈值偏高（业界经验 5~20）；`balance_idle` 关闭，长局刷链未变像素无电荷平衡。后续若重开快刷，先按上机残影拐点下调阈值，并评估开 `balance_idle`。

## 5. 代码位置索引

| 内容 | 文件 |
|---|---|
| 波形参数默认值 / LUT 构造 | `components/epd5in79/epd_waveform.c`（`epd_wave_defaults` / `epd_wave_build`） |
| 波形电平档 / LUT block 枚举 | `components/epd5in79/include/epd_waveform.h` |
| 快刷推送路径 | `components/epd5in79/epd5in79.c`（`epd_display_fast`） |
| 编译开关 | `main/board_config.h` → `EPD_FAST_DIFF` |
| 上层路由 / 基准帧 | `main/main.c`（`be_fast`、`s_fb_prev`、`refresh`） |
| 官方电压恢复 | `epd5in79.c` → `restore_volts_otp` |

## 6. 开关与回退

- **关闭快刷（当前双屏 D 状态）**：`board_config.h` 中 `EPD_FAST_DIFF 0`。此时 `be_fast` 的 `#else` 分支自动走 `epd_display_partial_win`（官方 OTP 局刷 0xFF）；`s_fb_prev` 不分配，快刷路径不编译。
- **恢复快刷**：`EPD_FAST_DIFF` 改回 `1`，参数即第 2 节默认档；无需改其他代码。
- 单屏 S 工程对应文件同构，开关当前保持 `1`。

## 7. 上游出处与许可

- 上游项目：`bootdsc/Fastwave-Eink-Driver`（SSD1683 / SSD1677 / SSD1681 自定义波形），本工程 `epd_waveform.c` 头注释标明移植自其 `ports/ssd1683-crowpanel-579/firmware/waveform.h`。
- 许可证：**Apache-2.0**（含专利授权条款）；随固件分发需保留 LICENSE / NOTICE 并注明改动。与 Micro Journal 项目的 CC BY-NC 不同，勿混淆。
- 上游风险文档：`docs/BURN-IN.md`（烧屏机理、电压红线、静置/BB/纯色条注意事项、恢复刷法）。

## 8. 使用风险备忘

- 快刷属"超出日常阅读器设计用法"：跟手靠短帧 + 17V boost，粒子可能中途停灰，残影需定期全刷还债。
- 上游重灾区是持续视频流（每秒几十帧整屏 kick）；本机为事件驱动打字，静置不刷新，风险低于视频场景。
- 长时间使用后若出现整块灰底/旧字褪不净：跑多轮全屏黑白全刷往返（GC / scrub），局部差分刷不动已停下的粒子。
- 不要把快刷固件用于持续动画/视频流；不要上调电压档位。
