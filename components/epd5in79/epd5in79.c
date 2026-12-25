/**
 * @file epd5in79.c
 * @brief 微雪 5.79" 792x272 SPI 双 IC 墨水屏驱动（ESP-IDF 移植）。
 *
 * 时序对照 Waveshare 官方 Arduino 例程 epd5in79：
 *  - SPI 模式 0（CPOL=0/CPHA=0），MSB first，首版 2MHz；
 *  - 双 IC：M 控制器寄存器 0x24/0x26/0x44/0x45/0x4e/0x4f，S 控制器对应 +0x80
 *    （0xA4/0xA6/0xC4/0xC5/0xCE/0xCF），右半屏数据镜像排布；
 *  - 初始化序列、刷新激活命令 (0x22/0x20) 均复刻官方例程。
 *
 * 待上机实测确认点：BUSY 引脚电平极性（官方例程注释与代码相互矛盾，见 wait_busy）。
 */
#include "epd5in79.h"
#include "epd_waveform.h"

#include "driver/gpio.h"
#include "esp_check.h"
#include "esp_log.h"
#include "esp_rom_sys.h"
#include "esp_timer.h"
#include "esp_heap_caps.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include <string.h>

static const char *TAG = "epd5in79";

#define ROW_BYTES      (EPD_WIDTH / 8)            // 99 字节/行
#define HALF_BYTES     ((EPD_WIDTH + 15) / 16)    // 50 字节/半屏行（396 列向上取整）
#define EPD_LUT_WS_BYTES 227                       // LUT 0x32 负载字节数（233 表的 0..226）

/* #123-A 局刷后是否把当前帧回写参考 RAM（0x26/0xA6）滚动差分基准。
 * 标准 SSD16xx partial：BW RAM=本帧、RED RAM=上一帧，控制器据此算像素跳变；
 * 激活完成后再把本帧写回 RED RAM，作为下一轮 partial 的上一帧基准。
 * 旧版全程不碰参考 RAM，基线停在 base 那一帧，窄窗口局部激活后差分起点错位（见 PLAN §10.8 轮次 D）。
 * 1=激活后回写本帧（新模型）；0=旧行为（参考 RAM 不滚动，便于上机对比/回退）。
 * 本轮仅全屏分支回写整帧；窗口按区间回写待 #123-B 上机验证。 */
#define PARTIAL_REF_ROLLBACK 1

static uint8_t s_zero[HALF_BYTES];                // 参考图全 0 填充
/* 半屏连续拼装缓冲：fb 行宽 99B、左右半各 50B 不连续，先把一整半屏行拼进连续区，
 * 再用大块事务发出，避免 272 行 × 2 半屏共 544 次逐行 polling 事务的软件开销。
 * [D479] 由"整半屏 13600B"改为"分带 BAND_ROWS 行"，从内部 DMA RAM 回吐 ~11.9KB。
 *   分带后每次 wr_data 只有 34×50=1700B，全屏从 2 次事务变 2×8=16 次；
 *   命令字节只在第一带前发一次，后续带沿用同一 RAM 指针自增（控制器不重发 cmd）。 */
#define PUSH_BAND_ROWS 34
#define PUSH_BAND_BYTES (PUSH_BAND_ROWS * HALF_BYTES)
static uint8_t s_linebuf[PUSH_BAND_BYTES];

/* #186 180° 软件翻转已取消（2026-11-25，路线 B）：新排线方向屏正着装，上层正帧 fb 直送底层推送路径，
 * 不再经过任何中转缓冲或位反转查表。底层双 IC 镜像 / Y 反向映射保持不动。 */

/* ── 底层收发 ─────────────────────────────────────────────────────────────── */

static void wr_cmd(const epd_t *epd, uint8_t cmd)
{
    gpio_set_level(epd->pins.dc, 0);
    spi_transaction_t t = {
        .length    = 8,
        .tx_buffer = &cmd,
    };
    spi_device_polling_transmit(epd->spi, &t);
}

static void wr_data(const epd_t *epd, const uint8_t *data, int len)
{
    gpio_set_level(epd->pins.dc, 1);
    spi_transaction_t t = {
        .length    = len * 8,
        .tx_buffer = data,
    };
    spi_device_polling_transmit(epd->spi, &t);
}

/**
 * 等待空闲。按官方 Arduino 代码口径：while(busy==1) 等待，即高电平=忙，低电平=空闲。
 * （官方行内注释 "0:busy,1:idle" 与代码矛盾；上机以代码口径为准，第一版能刷出画面佐证。）
 */
static void wait_busy(const epd_t *epd)
{
    const int64_t timeout_us = 15 * 1000 * 1000;
    int64_t start = esp_timer_get_time();
    while (gpio_get_level(epd->pins.busy) == 1) {
        // 让出 CPU 给空闲任务喂看门狗，避免全刷忙等触发 IDLE 任务 WDT 告警
        vTaskDelay(pdMS_TO_TICKS(10));
        if (esp_timer_get_time() - start > timeout_us) {
            ESP_LOGW(TAG, "busy wait timeout");
            break;
        }
    }
}

/* 紧自旋忙等（探针计时用）：让出 CPU 但不拖 10ms 节拍，保证 BUSY 时长 us 级测量精度。
 * 返回忙段耗时 us；超时默认 2000ms。 */
static int64_t wait_busy_tight(const epd_t *epd, int timeout_ms)
{
    int64_t t0 = esp_timer_get_time();
    int64_t limit = (int64_t)timeout_ms * 1000;
    if (limit < 1000) limit = 1000;
    while (gpio_get_level(epd->pins.busy) == 1) {
        taskYIELD();
        if (esp_timer_get_time() - t0 > limit) {
            ESP_LOGW(TAG, "busy tight timeout");
            break;
        }
    }
    return esp_timer_get_time() - t0;
}

/* ── 快刷：轨态 / 自定义 LUT 加载 / 计时裸激活（移植 Fastwave EPD_Init.cpp，Apache-2.0） ── */

/* 模拟轨是否已上电。flag 放在驱动内：只有驱动能看到每次硬件复位；应用私有 flag 在
 * RST 脉冲后会过期，导致后续裸 0x0C 静默 no-op。HW_RESET 后须置 false。 */
static bool s_analog_on = false;

static void note_seq_rails(uint8_t seq22)
{
    if (seq22 & 0x40) s_analog_on = true;   // b6：序列自己抬轨
    if (seq22 & 0x03) s_analog_on = false;  // b1/b0：序列降轨
}

static void analog_power(const epd_t *epd, bool on)
{
    wr_cmd(epd, 0x22);
    wr_data(epd, (uint8_t[]){ on ? 0xC0 : 0x03 }, 1);
    wr_cmd(epd, 0x20);
    (void)wait_busy_tight(epd, 2000);
    s_analog_on = on;
}

