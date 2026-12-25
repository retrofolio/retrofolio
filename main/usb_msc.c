/**
 * @file usb_msc.c
 * @brief D336 USB 文件传输：TF 卡整卡经 TinyUSB MSC 暴露给电脑。
 *
 * 参考实现：F:\pico-project\src\main\usb_msc.cpp（同 SoC、同 esp_tinyusb 组件）。
 * 本机差异：SD 走 SPI3（与墨水屏共总线），因此这里用 sdspi 设备而不是 sdmmc slot。
 *
 * 关键顺序（不能乱）：
 *   进入：sd_card_unmount() → 裸卡 sdspi 重开 → tinyusb_msc_new_storage_sdmmc()
 *         → tinyusb_driver_install()
 *   退出：tinyusb_driver_uninstall() → 还 PHY 给 USJ → delete_storage
 *         → 裸卡 deinit → sd_card_init() 挂回 /sdcard
 * 反过来（先删存储）会让主机读写撞上已关闭的介质，卡可能写坏。
 */

#include "usb_msc.h"

#include "board_config.h"
#include "sd_card.h"

#include <string.h>
#include <stdlib.h>

#include "driver/sdspi_host.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "sdmmc_cmd.h"
#include "tinyusb.h"
#include "tinyusb_default_config.h"
#include "tinyusb_msc.h"
#include "tusb.h"
/* SCSI 命令码与结构体（scsi_prevent_allow_medium_removal_t / scsi_start_stop_unit_t）
   只在这个类头里，tusb.h 不转出，必须显式带上。 */
#include "class/msc/msc.h"

/* 退出时要把共用的 FSLS PHY 拨回 USB-Serial-JTAG，否则串口/刷机口消失到下次复位。 */
#include "soc/soc_caps.h"
#if SOC_USB_SERIAL_JTAG_SUPPORTED
#include "hal/usb_serial_jtag_ll.h"
#endif

static const char *TAG = "usb_msc";

static volatile usb_msc_state_t s_state = USB_MSC_IDLE;
static volatile bool s_host_hold = false;
static tinyusb_msc_storage_handle_t s_handle = NULL;
static sdmmc_card_t *s_card = NULL;
static unsigned s_size_mb = 0;

/* MSC 配置里的 base_path：本轮只做扇区级暴露、从不挂到 APP，写个对齐的口径即可。 */
static char s_msc_base_path[] = "/sdcard";

/* D430 定位用打点：起停是同步阻塞的，一旦某步死等，屏就停在"正在断开"，
   而 /diag 的日志环会被电量行冲掉、看不出停在哪。每步都打一条带耗时的 W 级
   日志（W 级不参与 LOG_LOCAL_LEVEL 过滤）。 */
