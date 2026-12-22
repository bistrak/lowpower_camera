/**
 * Byteberry: дистанционно обновяване на фърмуера (виж remote_ota.h).
 */
#include <string.h>
#include "esp_log.h"
#include "esp_system.h"
#include "esp_ota_ops.h"
#include "esp_app_desc.h"
#include "esp_https_ota.h"
#include "esp_http_client.h"
#include "esp_crt_bundle.h"
#include "esp_timer.h"
#include "nvs.h"
#include "misc.h"
#include "session_log.h"
#include "remote_ota.h"

#define TAG "-->ROTA"
#define NVS_NS "bb_rota"

static char s_url[4096];   /* подписаният адрес към S3 е ~1,7 KB, с голям запас */
static char s_ver[32];
static bool s_offered;
static bool s_tried;
static bool s_confirmed;
static const char *s_status;

static bool nvs_get_flag(nvs_handle_t h, const char *key)
{
    uint8_t v = 0;
    return nvs_get_u8(h, key, &v) == ESP_OK && v != 0;
}

void remote_ota_boot_guard(void)
{
    nvs_handle_t h;
    if (nvs_open(NVS_NS, NVS_READWRITE, &h) != ESP_OK) {
        return;
    }
    if (nvs_get_flag(h, "rolledback")) {
        s_status = "rolledback";
        nvs_set_u8(h, "rolledback", 0);
    }
    if (nvs_get_flag(h, "pending")) {
        uint8_t boots = 0;
        nvs_get_u8(h, "boots", &boots);
        /* Byteberry: спад/смяна на батерията не е знак, че новото не работи — не броим */
        esp_reset_reason_t rr = esp_reset_reason();
        if (rr != ESP_RST_POWERON && rr != ESP_RST_BROWNOUT) {
            boots++;
        }
        s_status = "pending";
        ESP_LOGW(TAG, "firmware %s not confirmed yet (boot %u of %d)",
                 esp_app_get_description()->version, boots, REMOTE_OTA_MAX_UNCONFIRMED_BOOTS);
        if (boots > REMOTE_OTA_MAX_UNCONFIRMED_BOOTS) {
            const esp_partition_t *other = esp_ota_get_next_update_partition(NULL);
            esp_app_desc_t od;
            if (other && esp_ota_get_partition_description(other, &od) == ESP_OK &&
                esp_ota_set_boot_partition(other) == ESP_OK) {
                ESP_LOGE(TAG, "rolling back to %s", od.version);
                nvs_set_u8(h, "pending", 0);
                nvs_set_u8(h, "boots", 0);
                nvs_set_u8(h, "fresh", 1);
                nvs_set_u8(h, "rolledback", 1);
                nvs_commit(h);
                nvs_close(h);
                session_log_close_for_sleep();
                esp_restart();
            }
            ESP_LOGE(TAG, "rollback not possible, keeping current firmware");
            nvs_set_u8(h, "pending", 0);
            boots = 0;
            s_status = NULL;
        }
        nvs_set_u8(h, "boots", boots);
    }
    nvs_commit(h);
    nvs_close(h);
}

bool remote_ota_take_fresh_boot(void)
{
    nvs_handle_t h;
    bool fresh = false;
    if (nvs_open(NVS_NS, NVS_READWRITE, &h) != ESP_OK) {
        return false;
    }
    if (nvs_get_flag(h, "fresh")) {
        fresh = true;
        nvs_set_u8(h, "fresh", 0);
        nvs_commit(h);
    }
    nvs_close(h);
    return fresh;
}

void remote_ota_offer(const char *url, const char *version)
{
    if (!url || !version || !url[0] || !version[0]) {
        return;
    }
    if (strlen(url) >= sizeof(s_url) || strlen(version) >= sizeof(s_ver)) {
        ESP_LOGW(TAG, "offer ignored: url or version too long");
        return;
    }
    if (strncmp(url, "https://", 8) != 0) {
        ESP_LOGW(TAG, "offer ignored: not https");
        return;
    }
    const esp_app_desc_t *cur = esp_app_get_description();
    if (strcmp(cur->version, version) == 0) {
        return;
    }
    strcpy(s_url, url);
    strcpy(s_ver, version);
    s_offered = true;
    ESP_LOGI(TAG, "update offered: %s -> %s", cur->version, version);
}

void remote_ota_mark_good(void)
{
    if (s_confirmed) {
        return;
    }
    s_confirmed = true;
    nvs_handle_t h;
    if (nvs_open(NVS_NS, NVS_READWRITE, &h) != ESP_OK) {
        return;
    }
    if (nvs_get_flag(h, "pending")) {
        ESP_LOGI(TAG, "firmware %s confirmed", esp_app_get_description()->version);
        nvs_set_u8(h, "pending", 0);
        nvs_set_u8(h, "boots", 0);
        nvs_commit(h);
    }
    nvs_close(h);
}

const char *remote_ota_status(void)
{
    return s_status;
}

void remote_ota_run_pending(void)
{
    if (!s_offered || s_tried) {
        return;
    }
    s_tried = true; /* един опит на събуждане; при неуспех — пак при следващата снимка */

    int battery = misc_get_battery_voltage_rate();
    if (battery < REMOTE_OTA_MIN_BATTERY) {
        ESP_LOGW(TAG, "update to %s postponed: battery %d%%", s_ver, battery);
        return;
    }

    ESP_LOGI(TAG, "downloading %s", s_ver);
    int64_t t0 = esp_timer_get_time();
    esp_http_client_config_t http = {
        .url = s_url,
        .timeout_ms = 30000,
        .crt_bundle_attach = esp_crt_bundle_attach,
        .keep_alive_enable = true,
        .buffer_size = 4096,
        .buffer_size_tx = 4608, /* заявката съдържа дългия подписан адрес */
    };
    esp_https_ota_config_t cfg = {
        .http_config = &http,
    };
    esp_https_ota_handle_t ota = NULL;
    esp_err_t err = esp_https_ota_begin(&cfg, &ota);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "download start failed: %s", esp_err_to_name(err));
        return;
    }

    esp_app_desc_t nd;
    err = esp_https_ota_get_img_desc(ota, &nd);
    if (err != ESP_OK || strncmp(nd.version, s_ver, sizeof(nd.version)) != 0) {
        ESP_LOGE(TAG, "wrong image: version '%s', expected '%s'", err == ESP_OK ? nd.version : "?", s_ver);
        esp_https_ota_abort(ota);
        return;
    }

    while ((err = esp_https_ota_perform(ota)) == ESP_ERR_HTTPS_OTA_IN_PROGRESS) {
        /* сваля на парчета */
    }
    if (err != ESP_OK || !esp_https_ota_is_complete_data_received(ota)) {
        ESP_LOGE(TAG, "download failed: %s", esp_err_to_name(err));
        esp_https_ota_abort(ota);
        return;
    }
    err = esp_https_ota_finish(ota); /* проверява образа и задава новия дял за стартиране */
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "image check failed: %s", esp_err_to_name(err));
        return;
    }

    nvs_handle_t h;
    if (nvs_open(NVS_NS, NVS_READWRITE, &h) == ESP_OK) {
        nvs_set_u8(h, "pending", 1);
        nvs_set_u8(h, "boots", 0);
        nvs_set_u8(h, "fresh", 1);
        nvs_commit(h);
        nvs_close(h);
    }
    ESP_LOGI(TAG, "update to %s done in %lld s, restarting", s_ver, (long long)((esp_timer_get_time() - t0) / 1000000));
    session_log_close_for_sleep();
    esp_restart();
}
