/**
 * @file sd_card.c
 * @brief SD 卡（SPI 复用 SPI3 大屏总线）最小挂载模块实现（详见 sd_card.h）。
 *
 * 资源约束：不使用 IRAM_ATTR；自测缓冲走栈/堆小缓冲，无大常驻内存。
 * 失败仅记日志返回错误，不阻塞主流程启动。
 */
#include "sd_card.h"
#include "board_config.h"

#include "esp_log.h"
#include "esp_err.h"
#include "esp_attr.h"
#include "driver/spi_master.h"
#include "driver/sdspi_host.h"
#include "sdmmc_cmd.h"
#include "esp_vfs_fat.h"

#include <stdio.h>
#include <string.h>
#include <dirent.h>

static const char *TAG = "sd_card";

#if SD_CARD_ENABLE

#define SD_MOUNT_POINT "/sdcard"

/* D336：注销 /sdcard 时要用到卡结构（esp_vfs_fat_sdcard_unmount 会把它 free 掉）。 */
static sdmmc_card_t *s_card = NULL;

/* [D564] 挂载结论落 RTC 保留内存，跨重启保留，供 /diag 直读。
   背景：563 上机后 2 号机"开机提示 SD 卡未挂载"，冷启动两次仍失败；
   sd_card 的 [M1..M3] try end 日志在启动 9 秒前后就被 WiFi 初始化的几十条
   冲出了 128 条日志环，网络上一点失败码都抓不到，只能猜。
   结构里带魔数，首次上电 RTC 区是随机值，必须校验后才能用。 */
typedef struct {
    uint32_t magic;
    int32_t  tries;      /* 实际尝试轮数 1..3 */
    int32_t  err;        /* 最后一轮的 esp_err_t */
    int32_t  freq_khz;   /* 最后一轮用的 SPI 时钟 */
    int32_t  mounted;    /* 1 成功 / 0 失败 */
} sd_diag_store_t;

#define SD_DIAG_MAGIC 0x53444D31u   /* 'SDM1' */

static RTC_NOINIT_ATTR sd_diag_store_t s_sd_diag;

static void sd_diag_note(int tries, esp_err_t err, int freq_khz, int mounted)
{
    if (s_sd_diag.magic != SD_DIAG_MAGIC) {
        memset(&s_sd_diag, 0, sizeof(s_sd_diag));
        s_sd_diag.magic = SD_DIAG_MAGIC;
    }
    s_sd_diag.tries    = tries;
    s_sd_diag.err      = (int32_t)err;
    s_sd_diag.freq_khz = freq_khz;
    s_sd_diag.mounted  = mounted;
}

int sd_card_mount_diag(int *tries, int *err, int *freq_khz)
{
    if (s_sd_diag.magic != SD_DIAG_MAGIC) return 0;
    if (tries)    *tries    = (int)s_sd_diag.tries;
    if (err)      *err      = (int)s_sd_diag.err;
    if (freq_khz) *freq_khz = (int)s_sd_diag.freq_khz;
    return s_sd_diag.mounted ? 1 : -1;
}

int sd_card_mounted(void)
{
    return s_card != NULL;
}

esp_err_t sd_card_unmount(void)
{
    if (s_card == NULL) return ESP_OK;
    /* 先把卡里的东西落干净：卸载后 VFS 句柄全部失效，写一半的文件要在这里收尾。 */
    ESP_LOGW(TAG, "[U] vfs unmount begin");
    esp_err_t err = esp_vfs_fat_sdcard_unmount(SD_MOUNT_POINT, s_card);
    ESP_LOGW(TAG, "[U] vfs unmount end: %s", esp_err_to_name(err));
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "unmount failed: %s", esp_err_to_name(err));
        return err;
    }
    s_card = NULL;
    ESP_LOGI(TAG, "unmounted %s", SD_MOUNT_POINT);
    return ESP_OK;
}