/* 若 seq22 不清 b6 且轨未上，先抬轨（幂等；自管轨态的路径不付成本）。 */
static bool ensure_rails_for(const epd_t *epd, uint8_t seq22)
{
    if (!(seq22 & 0x40) && !s_analog_on) {
        analog_power(epd, true);
        return true;
    }
    return false;
}

static void wr_data8(const epd_t *epd, uint8_t dat)
{
    gpio_set_level(epd->pins.dc, 1);
    spi_transaction_t t = { .length = 8, .tx_buffer = &dat };
    spi_device_polling_transmit(epd->spi, &t);
}

/* 写 227 字节 LUT 到目标片（tgt=0x00 master，0x80 slave）。 */
static void write_lut_target(const epd_t *epd, uint8_t tgt, const uint8_t *ws227)
{
    wr_cmd(epd, (uint8_t)(0x32 | tgt));
    wr_data(epd, ws227, EPD_LUT_WS_BYTES);
}

/* 按掩码写电压 trailer；mask 位 1=EOPT 2=VGH 4=源极 8=VCOM。 */
static void write_lut_volt_mask_target(const epd_t *epd, uint8_t tgt,
                                       const uint8_t *ws233, uint8_t mask)
{
    if (mask & EPD_WV_V_EOPT) {
        wr_cmd(epd, (uint8_t)(0x3F | tgt));
        wr_data8(epd, ws233[227]);
    }
    if (mask & EPD_WV_V_VGH) {
        wr_cmd(epd, (uint8_t)(0x03 | tgt));
        wr_data8(epd, ws233[228]);
    }
    if (mask & EPD_WV_V_SRC) {
        wr_cmd(epd, (uint8_t)(0x04 | tgt));
        wr_data(epd, ws233 + 229, 3);
    }
    if (mask & EPD_WV_V_VCOM) {
        wr_cmd(epd, (uint8_t)(0x2C | tgt));
        wr_data8(epd, ws233[232]);
    }
}

/* #202 基底全刷前恢复原厂/POR 电压。fast 快刷经 0x04 写源极、0x2C 写 VCOM 为自定义值，
 * base 路径原本不复位；OTP GC 沿用快刷电压跑原厂波形，深黑点阵推不净、跨页留图标残影。
 * 取值对照官方 LUT_DATA 电压行：VSH1=0x41(15V) VSH2=0xA8(5V) VSL=0x32(-15V) VCOM=0x40。
 * 双片级联同写（主片 0x00 / 从片 0x80）。注意 tgt 必须用整型计数，单字节加 0x80 会回绕死循环。 */
static void restore_volts_otp(const epd_t *epd)
{
    static const uint8_t src[3] = { 0x41, 0xA8, 0x32 };
    const uint8_t tgts[2] = { 0x00, 0x80 };
    for (int i = 0; i < 2; i++) {
        uint8_t tgt = tgts[i];
        wr_cmd(epd, (uint8_t)(0x04 | tgt));
        wr_data(epd, src, 3);
        wr_cmd(epd, (uint8_t)(0x2C | tgt));
        wr_data8(epd, 0x40);
    }
}

/* #286 探针 A：局刷 → 全刷衔接补全刷模式初始化。
 * 官方 demo 每切一种模式先跑对应 init；局刷 0xFF 留下的模式寄存器/轨态不清，
 * 单次 0xF7 擦除段首帧没走成黑帧，变成先反白几次、定格灰噪点。
 * 复刻官方 init() 的寄存器重设段：软复位 0x12 → 0x11 entry mode → 双片 RAM
 * 窗口/指针 → 0x91。先不上硬件 reset 脉冲。0x12 后必须重设窗口/指针，否则推帧错位。 */
static void reinit_full_mode(const epd_t *epd)
{
    wr_cmd(epd, 0x12);                       // 软复位 / Power on
    wait_busy(epd);

    wr_cmd(epd, 0x11);
    wr_data(epd, (uint8_t[]){0x01}, 1);

    wr_cmd(epd, 0x44);                       // M X 窗口
    wr_data(epd, (uint8_t[]){0x00, 0x31}, 2);
    wr_cmd(epd, 0x45);                       // M Y 窗口
    wr_data(epd, (uint8_t[]){0x0F, 0x01, 0x00, 0x00}, 4);
    wr_cmd(epd, 0x4E);                       // M X 指针
    wr_data(epd, (uint8_t[]){0x00}, 1);
    wr_cmd(epd, 0x4F);                       // M Y 指针
    wr_data(epd, (uint8_t[]){0x0F, 0x01}, 2);
    wait_busy(epd);

    wr_cmd(epd, 0x91);
    wr_data(epd, (uint8_t[]){0x00}, 1);

    wr_cmd(epd, 0xC4);                       // S X 窗口（镜像）
    wr_data(epd, (uint8_t[]){0x31, 0x00}, 2);
    wr_cmd(epd, 0xC5);                       // S Y 窗口（镜像）
    wr_data(epd, (uint8_t[]){0x0F, 0x01, 0x00, 0x00}, 4);
    wr_cmd(epd, 0xCE);                       // S X 指针
    wr_data(epd, (uint8_t[]){0x31}, 1);
    wr_cmd(epd, 0xCF);                       // S Y 指针
    wr_data(epd, (uint8_t[]){0x0F, 0x01}, 2);
    wait_busy(epd);
}

/* 把 233 字节表推入面板：先开时钟（LUT 是时钟逻辑），再写主片，dual 时同写级联从片。
 * 不触发刷新。 */

/* D366：面板里当前装的是不是快刷自定义 LUT。wave_load 里那次 0x22→0x80 / 0x20
 * 会实际跑一段 ~90ms 的忙等，而连续快刷帧之间没人动过 LUT，重装纯属白付。
 * 任何会回到原厂 LUT 的路径（局刷/全刷/清屏/复位/睡眠/探针）都必须置 false。 */
static bool s_fast_lut_on = false;

/* 回到原厂 LUT。所有原本只清 s_fast_lut_on 的路径都改调它。 */
static void custom_lut_off(void)
{
    s_fast_lut_on = 0;
}

static void wave_load(const epd_t *epd, const uint8_t *ws233, bool dual, uint8_t volt_mask)
{
    wr_cmd(epd, 0x22);
    wr_data(epd, (uint8_t[]){0x80}, 1);
    wr_cmd(epd, 0x20);
    (void)wait_busy_tight(epd, 2000);
    esp_rom_delay_us(2 * 1000);

    write_lut_target(epd, 0x00, ws233);
    if (volt_mask) write_lut_volt_mask_target(epd, 0x00, ws233, volt_mask);
    if (dual) {
        write_lut_target(epd, 0x80, ws233);
        if (volt_mask) write_lut_volt_mask_target(epd, 0x80, ws233, volt_mask);
    }
}

