/**
 * Webhook HTTP Push Implementation
 *
 * Sends JSON payloads to a configured URL via HTTP POST.
 * Supports one custom header for authentication.
 */
#include <string.h>
#include "esp_log.h"
#include "esp_http_client.h"
#include "esp_crt_bundle.h"
#include "config.h"
#include "webhook.h"
#include "storage.h"
#include "cJSON.h"
#include "esp_wifi.h"
#include "esp_timer.h"
#include "remote_ota.h"
#include "remote_cfg.h"

#define TAG "-->WEBHOOK"
#define WEBHOOK_TIMEOUT_MS 20000

/* Byteberry: отговорът на платформата (може да съдържа предложение за нов фърмуер) */
static char s_resp[6144];
static int s_resp_len;

static esp_err_t webhook_http_event(esp_http_client_event_t *evt)
{
    if (evt->event_id == HTTP_EVENT_ON_DATA && evt->data && evt->data_len > 0) {
        int room = (int)sizeof(s_resp) - 1 - s_resp_len;
        int n = evt->data_len < room ? evt->data_len : room;
        if (n > 0) {
            memcpy(s_resp + s_resp_len, evt->data, n);
            s_resp_len += n;
            s_resp[s_resp_len] = '\0';
        }
    }
    return ESP_OK;
}

static void webhook_handle_response(void)
{
    if (s_resp_len == 0) {
        return;
    }
    cJSON *root = cJSON_Parse(s_resp);
    if (!root) {
        return;
    }
    cJSON *cfg = cJSON_GetObjectItem(root, "config");
    if (cJSON_IsObject(cfg)) {
        cJSON *id = cJSON_GetObjectItem(cfg, "id");
        cJSON *ini = cJSON_GetObjectItem(cfg, "ini");
        if (cJSON_IsString(id) && cJSON_IsString(ini)) {
            remote_cfg_offer(id->valuestring, ini->valuestring);
        }
    }
    cJSON *ota = cJSON_GetObjectItem(root, "ota");
    if (cJSON_IsObject(ota)) {
        cJSON *url = cJSON_GetObjectItem(ota, "url");
        cJSON *ver = cJSON_GetObjectItem(ota, "version");
        if (cJSON_IsString(url) && cJSON_IsString(ver)) {
            remote_ota_offer(url->valuestring, ver->valuestring);
        }
    }
    cJSON_Delete(root);
}

void webhook_open(void)
{
    ESP_LOGI(TAG, "webhook opened");
}

void webhook_close(void)
{
    ESP_LOGI(TAG, "webhook closed");
}

void webhook_start(void)
{
    ESP_LOGI(TAG, "webhook started");
    storage_upload_start();
}

void webhook_stop(void)
{
    ESP_LOGI(TAG, "webhook stopped");
    storage_upload_stop();
}

int8_t webhook_publish(const char *json_str)
{
    webhookAttr_t webhook;
    cfg_get_webhook_attr(&webhook);

    if (strlen(webhook.url) == 0) {
        ESP_LOGE(TAG, "webhook URL is empty");
        return -1;
    }

    esp_http_client_config_t config = {
        .url = webhook.url,
        .method = HTTP_METHOD_POST,
        .timeout_ms = WEBHOOK_TIMEOUT_MS,
        .event_handler = webhook_http_event,
    };
    s_resp_len = 0;
    s_resp[0] = '\0';
    wifi_ap_record_t ap;
    if (esp_wifi_sta_get_ap_info(&ap) == ESP_OK) {
        ESP_LOGI(TAG, "POST %u bytes, Wi-Fi RSSI %d dBm, channel %d", (unsigned)strlen(json_str), ap.rssi, ap.primary);
    }
    int64_t t0 = esp_timer_get_time();
    if (strncasecmp(webhook.url, "https", 5) == 0) {
        config.crt_bundle_attach = esp_crt_bundle_attach;
    }

    esp_http_client_handle_t client = esp_http_client_init(&config);
    if (client == NULL) {
        ESP_LOGE(TAG, "Failed to init HTTP client");
        return -1;
    }

    esp_http_client_set_header(client, "Content-Type", "application/json");

    // Add custom header if configured (e.g. "Authorization: Bearer xxx")
    if (strlen(webhook.header) > 0) {
        // Parse "Key: Value" format
        char header_copy[256];
        strncpy(header_copy, webhook.header, sizeof(header_copy) - 1);
        header_copy[sizeof(header_copy) - 1] = '\0';
        char *colon = strchr(header_copy, ':');
        if (colon != NULL) {
            *colon = '\0';
            char *key = header_copy;
            char *value = colon + 1;
            // Skip leading whitespace in value
            while (*value == ' ') value++;
            esp_http_client_set_header(client, key, value);
        }
    }

    esp_http_client_set_post_field(client, json_str, strlen(json_str));

    esp_err_t err = esp_http_client_perform(client);
    int8_t result = -1;

    if (err == ESP_OK) {
        int status_code = esp_http_client_get_status_code(client);
        ESP_LOGI(TAG, "HTTP POST Status = %d, content_length = %lld",
                 status_code, esp_http_client_get_content_length(client));
        ESP_LOGI(TAG, "POST took %lld ms", (long long)((esp_timer_get_time() - t0) / 1000));
        if (status_code >= 200 && status_code < 300) {
            result = 0;
            webhook_handle_response();
        } else {
            ESP_LOGE(TAG, "webhook returned non-2xx status: %d", status_code);
        }
    } else {
        ESP_LOGE(TAG, "HTTP POST failed after %lld ms: %s", (long long)((esp_timer_get_time() - t0) / 1000), esp_err_to_name(err));
    }

    esp_http_client_cleanup(client);
    return result;
}