esp_err_t sd_card_init(void)
{
    /* [D543] 幂等守卫：USB MSC 模式来回切会在 usb_msc.c 里反复调本函数，
       已挂载时直接返回，避免二次 esp_vfs_fat_sdspi_mount 把 VFS 挂点覆盖。 */
    if (s_card != NULL) return ESP_OK;

    /* SPI3 总线已由 epd_init() 初始化（含 MISO）；这里在同一总线上挂 SD SPI 设备。 */
    sdmmc_host_t host = SDSPI_HOST_DEFAULT();
    host.slot         = SPI3_HOST;
    host.max_freq_khz = SDMMC_FREQ_DEFAULT;   // 默认速 20MHz，稳定优先

    sdspi_device_config_t slot = SDSPI_DEVICE_CONFIG_DEFAULT();
    slot.host_id  = SPI3_HOST;
    slot.gpio_cs  = SD_PIN_CS;
    slot.gpio_cd  = SDSPI_SLOT_NO_CD;
    slot.gpio_wp  = SDSPI_SLOT_NO_WP;
    slot.gpio_int = GPIO_NUM_NC;

    esp_vfs_fat_sdmmc_mount_config_t mount = {
        .format_if_mount_failed = false,   // 不自动格式化，避免误清卡内数据
        .max_files              = 5,
        .allocation_unit_size   = 0,
    };

    sdmmc_card_t *card = NULL;
    esp_err_t err = ESP_FAIL;
    /* 卡上电后的头几次 CMD 偶尔会回 CRC/响应错误（实测冷启动/刚烧完反复复位时出现过
       ESP_ERR_INVALID_CRC / ESP_ERR_INVALID_RESPONSE），重试两轮就能挂上。
       重试前先卸掉半挂载状态，避免 VFS 里留残点。

       [D564] 三轮逐级降频：20MHz -> 10MHz -> 4MHz。
       起因：563 上机后 2 号机开机即报"SD 卡未挂载"，冷启动两次仍失败；卡拔下来
       在电脑上读完全正常（FAT32 / 14.55GB / 字库齐），所以不是卡坏，而是设备侧
       初始化握手不过。SPI 模式下卡槽接触、CS/MISO 走线稍差时，高速握手最容易
       失败，降频是最直接的兜底：低速下同一条线能过的抖动余量大得多。
       只降挂载阶段的时钟，不影响墨水屏推屏（spi_master 每次事务按各自 device
       的 clock 重新设总线频率）。 */
    static const int k_sd_freq_khz[3] = { 20000, 10000, 4000 };
    int used_tries = 0;
    int used_freq  = k_sd_freq_khz[0];
    for (int attempt = 0; attempt < 3; attempt++) {
        used_tries = attempt + 1;
        used_freq  = k_sd_freq_khz[attempt];
        host.max_freq_khz = used_freq;
        /* D430：挂载内部 sdmmc_card_init 无硬超时，卡不认时可能长时间不返回。
           每次尝试前后都打一条，/diag 里能看出是"卡在第几次"还是"一直没回来"。 */
        ESP_LOGW(TAG, "[M%d] mount try begin @%dkHz", attempt + 1, used_freq);
        err = esp_vfs_fat_sdspi_mount(SD_MOUNT_POINT, &host, &slot, &mount, &card);
        ESP_LOGW(TAG, "[M%d] mount try end: %s", attempt + 1, esp_err_to_name(err));
        if (err == ESP_OK) break;
        ESP_LOGW(TAG, "mount attempt %d failed @%dkHz: %s", attempt + 1, used_freq, esp_err_to_name(err));
        if (card) { esp_vfs_fat_sdcard_unmount(SD_MOUNT_POINT, card); card = NULL; }
        vTaskDelay(pdMS_TO_TICKS(120));
    }
    sd_diag_note(used_tries, err, used_freq, err == ESP_OK ? 1 : 0);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "mount failed: %s (tries=%d last=%dkHz)", esp_err_to_name(err), used_tries, used_freq);
        return err;
    }

    double mb = (double)card->csd.capacity * card->csd.sector_size / 1024.0 / 1024.0;
    const char *ctype = card->is_mmc ? "MMC" : (card->is_sdio ? "SDIO" : "SD");
    char cname[9] = {0};
    memcpy(cname, card->cid.name, sizeof(card->cid.name));
    ESP_LOGI(TAG, "mounted: name=\"%s\" type=%s size=%.1fMB", cname, ctype, mb);

    /* 列根目录。 */
    DIR *d = opendir(SD_MOUNT_POINT);
    if (d != NULL) {
        struct dirent *e;
        int n = 0;
        while ((e = readdir(d)) != NULL) {
            ESP_LOGI(TAG, "  /%s", e->d_name);
            n++;
        }
        closedir(d);
        ESP_LOGI(TAG, "root entries: %d", n);
    } else {
        ESP_LOGW(TAG, "opendir %s failed", SD_MOUNT_POINT);
    }

    /* 读写自测：写一个临时文件再读回，随后删除。
       [D543] ① 读回内容做比对（原来只打印，写坏了也算过）；
              ② 任何失败路径都先 remove 临时文件，不在卡根目录留孤儿；
              ③ 自测失败整体回滚挂载并返回 ESP_FAIL —— s_card 此时仍未赋值，
                 所以 sd_card_mounted() 会正确返回 0，不会出现"挂载失败但对外可见"的半挂载态。 */
    const char *test_path = SD_MOUNT_POINT "/sd_test.txt";
    const char *msg = "typewriter-s3 sdcard self-test\r\n";
    bool test_ok = false;

    FILE *f = fopen(test_path, "w");
    if (f == NULL) {
        ESP_LOGE(TAG, "open write failed: %s", test_path);
    } else {
        bool wr_ok = (fputs(msg, f) >= 0) && (fclose(f) == 0);
        if (!wr_ok) {
            ESP_LOGE(TAG, "write failed: %s", test_path);
        } else {
            char buf[64] = {0};
            f = fopen(test_path, "r");
            if (f == NULL) {
                ESP_LOGE(TAG, "open read failed: %s", test_path);
            } else {
                bool rd_ok = (fgets(buf, sizeof(buf), f) != NULL);
                fclose(f);
                if (!rd_ok) {
                    ESP_LOGE(TAG, "read back failed: %s", test_path);
                } else if (strcmp(buf, msg) != 0) {
                    ESP_LOGE(TAG, "rw test mismatch: got \"%s\"", buf);
                } else {
                    test_ok = true;
                    ESP_LOGI(TAG, "rw test: read back \"%s\"", buf);
                }
            }
        }
        remove(test_path);   /* 成功失败都清掉 */
    }

    if (!test_ok) {
        ESP_LOGE(TAG, "self-test failed, rollback mount");
        esp_vfs_fat_sdcard_unmount(SD_MOUNT_POINT, card);
        /* [D564] 挂载成了但自测不过也记下来，和"根本没挂上"区分开。 */
        sd_diag_note(used_tries, ESP_FAIL, used_freq, 0);
        return ESP_FAIL;
    }

    /* 自测通过后才对外可见（D336：USB 文件传输卸载时要拿它做句柄）。 */
    s_card = card;
    return ESP_OK;
}

#else

esp_err_t sd_card_init(void)
{
    return ESP_OK;
}

/* SD 关闭时 USB 文件传输没有介质可给，保持空实现让上层编译通过。 */
esp_err_t sd_card_unmount(void) { return ESP_OK; }
int sd_card_mounted(void) { return 0; }
int sd_card_mount_diag(int *tries, int *err, int *freq_khz)
{
    (void)tries; (void)err; (void)freq_khz;
    return 0;
}

#endif /* SD_CARD_ENABLE */