/* 裸激活计时：不写 0x21，隔离序列字节本身。*busy_us_out 出忙段耗时；返回端到端 us。 */
static uint32_t update_seq_plain_timed(const epd_t *epd, uint8_t seq22, uint32_t *busy_us_out)
{
    (void)ensure_rails_for(epd, seq22);
    int64_t t0 = esp_timer_get_time();
    wr_cmd(epd, 0x22);
    wr_data(epd, (uint8_t[]){seq22}, 1);
    wr_cmd(epd, 0x20);
    int64_t busy = wait_busy_tight(epd, 8000);
    note_seq_rails(seq22);
    int64_t total = esp_timer_get_time() - t0;
    if (busy_us_out) *busy_us_out = (uint32_t)busy;
    return (uint32_t)total;
}

static void hw_reset(const epd_t *epd)
{
    // 官方时序：先拉高 200ms → 拉低 1ms → 拉高 200ms
    gpio_set_level(epd->pins.rst, 1);
    esp_rom_delay_us(200 * 1000);
    gpio_set_level(epd->pins.rst, 0);
    esp_rom_delay_us(1 * 1000);
    gpio_set_level(epd->pins.rst, 1);
    esp_rom_delay_us(200 * 1000);
    // 硬件复位会掉模拟轨，缓存 flag 必须随之复位（唯一复位/init 入口）。
    s_analog_on = false;
    custom_lut_off();
}

/* ── 帧缓冲 ───────────────────────────────────────────────────────────────── */

uint8_t *epd_fb_alloc(void)
{
    /* DMA 可访问的内部 RAM（S3 GDMA 不宜走 PSRAM），4B 对齐满足描述符要求。 */
    return (uint8_t *)heap_caps_aligned_alloc(4, EPD_FB_BYTES,
                                             MALLOC_CAP_DMA | MALLOC_CAP_INTERNAL);
}

void epd_fb_clear(uint8_t *fb, bool white)
{
    if (!fb) return;
    memset(fb, white ? 0xFF : 0x00, EPD_FB_BYTES);
}

/* ── 初始化 ───────────────────────────────────────────────────────────────── */

static esp_err_t epd_panel_init_seq(const epd_t *epd);

esp_err_t epd_init(epd_t *epd, const epd_pins_t *pins)
{
    if (!epd || !pins) return ESP_ERR_INVALID_ARG;
    epd->pins = *pins;

    // 普通 GPIO：DC / RST / PWR 输出，BUSY 输入。
    gpio_config_t out_cfg = {
        .pin_bit_mask = (1ULL << pins->dc) | (1ULL << pins->rst) |
                        (pins->pwr >= 0 ? (1ULL << pins->pwr) : 0),
        .mode = GPIO_MODE_OUTPUT,
    };
    ESP_RETURN_ON_ERROR(gpio_config(&out_cfg), TAG, "gpio out config");

    gpio_config_t in_cfg = {
        .pin_bit_mask = (1ULL << pins->busy),
        .mode = GPIO_MODE_INPUT,
    };
    ESP_RETURN_ON_ERROR(gpio_config(&in_cfg), TAG, "gpio busy config");

    // 电源使能（若接了 PWR 脚）。
    if (pins->pwr >= 0) {
        gpio_set_level(pins->pwr, 1);
        esp_rom_delay_us(10 * 1000);
    }

    // SPI 总线：无 MISO。实测开 GDMA 对 push 耗时无改善（瓶颈在 SPI 时钟与逐行事务次数），
    // 且会把帧缓冲占用内部 RAM，故保持 DMA 关闭。
    spi_bus_config_t bus = {
        .miso_io_num     = (pins->miso >= 0) ? pins->miso : -1,
        .mosi_io_num     = pins->mosi,
        .sclk_io_num     = pins->sck,
        .quadwp_io_num   = -1,
        .quadhd_io_num   = -1,
        .max_transfer_sz = EPD_FB_BYTES,
    };
    /* 开 GDMA：非 DMA(CPU/FIFO) 单次事务上限仅 64B，无法做半屏大块合并；DMA 单次上限 32KB，
     * 可把一整半屏拼成一次事务发出。tx 缓冲(s_linebuf 静态 / fb)须在内部可 DMA RAM。 */
    ESP_RETURN_ON_ERROR(spi_bus_initialize(SPI3_HOST, &bus, SPI_DMA_CH_AUTO),
                        TAG, "spi bus init");

    spi_device_interface_config_t dev = {
        /* D366：8MHz → 20MHz。上屏帧要推 NEW/OLD 两整帧（2×6800 B），8MHz 下光这一项
           就 57ms；20MHz 理论上降到 ~23ms。面板 UC8279 级控制器 20MHz 属常规范围，
           若出现花屏/错行再退回 16 或 12MHz。 */
        .clock_speed_hz = 20 * 1000 * 1000,
        .mode           = 0,
        .spics_io_num   = pins->cs,
        .queue_size    = 1,
    };
    ESP_RETURN_ON_ERROR(spi_bus_add_device(SPI3_HOST, &dev, &epd->spi),
                        TAG, "spi add device");

    return epd_panel_init_seq(epd);
}

/* 复位 + 官方初始化序列。D378：epd_init 只在开机跑一次，原来整段内联在这里；
   现在抽出来给 epd_reinit 复用——待机里面板会被 epd_sleep 送进 deep sleep，
   唤醒后必须重新复位 + 重发 init，否则面板内部 DC-DC 与寄存器全丢。 */
static esp_err_t epd_panel_init_seq(const epd_t *epd)
{
    // ── 屏幕初始化序列（复刻官方 Init()）───────────────────────────────────
    hw_reset(epd);
    wait_busy(epd);

    wr_cmd(epd, 0x12);                       // 软复位 / Power on
    wait_busy(epd);

    wr_cmd(epd, 0x11);
    wr_data(epd, (uint8_t[]){0x01}, 1);

    // M 控制器：RAM X/Y 地址窗口与指针
    wr_cmd(epd, 0x44);                       // X 起始/结束
    wr_data(epd, (uint8_t[]){0x00, 0x31}, 2);
    wr_cmd(epd, 0x45);                       // Y 起始/结束
    wr_data(epd, (uint8_t[]){0x0F, 0x01, 0x00, 0x00}, 4);
    wr_cmd(epd, 0x4E);                       // X 指针
    wr_data(epd, (uint8_t[]){0x00}, 1);
    wr_cmd(epd, 0x4F);                       // Y 指针
    wr_data(epd, (uint8_t[]){0x0F, 0x01}, 2);
    wait_busy(epd);

    wr_cmd(epd, 0x91);
    wr_data(epd, (uint8_t[]){0x00}, 1);

    // S 控制器（寄存器 = M + 0x80）
    wr_cmd(epd, 0xC4);                       // X 起始/结束
    wr_data(epd, (uint8_t[]){0x31, 0x00}, 2);
    wr_cmd(epd, 0xC5);                       // Y 起始/结束
    wr_data(epd, (uint8_t[]){0x0F, 0x01, 0x00, 0x00}, 4);
    wr_cmd(epd, 0xCE);                       // X 指针
    wr_data(epd, (uint8_t[]){0x31}, 1);
    wr_cmd(epd, 0xCF);                       // Y 指针
    wr_data(epd, (uint8_t[]){0x0F, 0x01}, 2);
    wait_busy(epd);

    ESP_LOGI(TAG, "panel init ok %dx%d", EPD_WIDTH, EPD_HEIGHT);
    return ESP_OK;
}

