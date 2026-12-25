#include "ota_local.h"

#include "esp_log.h"
#include "esp_err.h"
#include "esp_ota_ops.h"
#include "esp_partition.h"
#include "esp_system.h"
#include "fw_version.h"

static const char *TAG = "ota_local";

static esp_ota_handle_t       s_handle   = 0;
static const esp_partition_t *s_part      = NULL;
static ota_state_t            s_state    = OTA_STATE_IDLE;
static size_t                 s_received  = 0;

esp_err_t ota_local_begin(size_t image_size)
{
    if (s_state == OTA_STATE_BEGIN || s_state == OTA_STATE_RECEIVING) {
        return ESP_ERR_INVALID_STATE;
    }

    s_part = esp_ota_get_next_update_partition(NULL);
    if (s_part == NULL) {
        s_state = OTA_STATE_FAIL;
        ESP_LOGE(TAG, "no next OTA update partition");
        return ESP_ERR_NOT_FOUND;
    }

    esp_err_t err = esp_ota_begin(s_part, image_size, &s_handle);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "ota_begin failed: %d", err);
        s_part = NULL;
        s_state = OTA_STATE_FAIL;
        return err;
    }

    s_received = 0;
    s_state = OTA_STATE_BEGIN;
    ESP_LOGI(TAG, "OTA begin -> %s @0x%08x", s_part->label,
             (unsigned)s_part->address);
    return ESP_OK;
}

esp_err_t ota_local_write(const void *data, size_t len)
{
    if (s_state != OTA_STATE_BEGIN && s_state != OTA_STATE_RECEIVING) {
        return ESP_ERR_INVALID_STATE;
    }

    esp_err_t err = esp_ota_write(s_handle, data, len);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "ota_write failed: %d", err);
        ota_local_abort();
        return err;
    }

    s_received += len;
    s_state = OTA_STATE_RECEIVING;
    return ESP_OK;
}

esp_err_t ota_local_finish(void)
{
    if (s_state != OTA_STATE_RECEIVING && s_state != OTA_STATE_BEGIN) {
        return ESP_ERR_INVALID_STATE;
    }

    esp_err_t err = esp_ota_end(s_handle);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "ota_end verify failed: %d", err);
        s_handle = 0;
        s_part = NULL;
        s_state = OTA_STATE_FAIL;
        return err;
    }
    s_handle = 0;

    err = esp_ota_set_boot_partition(s_part);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "set boot partition failed: %d", err);
        s_part = NULL;
        s_state = OTA_STATE_FAIL;
        return err;
    }

    ESP_LOGI(TAG, "OTA verified, boot -> %s, %u B",
             s_part->label, (unsigned)s_received);
    s_part = NULL;
    s_state = OTA_STATE_DONE;
    return ESP_OK;
}

void ota_local_abort(void)
{
    if (s_handle != 0) {
        esp_ota_abort(s_handle);
        s_handle = 0;
    }
    s_part = NULL;
    s_received = 0;
    s_state = OTA_STATE_FAIL;
}

ota_state_t ota_local_state(void)
{
    return s_state;
}

size_t ota_local_received(void)
{
    return s_received;
}

void ota_local_reboot_to_new(void)
{
    ESP_LOGI(TAG, "reboot to new firmware");
    esp_restart();
}

int ota_local_check_update(char *latest, int latest_len)
{
    const esp_partition_t *running = esp_ota_get_running_partition();
    const esp_partition_t *boot    = esp_ota_get_boot_partition();
    if (running == NULL || boot == NULL) return -1;

    esp_app_desc_t desc;
    bool have_desc = (esp_ota_get_partition_description(boot, &desc) == ESP_OK);

    if (latest && latest_len > 0) {
        if (have_desc) snprintf(latest, latest_len, "%.31s", desc.version);
        else           snprintf(latest, latest_len, "%s", FW_VERSION_STR);
    }

    /* 待启动槽与当前运行槽不同 => 已有写好、待重启生效的镜像。 */
    return (boot->address != running->address) ? 1 : 0;
}