static uint32_t ms_now(void) { return (uint32_t)(esp_timer_get_time() / 1000); }
#define USB_STEP(tag, fmt, ...) \
    ESP_LOGW(TAG, "[%s] t=%ums " fmt, tag, (unsigned)ms_now(), ##__VA_ARGS__)

/**
 * 主机对介质的占用信号。
 * esp_tinyusb 自己实现了 start_stop（弹出时把卡挂回 APP），不能覆盖；但
 * "PREVENT/ALLOW（Windows 挂载/安全删除）" 与 "START STOP UNIT（macOS/Linux 弹出）"
 * 两条命令都会走完 SCSI 流程落到这里，覆写这一个 tinyusb 的弱回调即可拿到两路信号。
 */
void tud_msc_scsi_complete_cb(uint8_t lun, uint8_t const scsi_cmd[16])
{
    (void)lun;
    switch (scsi_cmd[0]) {
    case SCSI_CMD_PREVENT_ALLOW_MEDIUM_REMOVAL: {
        const scsi_prevent_allow_medium_removal_t *cmd =
            (const scsi_prevent_allow_medium_removal_t *)scsi_cmd;
        s_host_hold = (cmd->prohibit_removal != 0);
        break;
    }
    case SCSI_CMD_START_STOP_UNIT: {
        const scsi_start_stop_unit_t *cmd = (const scsi_start_stop_unit_t *)scsi_cmd;
        if (cmd->load_eject && !cmd->start) s_host_hold = false;   /* 主机弹出介质 */
        break;
    }
    default:
        break;
    }
}

/* ── 裸卡（不挂 FATFS）：给 TinyUSB MSC 用的 sdmmc_card_t ───────────────── */

/* D432：裸卡读自测。把卡交给 USB 主机之前，先自己读一次 LBA0（MBR 所在扇区），
   读不通就别交——按历史现场，交了也是主机看见盘符、点开就消失。
   D433：单块能读不代表能用。主机拿卡之后是连续多块读（MBR→分区表→目录），
   实测单块过、主机侧全超时，所以自测改成连续读 8 块（4KB），按主机的方式压一遍。 */
#define RAW_SELFTEST_SECTORS 8

static bool raw_card_selftest(sdmmc_card_t *card, const char *freq_name)
{
    const size_t bytes = 512 * RAW_SELFTEST_SECTORS;
    uint8_t *buf = (uint8_t *)heap_caps_malloc(bytes, MALLOC_CAP_DMA | MALLOC_CAP_INTERNAL);
    if (buf == NULL) {
        ESP_LOGW(TAG, "[selftest %s] no dma buffer", freq_name);
        return false;
    }
    esp_err_t err = ESP_FAIL;
    int tries = 0;
    for (int i = 0; i < 3; i++) {
        tries = i + 1;
        err = sdmmc_read_sectors(card, buf, 0, RAW_SELFTEST_SECTORS);
        if (err == ESP_OK) break;
        vTaskDelay(pdMS_TO_TICKS(30));
    }
    if (err == ESP_OK) {
        USB_STEP("S3a", "selftest %s read %d blk ok (try %d) sig=%02x%02x",
                 freq_name, RAW_SELFTEST_SECTORS, tries, buf[510], buf[511]);
    } else {
        USB_STEP("S3a", "selftest %s read %d blk FAILED after %d tries: %s",
                 freq_name, RAW_SELFTEST_SECTORS, tries, esp_err_to_name(err));
    }
    heap_caps_free(buf);
    return err == ESP_OK;
}

/* D434：主机侧是"连续大批量读"，设备侧单块/8 块都过，所以要按主机的方式压一遍。
   顺序读 1MB（2048 块），既看有没有错，也看吞吐——主机读超时往往就是这里暴露的。 */
static void raw_card_stress(sdmmc_card_t *card, const char *freq_name)
{
    const int total = 2048;
    const int chunk = 32;                      /* 每次 32 块=16KB，接近主机的典型请求 */
    const size_t bytes = 512 * chunk;
    uint8_t *buf = (uint8_t *)heap_caps_malloc(bytes, MALLOC_CAP_DMA | MALLOC_CAP_INTERNAL);
    if (buf == NULL) {
        ESP_LOGW(TAG, "[stress %s] no dma buffer", freq_name);
        return;
    }
    int fail = 0;
    int64_t t0 = esp_timer_get_time();
    for (int s = 0; s < total; s += chunk) {
        esp_err_t err = sdmmc_read_sectors(card, buf, s, chunk);
        if (err != ESP_OK) {
            if (fail < 4) {
                USB_STEP("S3d", "stress %s lba=%d err=%s", freq_name, s, esp_err_to_name(err));
            }
            fail++;
        }
    }
    int64_t dt = esp_timer_get_time() - t0;
    USB_STEP("S3d", "stress %s 1MB in %d ms, %d chunk fails",
             freq_name, (int)(dt / 1000), fail);
    heap_caps_free(buf);
}

static esp_err_t raw_card_open(sdmmc_card_t **out)
{
    /* SPI3 总线由 epd_init() 建好；这里只加一个 sdspi 设备，CS 与 sd_card.c 一致。 */
    sdmmc_host_t host = SDSPI_HOST_DEFAULT();

    sdspi_device_config_t dev = SDSPI_DEVICE_CONFIG_DEFAULT();
    dev.host_id = SPI3_HOST;
    dev.gpio_cs = SD_PIN_CS;
    dev.gpio_cd = SDSPI_SLOT_NO_CD;
    dev.gpio_wp = SDSPI_SLOT_NO_WP;
    dev.gpio_int = GPIO_NUM_NC;

    /* D432：设备侧 FATFS 挂载时读写都正常，可同一张卡一旦交到 USB 主机手上，
       主机的 READ(10) 全在 sdmmc_read_sectors 里报 0x107(TIMEOUT)/0x108，
       表现为电脑能看见盘符、点开就消失。既然"能不能读"在交卡前就能验，
       就把初始化 + 读 LBA0 自测一起做成逐级降频重试：
       20MHz → 10MHz → 4MHz，哪一档读得通就用哪一档。 */
    static const int kFreqs[] = { SDMMC_FREQ_DEFAULT, 10000, 4000 };
    static const char *kFreqNames[] = { "20M", "10M", "4M" };

    for (size_t f = 0; f < sizeof(kFreqs) / sizeof(kFreqs[0]); f++) {
        host.max_freq_khz = kFreqs[f];

        sdspi_dev_handle_t dh;
        esp_err_t err = sdspi_host_init_device(&dev, &dh);
        if (err != ESP_OK) {
            ESP_LOGE(TAG, "sdspi_host_init_device: %s", esp_err_to_name(err));
            return err;
        }
        host.slot = dh;

        sdmmc_card_t *card = (sdmmc_card_t *)calloc(1, sizeof(sdmmc_card_t));
        if (card == NULL) {
            sdspi_host_remove_device(dh);
            return ESP_ERR_NO_MEM;
        }
        /* 无卡时 sdmmc_card_init 会反复重试，给 ~1.5s 窗口就放弃，避免卡死在入口。 */
        bool inited = false;
        for (int i = 0; i < 15; i++) {
            if (sdmmc_card_init(&host, card) == ESP_OK) { inited = true; break; }
            vTaskDelay(pdMS_TO_TICKS(100));
        }
        if (inited && raw_card_selftest(card, kFreqNames[f])) {
            USB_STEP("S3b", "raw card ok at %s", kFreqNames[f]);
            raw_card_stress(card, kFreqNames[f]);
            *out = card;
            return ESP_OK;
        }
        /* 这一档不可用：拆掉设备，换下一档重来。 */
        USB_STEP("S3c", "raw card unusable at %s (inited=%d), retry slower",
                 kFreqNames[f], (int)inited);
        sdspi_host_remove_device(dh);
        free(card);
    }
    return ESP_ERR_NOT_FOUND;
}

static void raw_card_close(sdmmc_card_t *card)
{
    if (card == NULL) return;
    sdmmc_host_t *host = &card->host;
    if (host->flags & SDMMC_HOST_FLAG_DEINIT_ARG) {
        if (host->deinit_p) {
            USB_STEP("U5a", "sdspi remove_device slot=%d begin", (int)host->slot);
            host->deinit_p(host->slot);
            USB_STEP("U5b", "sdspi remove_device done");
        }
    } else if (host->deinit) {
        USB_STEP("U5a", "host deinit begin");
        host->deinit();
        USB_STEP("U5b", "host deinit done");
    }
    free(card);
}

/* 把 FSLS PHY 交还给 USB-Serial-JTAG（见 usb_serial_jtag_driver_install 的做法）。 */
static void restore_usj_phy(void)
{
#if SOC_USB_SERIAL_JTAG_SUPPORTED
    usb_serial_jtag_ll_phy_enable_external(false);   /* PHY 路由回 USJ */
    usb_serial_jtag_ll_phy_enable_pad(true);         /* 打开 D+/D- pad */
#endif
}

static void log_internal_ram(const char *stage)
{
    ESP_LOGI(TAG, "%s: int free=%u largest=%u", stage,
             (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT),
             (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT));
}

/* ── 进入 / 退出（阻塞版，只由后台任务调用） ─────────────────────────────── */

static usb_msc_state_t do_start(void)
{
    log_internal_ram("enter: before sd unmount");
    /* 1. 应用侧卸卡：VFS 与 SD SPI 设备一起注销，卡从这一刻起归电脑。 */
    USB_STEP("S1", "unmount begin");
    esp_err_t err = sd_card_unmount();
    USB_STEP("S2", "unmount done err=%s mounted=%d", esp_err_to_name(err), sd_card_mounted());
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "app sd unmount failed: %s", esp_err_to_name(err));
        sd_card_init();
        return USB_MSC_FAILED;
    }

    /* 2. 裸卡重开。 */
    err = raw_card_open(&s_card);
    USB_STEP("S3", "raw card open err=%s", esp_err_to_name(err));
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "raw card open failed: %s", esp_err_to_name(err));
        sd_card_init();
        return USB_MSC_NOCARD;
    }
    s_size_mb = (unsigned)((uint64_t)s_card->csd.capacity * s_card->csd.sector_size / (1024ull * 1024ull));
    ESP_LOGI(TAG, "raw card ready: %s, %u MB", s_card->cid.name, s_size_mb);

    /* 3. MSC 存储：只做扇区级暴露，设备侧不挂 FAT，避免和电脑并发读写同一张卡。 */
    tinyusb_msc_storage_config_t cfg = {0};
    cfg.mount_point = TINYUSB_MSC_STORAGE_MOUNT_USB;
    cfg.medium.card = s_card;
    cfg.fat_fs.base_path = s_msc_base_path;
    cfg.fat_fs.config.max_files = 5;
    cfg.fat_fs.config.format_if_mount_failed = false;
    cfg.fat_fs.do_not_format = true;
    cfg.fat_fs.format_flags = 0;

    err = tinyusb_msc_new_storage_sdmmc(&cfg, &s_handle);
    USB_STEP("S4", "storage create err=%s", esp_err_to_name(err));
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "MSC storage create failed: %s", esp_err_to_name(err));
        s_handle = NULL;
        raw_card_close(s_card);
        s_card = NULL;
        sd_card_init();
        return USB_MSC_FAILED;
    }

    /* 4. USB 设备栈（描述符走组件默认值：Espressif VID + MSC 产品串）。 */
    tinyusb_config_t tusb_cfg = TINYUSB_DEFAULT_CONFIG();
    err = tinyusb_driver_install(&tusb_cfg);
    USB_STEP("S5", "tinyusb install err=%s", esp_err_to_name(err));
    /* D436 关键对照实验：USB 栈起来之后再读一次同一张卡。
       install 之前自测一直能过，主机接手后每次都超时——如果这里也失败，
       就证明是 USB 栈起来把 SPI3 搞坏了（DMA/中断层面），而不是卡或频率问题。 */
    if (s_card) raw_card_selftest(s_card, "post-install");
    if (err != ESP_OK) {
        restore_usj_phy();
        ESP_LOGE(TAG, "tinyusb install failed: %s", esp_err_to_name(err));
        log_internal_ram("after failed tinyusb install");
        tinyusb_msc_delete_storage(s_handle);
        s_handle = NULL;
        raw_card_close(s_card);
        s_card = NULL;
        sd_card_init();
        return USB_MSC_FAILED;
    }

    ESP_LOGI(TAG, "U-disk mode active (%u MB)", s_size_mb);
    return USB_MSC_READY;
}