/* D378：面板深睡后的重建入口。只重做引脚电平 + 复位 + init 序列 + 边框波形，
   不碰 SPI 总线与设备注册（spi_bus_initialize 二次调用会直接报 INVALID_STATE）。 */
esp_err_t epd_reinit(const epd_t *epd)
{
    if (!epd) return ESP_ERR_INVALID_ARG;

    /* light sleep 期间这些脚被 gpio_hold 过，撤 hold 后模式还是输出，这里再确认一遍。 */
    gpio_config_t out_cfg = {
        .pin_bit_mask = (1ULL << epd->pins.dc) | (1ULL << epd->pins.rst) |
                        (epd->pins.pwr >= 0 ? (1ULL << epd->pins.pwr) : 0),
        .mode = GPIO_MODE_OUTPUT,
    };
    ESP_RETURN_ON_ERROR(gpio_config(&out_cfg), TAG, "reinit gpio out");
    if (epd->pins.pwr >= 0) {
        gpio_set_level(epd->pins.pwr, 1);
        esp_rom_delay_us(10 * 1000);
    }

    ESP_LOGI(TAG, "reinit after panel sleep");
    ESP_RETURN_ON_ERROR(epd_panel_init_seq(epd), TAG, "reinit seq");
    epd_init_partial(epd);   // init 序列不含边框波形，局刷前必须补 0x3C=0x80
    return ESP_OK;
}

/* ── 推屏 ───────────────────────────────────────────────────────────────── */

/** 激活刷新。mode 对应 0x22 Display Update Control：
 *  0xF7 全刷 GC；0xFF 局刷（OTP 波形）；0xC0 仅开时钟/模拟（局刷预充）。 */
static void activate(const epd_t *epd, uint8_t mode)
{
    wr_cmd(epd, 0x22);
    wr_data(epd, (uint8_t[]){mode}, 1);
    wr_cmd(epd, 0x20);                       // 激活刷新序列
    esp_rom_delay_us(2 * 1000);              // 官方要求 0x20 后至少 200us；给 2ms，其后 wait_busy 兜底等空闲
    wait_busy(epd);
    note_seq_rails(mode);                    // 同步内部轨态：b6=1 抬轨 / b1b0=1 降轨
}

/** 推 [y0,y1] 行区间：左半 cmd_l 正向、右半 cmd_r 镜像，各拼进连续缓冲后一次大块事务发出。
 *  [D479] 缓冲只有 PUSH_BAND_ROWS 行，按带循环：命令只发一次，数据分带续写，
 *  控制器 RAM 指针自增，等效于原来的一次大事务。 */
static void push_merged(const epd_t *epd, const uint8_t *fb, int y0, int y1,
                        uint8_t cmd_l, uint8_t cmd_r)
{
    /* 左半：每行取 fb 的 50B 正向前段。 */
    wr_cmd(epd, cmd_l);
    for (int base = y0; base <= y1; base += PUSH_BAND_ROWS) {
        int rows = y1 - base + 1;
        if (rows > PUSH_BAND_ROWS) rows = PUSH_BAND_ROWS;
        for (int i = 0; i < rows; i++)
            memcpy(s_linebuf + i * HALF_BYTES,
                   fb + (base + i) * ROW_BYTES, HALF_BYTES);
        wr_data(epd, s_linebuf, rows * HALF_BYTES);
    }

    /* 右半：每行取 fb 行尾 50B（S 控制器镜像取数）。 */
    wr_cmd(epd, cmd_r);
    for (int base = y0; base <= y1; base += PUSH_BAND_ROWS) {
        int rows = y1 - base + 1;
        if (rows > PUSH_BAND_ROWS) rows = PUSH_BAND_ROWS;
        for (int i = 0; i < rows; i++)
            memcpy(s_linebuf + i * HALF_BYTES,
                   fb + (base + i) * ROW_BYTES + (HALF_BYTES - 1), HALF_BYTES);
        wr_data(epd, s_linebuf, rows * HALF_BYTES);
    }
}

/** 推新图 RAM：M 左半 0x24 正向；S 右半 0xA4 镜像取数。 */
static void push_new_image(const epd_t *epd, const uint8_t *fb)
{
    push_merged(epd, fb, 0, EPD_HEIGHT - 1, 0x24, 0xA4);
}

/** 推参考图 RAM：ref=NULL 送全 0；否则把同一帧镜像写入 0x26/0xA6（基底刷新用）。 */
static void push_ref_image(const epd_t *epd, const uint8_t *fb)
{
    if (!fb) {
        /* [D479] 全 0 参考帧也分带：只 memset 一带来回发，不再一次性铺满 13600B。 */
        memset(s_linebuf, 0, PUSH_BAND_BYTES);
        wr_cmd(epd, 0x26);
        for (int base = 0; base < EPD_HEIGHT; base += PUSH_BAND_ROWS) {
            int rows = EPD_HEIGHT - base;
            if (rows > PUSH_BAND_ROWS) rows = PUSH_BAND_ROWS;
            wr_data(epd, s_linebuf, rows * HALF_BYTES);
        }
        wr_cmd(epd, 0xA6);
        for (int base = 0; base < EPD_HEIGHT; base += PUSH_BAND_ROWS) {
            int rows = EPD_HEIGHT - base;
            if (rows > PUSH_BAND_ROWS) rows = PUSH_BAND_ROWS;
            wr_data(epd, s_linebuf, rows * HALF_BYTES);
        }
        return;
    }
    push_merged(epd, fb, 0, EPD_HEIGHT - 1, 0x26, 0xA6);
}

esp_err_t epd_display(const epd_t *epd, const uint8_t *fb)
{
    if (!epd || !fb) return ESP_ERR_INVALID_ARG;
    custom_lut_off();
    push_new_image(epd, fb);
    push_ref_image(epd, NULL);
    activate(epd, 0xF7);
    return ESP_OK;
}

