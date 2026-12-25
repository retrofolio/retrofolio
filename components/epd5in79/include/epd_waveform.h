/**
 * @file epd_waveform.h
 * @brief SSD1683 自定义波形（LUT）纯内存构造 —— 移植自 Fastwave-Eink-Driver
 *        ports/ssd1683-crowpanel-579/firmware/waveform.h（Apache-2.0）。
 *
 * 本模块只在 RAM 里拼 233 字节波形表，不碰 SPI/寄存器；硬件加载由 epd5in79 驱动层完成。
 *
 * 233 字节布局（bw 模式，5 个 LUT × 6 组 × 7 字节）：
 *   bytes 0..226  -> 0x32（级联从片 0xB2）LUT
 *   byte  227      -> 0x3F EOPT
 *   byte  228      -> 0x03 VGH
 *   bytes 229..231 -> 0x04 VSH1/VSH2/VSL
 *   byte  232      -> 0x2C VCOM
 *   byte  224      -> FR 帧频码；225/226 -> XON
 *
 * 每组 7 字节：[RP, phaseA, phaseB, phaseC, phaseD, SR_AB, SR_CD]；
 * phase = VS[7:6] | TP[5:0]，TP=相长帧数 0..63。
 */
#pragma once

#include <stdint.h>
#include <stdbool.h>

#define EPD_WAVE_BYTES 233

/* VS 电平档位（SSD1683 手册 Table 6-6）。 */
enum {
    EPD_VS_VSS  = 0,
    EPD_VS_VSH1 = 1,
    EPD_VS_VSL  = 2,
    EPD_VS_VSH2 = 3,
};

/* LUT block 下标：0=C(VCOM) 1=WW 2=BW(终白) 3=WB(终黑) 4=BB。 */
enum {
    EPD_LUTC  = 0,
    EPD_LUTWW = 1,
    EPD_LUTBW = 2,
    EPD_LUTWB = 3,
    EPD_LUTBB = 4,
};

/* 波形电压寄存器掩码：位 1=EOPT 0x3F / 2=VGH 0x03 / 4=源极 0x04 / 8=VCOM 0x2C。
 * 电压 trailer 不许整块写，必须按掩码逐寄存器选送；EOPT 不进默认掩码（+17ms 且闪）。 */
enum {
    EPD_WV_V_NONE  = 0,
    EPD_WV_V_EOPT  = 1,
    EPD_WV_V_VGH   = 2,
    EPD_WV_V_SRC   = 4,
    EPD_WV_V_VCOM  = 8,
    EPD_WV_V_ALL   = 15,
};

typedef struct {
    uint8_t fr;         /* FR 码，见 wave_fr_period_us 表 */
    uint8_t reset_tp;   /* 反极性回弹相，帧 0..63 */
    uint8_t drive_tp;   /* 驱动相，帧 1..63 */
    uint8_t settle_tp; /* 松弛相（VSS 保持），帧 0..63 */
    uint8_t rp;         /* 组重复次数 */
    uint8_t sr_ab;      /* A+B 状态重复 */
    bool    invert;     /* 翻转哪条轨驱黑（探针定） */
    bool    touch_bb;   /* 已黑像素单帧 VSH1 补驱 */
    bool    balance_idle;/* 未变像素给等幅 +VSH1/-VSL 平衡对，防单侧 DC 偏置 */
    uint8_t volt_mask;  /* EPD_WV_V_* 位掩码 */
    uint8_t vsh1, vsh2, vsl, vcom, vgh, eopt;
} epd_wave_params_t;

/** 出厂默认档：125Hz、drive10/settle1、仅写 VCOM(-0.2V)。 */
void epd_wave_defaults(epd_wave_params_t *p);

/** 按参数拼 233 字节表。 */
void epd_wave_build(uint8_t *ws233, const epd_wave_params_t *p);

/** 全 VSS 空波形：帧数与真实波形相同但不加电场，画面不变 —— 时序探针用。 */
void epd_wave_build_null(uint8_t *ws233, uint8_t tp, uint8_t fr);

/** 只驱一个 LUT block：用于上机辨认过渡类别归属。 */
void epd_wave_build_probe(uint8_t *ws233, uint8_t block, uint8_t level, uint8_t tp,
                          uint8_t fr, const epd_wave_params_t *volts);

/** 波形将跑的帧数（各驱动 block 的最大值）。 */
uint16_t epd_wave_frames(const uint8_t *ws233);

/** FR 码 -> 实测帧周期 us（本机面板实测，比手册标称高约 1.4%）；非法返回 0。 */
uint32_t epd_wave_fr_period_us(uint8_t fr);
const char *epd_wave_fr_name(uint8_t fr);
bool epd_wave_fr_valid(uint8_t fr);