static usb_msc_state_t do_stop(void)
{
    /* 逆序卸载：先停 USB 栈，主机就不会再发读写命令。 */
    if (s_handle != NULL) {
        /* D431：tusb 的卸载路径是 vTaskDelete(tud_task) 强杀，如果此刻 tud_task 正在
           跑一次 MSC 读、正握在 SPI3 的总线锁/SD 事务里，删任务会把锁留在手上——
           随后的 sd_card_init 和 EPD 刷屏全都在等那把锁，屏就永远停在"正在断开"。
           接电脑时 Windows 每几秒发一次 TEST UNIT READY，撞上的概率很高；不接电脑时
           tud_task 空闲，所以只在插线时才复现。
           解法：先 tud_disconnect() 让主机立刻看到拔出、停止再发 SCSI，留 300ms 让
           手头那一笔事务跑完，再走官方卸载。 */
        USB_STEP("U0", "tud_disconnect begin");
        tud_disconnect();
        vTaskDelay(pdMS_TO_TICKS(300));
        USB_STEP("U0b", "tud_disconnect settle done");
        USB_STEP("U1", "uninstall begin");
        tinyusb_driver_uninstall();
        USB_STEP("U2", "uninstall done");
        restore_usj_phy();
        USB_STEP("U3", "usj phy restored");
        tinyusb_msc_delete_storage(s_handle);
        USB_STEP("U4", "storage deleted");
        s_handle = NULL;
    }
    USB_STEP("U5", "raw card close begin");
    raw_card_close(s_card);
    USB_STEP("U6", "raw card closed");
    s_card = NULL;
    s_size_mb = 0;

    /* 卡挂回 /sdcard；失败也只记日志——上层下一帧会照常跑，SD 相关功能自然不可用。 */
    USB_STEP("U7", "sd remount begin");
    esp_err_t err = sd_card_init();
    USB_STEP("U8", "sd remount done err=%s mounted=%d", esp_err_to_name(err), sd_card_mounted());
    if (err != ESP_OK) ESP_LOGW(TAG, "sd remount failed: %s", esp_err_to_name(err));
    ESP_LOGI(TAG, "U-disk mode off, sd mounted=%d", sd_card_mounted());
    return USB_MSC_IDLE;
}