esp_err_t epd_display_base(const epd_t *epd, const uint8_t *fb)
{
    if (!epd || !fb) return ESP_ERR_INVALID_ARG;
    custom_lut_off();
    // #286 探针 A：局刷累积态切全刷前，补全刷模式复位与寄存器重设（见 reinit_full_mode）。
    reinit_full_mode(epd);
    // #202 先把快刷改过的源极/VCOM 恢复原厂默认，OTP GC 才按基准电压清墨。
    restore_volts_otp(epd);
    int64_t tc = esp_timer_get_time();
    // 目标帧 GC（参考 RAM 全 0），把正文/界面上屏。
    push_new_image(epd, fb);
    push_ref_image(epd, NULL);
    int64_t t2 = esp_timer_get_time();
    activate(epd, 0xF7);
    int64_t t3 = esp_timer_get_time();
    // 把当前帧存入参考 RAM 作为后续局刷基线，只写 RAM、不激活刷新。
    push_ref_image(epd, fb);
    int64_t t4 = esp_timer_get_time();
    ESP_LOGI(TAG, "base: pushNew %lldms wave %lldms pushRef %lldms",
             (t2 - tc) / 1000, (t3 - t2) / 1000, (t4 - t3) / 1000);
    return ESP_OK;
}

void epd_init_partial(const epd_t *epd)
{
    if (!epd) return;
    wr_cmd(epd, 0x3C);                       // BorderWavefrom
    wr_data(epd, (uint8_t[]){0x80}, 1);
}

/* D458 实验开关：跳过 partial_prepare 里的 0xC0 预抬轨（Enable clock + Enable Analog）。
 * 依据：每帧实测 prepare 95~97ms，其中 ~85ms 是 0xC0 之后等 BUSY 释放的模拟上电斜坡；
 * 而紧随其后的 activate(0xFF) 自身 b6 就带抬轨、b7 带时钟，理论上这段是重复的。
 * 0 = 回到 D457 原行为；1 = 实验（省 ~85ms/帧，占 OTP 帧预算约 14%）。
 * 判据：/diag 里 `partial: prepare` 应从 95ms 掉到 ~1ms；随后目检上屏是否正确、有无残影加重。 */
#define PARTIAL_PRESTAGE_SKIP 1

/** 局刷预充：Enable clock + Enable Analog，再设数据模式/局部写。 */
static void partial_prepare(const epd_t *epd)
{
    /* D457：0x3C 边框波形每帧重校。epd_display_base() 起手 reinit_full_mode() 会发 0x12
     * 软复位，把 0x3C 打回上电默认；而 epd_init_partial() 原先只在开机（main）与深睡唤醒
     * （epd_reinit）各调一次，于是开机首帧全刷之后的所有 OTP 局刷都在默认边框波形下跑。
     * 两条局刷入口（display_partial / win_begin）都经过本函数，放这里全覆盖、成本 2 字节。 */
    epd_init_partial(epd);

#if PARTIAL_PRESTAGE_SKIP
    /* D458 实验：整段不发。轨与时钟交给紧随其后的 activate(0xFF)——它 b7 开时钟、b6 抬轨。
     * 首次调用打印一次，便于 /diag 取证这次刷的是哪版行为。 */
    static bool s_skip_logged = false;
    if (!s_skip_logged) {
        s_skip_logged = true;
        ESP_LOGW(TAG, "D458 EXP: skip 0xC0 prestage, rails from activate(0xFF) b6/b7");
    }
#else
    wr_cmd(epd, 0x22);
    wr_data(epd, (uint8_t[]){0xC0}, 1);
    wr_cmd(epd, 0x20);
    wait_busy(epd);
    note_seq_rails(0xC0);
#endif

    wr_cmd(epd, 0x11);
    wr_data(epd, (uint8_t[]){0x01}, 1);
    wr_cmd(epd, 0x91);
    wr_data(epd, (uint8_t[]){0x00}, 1);
}

/** 设局部 RAM 窗口：X 全屏，物理 Y 区间 [y0,y1]（含，顶部=0）。左右 IC 镜像。
 *
 *  本屏 entry mode 0x11=0x01：X 递增、Y 递减（见 SSD1683 手册 8.2）；
 *  且 RAM 行地址与物理行反向映射：RAM r ↔ 物理 (HEIGHT-1-r)。
 *  全屏 init 0x4F=271 起始、计数器递减，fb 第 0 行先入 RAM271 并落在物理顶部，
 *  佐证该反向映射成立。因此物理脏行 [y0,y1] 换算到 RAM：
 *    YSA(起始大) = HEIGHT-1-y0，YEA(结束小) = HEIGHT-1-y1，0x4F/0xCF = YSA。 */
static void set_ptr_y(const epd_t *epd, int y0)
{
    int ram_top = (EPD_HEIGHT - 1) - y0;
    uint8_t rt_l = (uint8_t)(ram_top & 0xFF), rt_h = (uint8_t)(ram_top >> 8);
    wr_cmd(epd, 0x4E);                       // M X 指针
    wr_data(epd, (uint8_t[]){0x00}, 1);
    wr_cmd(epd, 0x4F);                       // M Y 指针 = YSA
    wr_data(epd, (uint8_t[]){rt_l, rt_h}, 2);
    wr_cmd(epd, 0xCE);                       // S X 指针
    wr_data(epd, (uint8_t[]){0x31}, 1);
    wr_cmd(epd, 0xCF);                       // S Y 指针 = YSA
    wr_data(epd, (uint8_t[]){rt_l, rt_h}, 2);
}

static void set_window_y(const epd_t *epd, int y0, int y1)
{
    int ram_top = (EPD_HEIGHT - 1) - y0;
    int ram_bot = (EPD_HEIGHT - 1) - y1;
    uint8_t rt_l = (uint8_t)(ram_top & 0xFF), rt_h = (uint8_t)(ram_top >> 8);
    uint8_t rb_l = (uint8_t)(ram_bot & 0xFF), rb_h = (uint8_t)(ram_bot >> 8);

    wr_cmd(epd, 0x44);                       // M X 全屏
    wr_data(epd, (uint8_t[]){0x00, 0x31}, 2);
    wr_cmd(epd, 0x45);                       // M Y 窗口（YSA, YEA）
    wr_data(epd, (uint8_t[]){rt_l, rt_h, rb_l, rb_h}, 4);
    wr_cmd(epd, 0xC4);                       // S X 全屏（镜像）
    wr_data(epd, (uint8_t[]){0x31, 0x00}, 2);
    wr_cmd(epd, 0xC5);                       // S Y 窗口（YSA, YEA）
    wr_data(epd, (uint8_t[]){rt_l, rt_h, rb_l, rb_h}, 4);
    set_ptr_y(epd, y0);
}

