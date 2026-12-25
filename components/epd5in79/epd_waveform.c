/**
 * @file epd_waveform.c
 * @brief SSD1683 自定义波形纯内存构造（移植 Fastwave waveform.cpp，Apache-2.0）。
 */
#include "epd_waveform.h"
#include <string.h>

#define BLOCK_STRIDE 42
#define GROUP_STRIDE 7

static inline uint8_t phase(uint8_t vs, uint8_t tp)
{
    if (tp > 63) tp = 63;
    return (uint8_t)(((vs & 3u) << 6) | tp);
}

static inline uint8_t *group_at(uint8_t *ws, uint8_t block, uint8_t grp)
{
    return ws + (uint32_t)block * BLOCK_STRIDE + (uint32_t)grp * GROUP_STRIDE;
}

static void tail_volts(uint8_t *ws, const epd_wave_params_t *p)
{
    ws[227] = p->eopt;
    ws[228] = p->vgh;
    ws[229] = p->vsh1;
    ws[230] = p->vsh2;
    ws[231] = p->vsl;
    ws[232] = p->vcom;
}

void epd_wave_defaults(epd_wave_params_t *p)
{
    p->fr = 0x05;            /* 125Hz，本部件最快合法帧频 */
    p->reset_tp = 0;         /* 默认不打反极性回弹（trail chase 下会复现为暗闪） */
    p->drive_tp = 12;        /* MODE12：reset0 下 13 帧 ≈105ms；档2 加帧加深黑位（仓内 MODE12 121ms@reset2） */
    p->settle_tp = 1;
    p->rp = 1;
    p->sr_ab = 1;
    p->invert = false;
    p->touch_bb = true;    /* 已黑像素单帧 VSH1 反极性巩固，防长局刷链黑位褪灰（+1 帧 ~8ms） */
    p->balance_idle = false;
    p->volt_mask = EPD_WV_V_VCOM | EPD_WV_V_SRC;  /* 写 VCOM + 源极三字节；EOPT 不随附 */
    p->vsh1 = 0x4B;          /* 17V（手册上限；0x41=15V，+13% 驱动） */
    p->vsh2 = 0xA8;          /* 5V（POR） */
    p->vsl  = 0x3A;          /* -17V（手册上限；0x32=-15V） */
    p->vcom = 0x08;          /* -0.2V，偏置最小的合法档；0x00 非法 */
    p->vgh  = 0x17;          /* 20V */
    p->eopt = 0x22;          /* 2 放电扫描帧（默认掩码不写） */
}

void epd_wave_build(uint8_t *ws233, const epd_wave_params_t *p)
{
    memset(ws233, 0, EPD_WAVE_BYTES);
    uint8_t to_white = p->invert ? EPD_VS_VSL  : EPD_VS_VSH1;
    uint8_t to_black = p->invert ? EPD_VS_VSH1 : EPD_VS_VSL;
    uint8_t rp = p->rp ? p->rp : 1;
    uint8_t sr = p->sr_ab ? p->sr_ab : 1;
    uint8_t drive = p->drive_tp ? p->drive_tp : 1;

    /* 净冲量 = drive - reset；reset 超过 drive 会把像素反向推、画面反色，钳住。 */
    uint8_t reset = p->reset_tp;
    if (reset >= drive) reset = (drive > 1) ? (uint8_t)(drive - 1) : 0;

    struct { uint8_t block, target, kick; } lut[2] = {
        { EPD_LUTBW, to_white, to_black },
        { EPD_LUTWB, to_black, to_white },
    };
    for (uint8_t i = 0; i < 2; i++) {
        uint8_t *g = group_at(ws233, lut[i].block, 0);
        g[0] = rp;
        g[1] = reset ? phase(lut[i].kick, reset) : 0;
        g[2] = phase(lut[i].target, drive);
        g[3] = p->settle_tp ? phase(EPD_VS_VSS, p->settle_tp) : 0;
        g[4] = 0;
        g[5] = sr;
        g[6] = p->settle_tp ? 1 : 0;
    }

    /* 未变像素的电荷平衡填充：与驱动 block 同时间跨度，半 +VSH1 半 -VSL，净电荷为零，
       不额外占帧（各 LUT block 并发跑，波形只取最长 block）。 */
    if (p->balance_idle) {
        uint8_t span = (uint8_t)(reset + drive);
        uint8_t h = (uint8_t)(span / 2);
        uint8_t rest = (uint8_t)(p->settle_tp + (span - 2 * h));
        for (uint8_t b = 0; b < 2; b++) {
            uint8_t *g = group_at(ws233, b ? EPD_LUTBB : EPD_LUTWW, 0);
            g[0] = rp;
            g[1] = h ? phase(EPD_VS_VSH1, h) : 0;
            g[2] = h ? phase(EPD_VS_VSL, h) : 0;
            g[3] = rest ? phase(EPD_VS_VSS, rest) : 0;
            g[4] = 0;
            g[5] = sr;
            g[6] = rest ? 1 : 0;
        }
    }

    /* 已黑像素单帧巩固，防长局刷链里褪灰；可选，1 帧。
       [#197 对照] 原厂 GD 局刷表 BB=24 VSS + 1 VSH1（反极性巩固）；此前误用 to_black=VSL
       （出黑同向），与原厂表及头文件注释不符。先改 to_white=VSH1 对齐原厂，上机看静态黑褪势。 */
    if (p->touch_bb) {
        uint8_t *g = group_at(ws233, EPD_LUTBB, 0);
        g[0] = 1;
        g[1] = phase(to_white, 1);
        g[5] = 1;
    }

    ws233[224] = p->fr;
    tail_volts(ws233, p);
}