/* ── 对外的同步入口：由主循环在页面切换点直接调用（不再起临时任务） ────── */

esp_err_t usb_msc_start(void)
{
    if (s_state == USB_MSC_READY || s_state == USB_MSC_STARTING) return ESP_OK;

    ESP_LOGI(TAG, "start: enter (state %d)", (int)s_state);
    s_host_hold = false;          /* 上一轮的占用信号不带到新会话 */
    s_state = USB_MSC_STARTING;
    usb_msc_state_t next = do_start();
    s_state = next;
    ESP_LOGI(TAG, "start: -> state %d", (int)next);
    return next == USB_MSC_READY ? ESP_OK : ESP_FAIL;
}

void usb_msc_stop(void)
{
    if (s_state == USB_MSC_IDLE) return;   /* 没起过，什么都不用收 */

    ESP_LOGI(TAG, "stop: enter (state %d)", (int)s_state);
    s_state = USB_MSC_STOPPING;
    usb_msc_state_t next = do_stop();
    s_state = next;
    s_host_hold = false;
    ESP_LOGI(TAG, "stop: -> state %d, sd mounted=%d", (int)next, sd_card_mounted());
}

usb_msc_state_t usb_msc_state(void)   { return s_state; }
bool  usb_msc_active(void)            { return s_state == USB_MSC_STARTING || s_state == USB_MSC_READY ||
                                               s_state == USB_MSC_STOPPING; }
bool  usb_msc_host_mounted(void)      { return s_handle != NULL && tud_mounted(); }
bool  usb_msc_host_hold(void)         { return s_host_hold; }
unsigned usb_msc_size_mb(void)        { return s_size_mb; }