/** 推脏行区间 [y0,y1] 的新图 RAM（左半正向、右半镜像），走合并事务。 */
static void push_rows(const epd_t *epd, const uint8_t *fb, int y0, int y1)
{
    push_merged(epd, fb, y0, y1, 0x24, 0xA4);
}

esp_err_t epd_display_partial_win(const epd_t *epd, const uint8_t *fb, int y0, int y1)
{
    if (!epd || !fb) return ESP_ERR_INVALID_ARG;
    custom_lut_off();   /* 局刷走原厂 LUT，快刷自定义表作废 */
    /* #202 同源防护：base 会恢复原厂源极/VCOM，局刷原先不恢复。D 版当前 EPD_FAST_DIFF=0、
       电压停在 POR，本调用是幂等空转（约 12 字节 SPI）；一旦把快刷开关改回 1，
       这里能立刻避免「原厂 LUT 跑 ±17V 超压」的 #202 老问题。 */
    restore_volts_otp(epd);
    int64_t t0 = esp_timer_get_time();
    partial_prepare(epd);
    int64_t t1 = esp_timer_get_time();
    bool full = (y0 < 0 || y1 < 0 || y0 >= y1);
    int ry0 = full ? 0 : y0;
    int ry1 = full ? EPD_HEIGHT - 1 : y1;
    set_window_y(epd, ry0, ry1);
    push_rows(epd, fb, ry0, ry1);
    int64_t t2 = esp_timer_get_time();
    activate(epd, 0xFF);
    int64_t t3 = esp_timer_get_time();
#if PARTIAL_REF_ROLLBACK
    /* #123-B 模型②：参考 RAM 始终整帧回写为本帧（下一轮上一帧基准），不按窗口分区滚动，
     * 规避窗口外 RED 陈旧导致的差分错位。回写前先把 RAM 窗口/指针复位全屏，避免沿用上面对局
     * 窗口把整帧数据写错位；只写 RAM、不激活刷新。 */
    set_window_y(epd, 0, EPD_HEIGHT - 1);
    push_ref_image(epd, fb);
#endif
    int64_t t4 = esp_timer_get_time();
    ESP_LOGI(TAG, "partial: prepare %lldms push %lldms wave %lldms ref %lldms%s",
             (t1 - t0) / 1000, (t2 - t1) / 1000, (t3 - t2) / 1000,
             (t4 - t3) / 1000, full ? "" : " [window]");
    return ESP_OK;
}

esp_err_t epd_display_partial(const epd_t *epd, const uint8_t *fb)
{
    return epd_display_partial_win(epd, fb, -1, -1);
}

/* ── D447 协作式局刷：把 487ms 波形等待从主循环里摘出来 ─────────────────────
 * 原 epd_display_partial_win 一次调用里最后那段 wait_busy 是波形本身（约 487ms），
 * 期间主循环完全停摆：用户这时按的键全部排在队列里，波形走完才被处理，表现出来
 * 就是"按两下才动、图标跳两格"。
 * 拆成 begin / busy / end 三段后，波形照跑，主循环回到 led 循环里继续吃按键、
 * 继续刷 OLED，等 busy 落下来再收尾（回写参考 RAM 基线）。单线程协作，不起任务、
 * 不抢 SPI3，和 SD 卡不会有并发问题。
 * begin 时把本帧整帧快照到 PSRAM：波形期间 fb 会被上层继续画新内容，而参考 RAM
 * 必须回写"屏上正在显示的那一帧"，不能用被改过的 fb。 */

static bool     s_part_on   = false;
static bool     s_part_full = false;
static int64_t  s_part_t0, s_part_t1, s_part_t2;
static uint8_t *s_part_snap = NULL;

bool epd_partial_pending(void)
{
    return s_part_on;
}

bool epd_partial_busy(const epd_t *epd)
{
    if (!s_part_on || !epd) return false;
    return gpio_get_level(epd->pins.busy) == 1;
}

esp_err_t epd_partial_win_begin(const epd_t *epd, const uint8_t *fb, int y0, int y1)
{
    if (!epd || !fb) return ESP_ERR_INVALID_ARG;
    if (s_part_on) {                       /* 上一帧没收尾：先补完，保证状态机单线 */
        epd_partial_win_end(epd);
    }
    if (!s_part_snap) {
        s_part_snap = (uint8_t *)heap_caps_malloc(EPD_FB_BYTES, MALLOC_CAP_SPIRAM);
        if (!s_part_snap) {                /* PSRAM 拿不到就老实退回阻塞路径 */
            ESP_LOGW(TAG, "coop partial: no PSRAM for snapshot, fall back to blocking");
            return epd_display_partial_win(epd, fb, y0, y1);
        }
    }

    custom_lut_off();
    restore_volts_otp(epd);
    int64_t t0 = esp_timer_get_time();
    partial_prepare(epd);
    int64_t t1 = esp_timer_get_time();

    bool full = (y0 < 0 || y1 < 0 || y0 >= y1);
    int ry0 = full ? 0 : y0;
    int ry1 = full ? EPD_HEIGHT - 1 : y1;
    set_window_y(epd, ry0, ry1);
    push_rows(epd, fb, ry0, ry1);
    memcpy(s_part_snap, fb, EPD_FB_BYTES);
    int64_t t2 = esp_timer_get_time();

    /* 只发激活命令，不等波形：0xFF = 原厂黑白局刷序列。 */
    wr_cmd(epd, 0x22);
    wr_data(epd, (uint8_t[]){0xFF}, 1);
    wr_cmd(epd, 0x20);
    esp_rom_delay_us(2 * 1000);
    note_seq_rails(0xFF);

    s_part_on   = true;
    s_part_full = full;
    s_part_t0 = t0; s_part_t1 = t1; s_part_t2 = t2;
    return ESP_OK;
}

esp_err_t epd_partial_win_end(const epd_t *epd)
{
    if (!s_part_on || !epd) return ESP_OK;
    int64_t t3 = esp_timer_get_time();
    int64_t wave = wait_busy_tight(epd, 8000);
    (void)wave;
    /* D448：8s 是 wait_busy_tight 的上限，真打满说明波形没走完（面板/时序异常）。
       这里只留证据，不改状态机——残留的参考帧仍按 begin 快照回写，基线不断。 */
    if (wave >= 8000000) {
        ESP_LOGW(TAG, "partial: wave timeout >=8s, panel busy stuck (ref still written from snapshot)");
    }
    int64_t t4 = esp_timer_get_time();
#if PARTIAL_REF_ROLLBACK
    set_window_y(epd, 0, EPD_HEIGHT - 1);
    push_ref_image(epd, s_part_snap);
#endif
    int64_t t5 = esp_timer_get_time();
    ESP_LOGI(TAG, "partial: prepare %lldms push %lldms wave %lldms ref %lldms%s [coop]",
             (s_part_t1 - s_part_t0) / 1000, (s_part_t2 - s_part_t1) / 1000,
             (t4 - t3) / 1000, (t5 - t4) / 1000,
             s_part_full ? "" : " [window]");
    s_part_on = false;
    return ESP_OK;
}

