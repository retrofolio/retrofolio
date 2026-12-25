/**
 * @file epd5in79.h
 * @brief 微雪 5.79" 792x272 黑白双色（4 灰阶）SPI 双 IC 墨水屏驱动（ESP-IDF）。
 *
 * 移植自 Waveshare 官方 Arduino 例程 epd5in79（双 IC：左右各控半屏，S 控制器
 * 寄存器地址 = M 控制器 + 0x80，右半屏数据镜像）。
 *
 * 帧缓冲布局：1bpp，bit=1 白 / bit=0 黑；每行 EPD_WIDTH/8 = 99 字节，共 272 行，
 * 整帧 EPD_FB_BYTES = 26928 字节。
 */
#pragma once

#include <stdint.h>
#include <stddef.h>
#include "esp_err.h"
#include "driver/spi_master.h"

#ifdef __cplusplus
extern "C" {
#endif

#define EPD_WIDTH   792
#define EPD_HEIGHT  272
#define EPD_FB_BYTES (EPD_WIDTH * EPD_HEIGHT / 8)   // 26928

typedef struct {
    int mosi;   // DIN  (MOSI)
    int sck;    // CLK  (SCK)
    int cs;     // 片选，低有效
    int dc;     // 数据/命令：高=数据，低=命令
    int rst;    // 复位，低电平复位
    int busy;   // 忙状态输入（极性见 .c 注释，上机实测确认）
    int pwr;    // 电源通断控制输出；-1 表示不使用此脚（模块直接由 VCC 供电）
    int miso;   // 总线 MISO；屏不读数据，-1=不接。复用总线挂 SD 时由上层传入 SD MISO 脚。
} epd_pins_t;

typedef struct {
    epd_pins_t pins;
    spi_device_handle_t spi;
} epd_t;

/** 分配一帧 1bpp 缓冲（内部 RAM）。失败返回 NULL。 */
uint8_t *epd_fb_alloc(void);

/** 整帧填充：white=true 填白(0xFF)，false 填黑(0x00)。 */
void epd_fb_clear(uint8_t *fb, bool white);

/** 初始化引脚、SPI 总线与屏幕初始化序列。 */
esp_err_t epd_init(epd_t *epd, const epd_pins_t *pins);

/** 局刷模式初始化：仅设置边框波形（0x3C=0x80），不复位、不清 RAM 基线。
 *  须在一次基底全刷之后调用，之后进入局部刷新。 */
void epd_init_partial(const epd_t *epd);

/** 把帧缓冲整帧推送并全刷到屏幕（GC 全刷，约 3.5s，会闪烁）。
 *  参考 RAM 写全 0，等同官方 EPD_5in79_Display。 */
esp_err_t epd_display(const epd_t *epd, const uint8_t *fb);

/** 基底全刷：新图同时写入新图 RAM 与参考 RAM（0x26/0xA6），用于建立局刷基线，
 *  对应官方 EPD_5in79_Display_Base。局刷前必须先做一次。 */
esp_err_t epd_display_base(const epd_t *epd, const uint8_t *fb);

/** 全屏局部刷新：只推新图 RAM，参考 RAM 保留基线帧；波形 0x22=0xFF。
 *  残影累积快，调用方须定期回到 epd_display_base 全刷清残影。 */
esp_err_t epd_display_partial(const epd_t *epd, const uint8_t *fb);

/** 局部刷新（窗口备用路径）：只推物理行区间 [y0,y1]（含，顶部=0）的新图 RAM。
 *  y0<0 或 y0>=y1 时退化为全屏局部刷新，行为等同 epd_display_partial。
 *  注意：SSD1683 双 IC 反向映射下的窗口参考 RAM 差分一致性尚未上机验证，
 *  当前上层仍传全屏；窗口实推须先上机确认不花屏/不留残影（#123）。 */
esp_err_t epd_display_partial_win(const epd_t *epd, const uint8_t *fb, int y0, int y1);

/** D447 协作式局刷：把波形等待（约 487ms）从调用方线程里摘出来。
 *  begin 只做预充/换行/推图/发激活命令就返回，波形在面板里自己跑；
 *  调用方回到主循环继续吃按键，等到 epd_partial_busy() 变 false 再调 end 收尾
 *  （end 回写参考 RAM 基线，用的是 begin 那一刻的快照，不受随后 fb 改动影响）。
 *  单线程协作模型：begin 与 end 之间不得再发起任何其它 EPD 操作。 */
esp_err_t epd_partial_win_begin(const epd_t *epd, const uint8_t *fb, int y0, int y1);
bool      epd_partial_pending(void);
bool      epd_partial_busy(const epd_t *epd);
esp_err_t epd_partial_win_end(const epd_t *epd);
/* [D456] BUSY 真卡死时的逃生口：不等波形、不回写参考帧，仅清状态机。 */
esp_err_t epd_partial_win_abort(const epd_t *epd);

/** T194 自定义波形真差分快刷：NEW=fb、OLD=fb_prev，双平面差分后裸 0x0C 激活（轨上留轨）。
 *  调用前须已 epd_display_base 建立基线，且 fb_prev 与屏上当前帧一致；激活后内部把
 *  fb_prev 滚动为 fb。仅 EPD_FAST_DIFF 编译开关下由上层调用；OTP 路径不受影响。 */
esp_err_t epd_display_fast(const epd_t *epd, const uint8_t *fb, uint8_t *fb_prev);

/** #413 极化平衡洗屏：全屏黑↔白成对往返（快刷 ±17V，物理量对称、DC 净偏置≈0），
 *  共 rounds 轮；每半轮前询问 cancel（可 NULL），返回 true 立即中止；
 *  无论是否中断，收尾都走一次 OTP 全刷落白并重建参考帧。
 *  fb 用作黑白图源（返回时为全白），fb_prev 为快刷差分基准（随帧滚动）。
 *  返回实际完成的完整轮数。 */
int epd_wash(const epd_t *epd, uint8_t *fb, uint8_t *fb_prev, int rounds,
             bool (*cancel)(void));

/** 直接把屏幕刷清白（不经过帧缓冲）。 */
void epd_clear(const epd_t *epd);

/** 进入深度睡眠，停止功耗；下次使用需重新 epd_init。 */
void epd_sleep(const epd_t *epd);

/** 面板深睡后的重建：重配输出脚电平、硬件复位、重发完整初始化序列并补边框波形。
 *  不重做 SPI 总线注册，故可在运行时反复调用（epd_sleep 之后必须调一次）。
 *  返回 ESP_OK 表示面板已回到可刷新的初始态，调用方随后应做一次基底全刷重建基线。 */
esp_err_t epd_reinit(const epd_t *epd);

/** 快刷只读探针（T192）：测帧周期斜率与各激活字节固定成本。全程空波形画面不变，
 *  结束自动重载 bw OTP LUT 并恢复边框波形基线。仅诊断编译开关下调用。 */
void epd_fast_probe_run(const epd_t *epd);

#ifdef __cplusplus
}
#endif