void epd_wave_build_null(uint8_t *ws233, uint8_t tp, uint8_t fr)
{
    memset(ws233, 0, EPD_WAVE_BYTES);
    if (!tp) tp = 1;
    /* 五个 block 都在 VSS 跑同样帧数：时序成本全保留，电场为零，画面不变。 */
    for (uint8_t b = 0; b < 5; b++) {
        uint8_t *g = group_at(ws233, b, 0);
        g[0] = 1;
        g[1] = phase(EPD_VS_VSS, tp);
        g[5] = 1;
    }
    ws233[224] = fr;
    /* 电压 trailer 留 0：探针以 write_volt=false 加载，这些字节不会发出。 */
}

void epd_wave_build_probe(uint8_t *ws233, uint8_t block, uint8_t level, uint8_t tp,
                          uint8_t fr, const epd_wave_params_t *volts)
{
    memset(ws233, 0, EPD_WAVE_BYTES);
    if (block > 4) block = 4;
    if (!tp) tp = 1;
    uint8_t *g = group_at(ws233, block, 0);
    g[0] = 1;
    g[1] = phase(level, tp);
    g[5] = 1;
    ws233[224] = fr;
    if (volts) tail_volts(ws233, volts);
}

uint16_t epd_wave_frames(const uint8_t *ws233)
{
    uint16_t worst = 0;
    for (uint8_t b = 0; b < 5; b++) {
        uint32_t total = 0;
        for (uint8_t gi = 0; gi < 6; gi++) {
            const uint8_t *g = ws233 + (uint32_t)b * BLOCK_STRIDE + (uint32_t)gi * GROUP_STRIDE;
            uint16_t ab = (uint16_t)((g[1] & 0x3F) + (g[2] & 0x3F)) * g[5];
            uint16_t cd = (uint16_t)((g[3] & 0x3F) + (g[4] & 0x3F)) * g[6];
            total += (uint32_t)g[0] * (ab + cd);
        }
        if (total > worst) worst = (uint16_t)(total > 0xFFFF ? 0xFFFF : total);
    }
    return worst;
}

uint32_t epd_wave_fr_period_us(uint8_t fr)
{
    switch (fr & 0x0F) {
    case 0x1: return 40556;   /* 25Hz 标称 */
    case 0x2: return 20306;   /* 50 */
    case 0x3: return 13509;  /* 75 */
    case 0x4: return 10151;  /* 100 */
    case 0x5: return 8112;    /* 125（实测，非标称 8000） */
    case 0x9: return 27017;   /* 37.5 */
    case 0xA: return 16223;   /* 62.5 */
    case 0xB: return 11607;   /* 87.5 */
    case 0xC: return 9029;    /* 112.5 */
    default: return 0;
    }
}

const char *epd_wave_fr_name(uint8_t fr)
{
    switch (fr & 0x0F) {
    case 0x1: return "25Hz";
    case 0x2: return "50Hz";
    case 0x3: return "75Hz";
    case 0x4: return "100Hz";
    case 0x5: return "125Hz";
    case 0x9: return "37.5Hz";
    case 0xA: return "62.5Hz";
    case 0xB: return "87.5Hz";
    case 0xC: return "112.5Hz";
    default:  return "INVALID";
    }
}

bool epd_wave_fr_valid(uint8_t fr)
{
    return epd_wave_fr_period_us(fr) != 0;
}