/* [D456] 强制丢弃上一帧局刷（只在 BUSY 真卡死时用）：
   正常的 win_end 要 wait_busy_tight(8000)，卡死时上层等 3s 超时后放它进来还会再堵 8s；
   这条路连参考帧都不回写——面板本身已经不按波形走，写进参考 RAM 只会把脏帧固化成基线。 */
esp_err_t epd_partial_win_abort(const epd_t *epd)
{
    (void)epd;
    if (!s_part_on) return ESP_OK;
    ESP_LOGW(TAG, "coop partial: abort (BUSY stuck), skip wait & ref write");
    s_part_on   = false;
    s_part_full = false;
    return ESP_OK;
}

/* ── T194 自定义波形真差分快刷（移植 Fastwave，Apache-2.0） ─────────────────── */

static uint8_t s_fast_ws[EPD_WAVE_BYTES];
static bool s_fast_ready = false;

esp_err_t epd_display_fast(const epd_t *epd, const uint8_t *fb, uint8_t *fb_prev)
{
    if (!epd || !fb || !fb_prev) return ESP_ERR_INVALID_ARG;

    int64_t t0 = esp_timer_get_time();

    /* 1. 首帧在 RAM 拼默认 drive10 波形表；只在面板里不是快刷 LUT 时才重装
       （连续快刷帧之间没人动过 LUT，重装要白等 ~90ms）。 */
    if (!s_fast_ready) {
        epd_wave_params_t wp;
        epd_wave_defaults(&wp);
        epd_wave_build(s_fast_ws, &wp);
        s_fast_ready = true;
    }
    if (!s_fast_lut_on) {
        wave_load(epd, s_fast_ws, true, EPD_WV_V_VCOM | EPD_WV_V_SRC);
        s_fast_lut_on = true;
    }
    /* 裸 0x0C 不自抬轨：轨下先 0xC0 抬一次，后续帧留轨上。 */
    (void)ensure_rails_for(epd, 0x0C);
    int64_t t1 = esp_timer_get_time();

    /* 2. 双平面差分：NEW=当前帧，OLD=上一帧；推送几何沿用本机现有 mirror 路径。 */
    push_new_image(epd, fb);
    push_ref_image(epd, fb_prev);
    int64_t t2 = esp_timer_get_time();

    /* 3. cascade-friendly display option，裸 DISPLAY（b3 bw + b2 display，留轨上）。 */
    wr_cmd(epd, 0x21);
    wr_data(epd, (uint8_t[]){0x00, 0x10}, 2);
    int64_t t3 = esp_timer_get_time();
    wr_cmd(epd, 0x22);
    wr_data(epd, (uint8_t[]){0x0C}, 1);
    wr_cmd(epd, 0x20);
    (void)wait_busy_tight(epd, 8000);
    note_seq_rails(0x0C);
    int64_t t4 = esp_timer_get_time();

    /* 4. 滚动差分基准：fb_prev ← fb，下一帧以上一帧为 OLD。 */
    memcpy(fb_prev, fb, EPD_FB_BYTES);

    ESP_LOGI(TAG, "fast: load %lldms spi %lldms prep %lldms wave %lldms",
             (t1 - t0) / 1000, (t2 - t1) / 1000, (t3 - t2) / 1000, (t4 - t3) / 1000);
    return ESP_OK;
}

void epd_clear(const epd_t *epd)
{
    if (!epd) return;
    custom_lut_off();
    const int total = HALF_BYTES * EPD_HEIGHT;   // 13600

    wr_cmd(epd, 0x24);
    for (int i = 0; i < total; i++) wr_data(epd, (uint8_t[]){0xFF}, 1);
    wr_cmd(epd, 0x26);
    for (int i = 0; i < total; i++) wr_data(epd, s_zero, 1);

    wr_cmd(epd, 0xA4);
    for (int i = 0; i < total; i++) wr_data(epd, (uint8_t[]){0xFF}, 1);
    wr_cmd(epd, 0xA6);
    for (int i = 0; i < total; i++) wr_data(epd, s_zero, 1);

    activate(epd, 0xF7);
}

void epd_sleep(const epd_t *epd)
{
    if (!epd) return;
    custom_lut_off();
    wr_cmd(epd, 0x10);
    wr_data(epd, (uint8_t[]){0x01}, 1);
}

/* ── 只读探针（T192）：测帧周期斜率与激活字节固定成本，不改现有显示路径 ────────── */

static uint8_t s_probe_ws[EPD_WAVE_BYTES];

/* calib：全 VSS 空波形，扫 FR 码 × tp 帧数。busy = 帧数×帧周期 + 固定成本；
 * 跨 31 帧跨度求斜率得 us/frame，截距得每更新固定开销。画面不变（零电场）。 */
static void probe_calib(const epd_t *epd)
{
    custom_lut_off();   /* 探针会装空波形，快刷 LUT 作废 */
    static const uint8_t kFr[] = {0x01, 0x02, 0x03, 0x04, 0x05, 0x09, 0x0A, 0x0B, 0x0C};
    static const uint8_t kTp[] = {1, 2, 4, 8, 16, 32};
    ESP_LOGI(TAG, "CALIB seq=0x0C all-VSS waveform, glass must NOT change");
    ESP_LOGI(TAG, "  fr     rate     tp1   tp2   tp4   tp8  tp16  tp32  us/frame  fixed_ms");

    for (uint8_t i = 0; i < sizeof(kFr); i++) {
        uint32_t us[6];
        for (uint8_t j = 0; j < sizeof(kTp); j++) {
            epd_wave_build_null(s_probe_ws, kTp[j], kFr[i]);
            wave_load(epd, s_probe_ws, true, EPD_WV_V_NONE);
            uint32_t busy = 0;
            (void)update_seq_plain_timed(epd, 0x0C, &busy);
            us[j] = busy;
            vTaskDelay(pdMS_TO_TICKS(20));
        }
        int32_t slope = (int32_t)(us[5] - us[0]) / (int32_t)(kTp[5] - kTp[0]);
        int32_t fixed = (int32_t)us[0] - slope * (int32_t)kTp[0];
        ESP_LOGI(TAG, "  0x%02X  %-9s %5lu %5lu %5lu %5lu %5lu %5lu %9ld  %8.1f",
                 (unsigned)kFr[i], epd_wave_fr_name(kFr[i]),
                 (unsigned long)(us[0] / 1000), (unsigned long)(us[1] / 1000),
                 (unsigned long)(us[2] / 1000), (unsigned long)(us[3] / 1000),
                 (unsigned long)(us[4] / 1000), (unsigned long)(us[5] / 1000),
                 (long)slope, (double)fixed / 1000.0);
    }
    ESP_LOGI(TAG, "CALIB done. 若 us/frame 随 fr 走平，说明 byte224 未被采纳，帧周期由门扫描固定。");
}

/* seqscan：同一空波形(125Hz)，只换激活字节，各行之差即各电源序列的固定成本。 */
static void probe_seqscan(const epd_t *epd)
{
    custom_lut_off();
    static const uint8_t kSeq[] = {0xCF, 0xDC, 0xCC, 0x8C, 0x0C};
    static const char *kWhat[] = {
        "ramp up+display+ramp down (documented b/w display)",
        "ramp up+load temp+display, rails LEFT UP (vendor partial)",
        "ramp up+display, rails left up",
        "clock only+display (needs rails already up)",
        "display only (needs clock+rails already up)",
    };
    ESP_LOGI(TAG, "SEQSCAN null waveform @125Hz, glass must NOT change");
    ESP_LOGI(TAG, "  seq   tp1(ms) tp32(ms) us/frame  fixed_ms  meaning");

    for (uint8_t i = 0; i < sizeof(kSeq); i++) {
        uint32_t a = 0, b = 0;
        epd_wave_build_null(s_probe_ws, 1, 0x05);
        wave_load(epd, s_probe_ws, true, EPD_WV_V_NONE);
        (void)update_seq_plain_timed(epd, kSeq[i], &a);
        vTaskDelay(pdMS_TO_TICKS(20));

        epd_wave_build_null(s_probe_ws, 32, 0x05);
        wave_load(epd, s_probe_ws, true, EPD_WV_V_NONE);
        (void)update_seq_plain_timed(epd, kSeq[i], &b);
        vTaskDelay(pdMS_TO_TICKS(20));

        int32_t slope = (int32_t)(b - a) / 31;
        int32_t fixed = (int32_t)a - slope;
        ESP_LOGI(TAG, "  0x%02X  %6lu  %6lu  %9ld  %8.1f  %s",
                 (unsigned)kSeq[i], (unsigned long)(a / 1000), (unsigned long)(b / 1000),
                 (long)slope, (double)fixed / 1000.0, kWhat[i]);
    }
    ESP_LOGI(TAG, "SEQSCAN done — 最便宜的一行即本面板每帧可达的地板成本。");
}

/* 探针结束：重载 bw OTP LUT（0x99）清掉自定义波形，边框波形回到现有 partial 口径。 */
static void probe_restore_otp(const epd_t *epd)
{
    wr_cmd(epd, 0x22);
    wr_data(epd, (uint8_t[]){0x99}, 1);
    wr_cmd(epd, 0x20);
    (void)wait_busy_tight(epd, 2000);
    note_seq_rails(0x99);

    wr_cmd(epd, 0x3C);
    wr_data(epd, (uint8_t[]){0x80}, 1);
}

void epd_fast_probe_run(const epd_t *epd)
{
    if (!epd) return;
    ESP_LOGI(TAG, "=== FAST PROBE START (calib + seqscan) ===");
    probe_calib(epd);
    probe_seqscan(epd);
    probe_restore_otp(epd);
    ESP_LOGI(TAG, "=== FAST PROBE DONE, OTP baseline restored ===");
}

/* ── #413 极化平衡洗屏 ──────────────────────────────────────────────────────
 * 快刷（drive12 短波形）逐帧只走部分跃迁相，长期只打黑或只打白会留下不对称的
 * 离子分布（DC 偏置），表现为灰底/残影。洗屏用全屏黑↔白往返把两极都走完整，
 * 把偏置拉回对称；结尾再用厂商 OTP 全刷（0xF7，官方 ±15V 全序列）落白，
 * 使"白"真正立住并重写参考 RAM（后续局刷基线一致）。
 *
 * 为什么中间用快刷 LUT 而不是每轮都 OTP 全刷：
 *   - 单次 OTP 全刷约 1.5~2.5s，30 轮 ×2 次 = 60 次，要 1.5 分钟以上；
 *   - 快刷一帧约 0.15s，黑/白成对驱动物理量对称（±17V 且方向相反），
 *     DC 净偏置≈0，正是"往返洗"的目的；收尾一次 OTP 负责"立白"。
 * 电压红线：全程走已归档的 ±17V（vsh1=0x4B / vsl=0x3A），不触碰 ±18V。
 *
 * @param fb       调用方帧缓冲（用作黑/白图源；返回时内容为全白）
 * @param fb_prev  快刷差分基准（调用方常驻 s_fb_prev）
 * @param cancel   每半轮之前询问，返回 true 立即中止（Esc）
 * @return 实际完成的完整轮数
 */
int epd_wash(const epd_t *epd, uint8_t *fb, uint8_t *fb_prev, int rounds,
             bool (*cancel)(void))
{
    if (!epd || !fb || !fb_prev || rounds <= 0) return 0;

    /* 起手先把屏与差分基准对齐到白：此时屏上内容是当前页面，参考 RAM 也是它，
       直接拿白帧去差分等于"把整屏翻白"，第一对黑/白就有了正确的 OLD。 */
    epd_fb_clear(fb, true);
    epd_display_base(epd, fb);
    if (fb_prev) memcpy(fb_prev, fb, EPD_FB_BYTES);

    int done = 0;
    int64_t t0 = esp_timer_get_time();
    for (int r = 0; r < rounds; r++) {
        if (cancel && cancel()) break;
        epd_fb_clear(fb, false);                 /* 全黑 */
        epd_display_fast(epd, fb, fb_prev);
        if (cancel && cancel()) break;
        epd_fb_clear(fb, true);                  /* 全白 */
        epd_display_fast(epd, fb, fb_prev);
        done++;
    }

    /* 收尾：OTP 全刷回落白 + 恢复原厂电压与参考帧。中途被打断也走这里，
       避免把面板停在"快刷电压 + 半程波形"的状态上。 */
    epd_fb_clear(fb, true);
    epd_display_base(epd, fb);
    memcpy(fb_prev, fb, EPD_FB_BYTES);
    ESP_LOGI(TAG, "wash done rounds=%d/%d elapsed=%lldms", done, rounds,
             (long long)((esp_timer_get_time() - t0) / 1000));
    return done;
}
