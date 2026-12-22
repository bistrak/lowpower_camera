/**
 * Byteberry: дистанционна промяна на настройките (виж remote_cfg.h).
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "esp_log.h"
#include "esp_system.h"
#include "esp_heap_caps.h"
#include "nvs.h"
#include "iniparser.h"
#include "config.h"
#include "ota.h"
#include "session_log.h"
#include "remote_cfg.h"

#define TAG "-->RCFG"
#define NVS_NS "bb_rcfg"
#define ID_MAX 40
#define VAL_MAX 600   /* най-дългите настройки (адресът на webhook) са до 256 знака */
#define OLD_MAX 3800   /* старите стойности се пазят в NVS (низ до ~4000 байта) */
#define ERASE_MAX 1000
#define REPORT_MAX OTA_CFG_MAX_SIZE

/* ключове, чиито стойности не излизат от камерата */
static const char *SECRET_KEYS[] = { "wifi:password", "whk:header", "mqtt:password", "cat1:password", "cat1:pin", "dev:secretKey" };

static char s_pending[ID_MAX];
static char s_result[ID_MAX + 16];
static char *s_report;          /* INI с текущите настройки (скрити пароли) */
static bool s_applied_this_boot;
static char s_offer_id[ID_MAX];
static char *s_offer_ini;

static void *bb_alloc(size_t n)
{
    void *p = heap_caps_malloc(n, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    return p ? p : malloc(n);
}

static bool is_secret(const char *key)
{
    for (size_t i = 0; i < sizeof(SECRET_KEYS) / sizeof(SECRET_KEYS[0]); i++) {
        if (strcmp(key, SECRET_KEYS[i]) == 0) {
            return true;
        }
    }
    return false;
}

static void nvs_get_s(nvs_handle_t h, const char *key, char *out, size_t len)
{
    size_t l = len;
    out[0] = '\0';
    if (nvs_get_str(h, key, out, &l) != ESP_OK) {
        out[0] = '\0';
    }
}

/* Текущите настройки за доклада: износ (като в страницата за настройка), паролите — "***". */
static void build_report(void)
{
    char *raw = bb_alloc(REPORT_MAX);
    if (!raw) {
        return;
    }
    size_t written = 0;
    if (cfg_export_userspace_ini(raw, REPORT_MAX, &written) != ESP_OK || written == 0) {
        free(raw);
        return;
    }
    raw[written] = '\0';
    char *out = bb_alloc(written + 1);
    if (!out) {
        free(raw);
        return;
    }
    size_t pos = 0;
    char section[48] = "";
    char *save = NULL;
    for (char *line = strtok_r(raw, "\r\n", &save); line; line = strtok_r(NULL, "\r\n", &save)) {
        int n;
        if (line[0] == '[') {
            char *end = strchr(line, ']');
            size_t sl = end ? (size_t)(end - line - 1) : 0;
            if (sl >= sizeof(section)) {
                sl = sizeof(section) - 1;
            }
            memcpy(section, line + 1, sl);
            section[sl] = '\0';
            n = snprintf(out + pos, written + 1 - pos, "%s\n", line);
        } else {
            char *eq = strstr(line, " = ");
            char key[96] = "";
            if (eq) {
                snprintf(key, sizeof(key), "%s:%.*s", section, (int)(eq - line), line);
            }
            if (eq && is_secret(key)) {
                n = snprintf(out + pos, written + 1 - pos, "%.*s = ***\n", (int)(eq - line), line);
            } else {
                n = snprintf(out + pos, written + 1 - pos, "%s\n", line);
            }
        }
        if (n < 0 || (size_t)n >= written + 1 - pos) {
            break;
        }
        pos += (size_t)n;
    }
    out[pos] = '\0';
    free(raw);
    s_report = out;
}

/* Връща старите стойности: oldIni (ключ = стара стойност) и изтрива ключовете, които ги нямаше. */
static void restore(const char *old_ini, const char *erase)
{
    if (old_ini && old_ini[0]) {
        if (cfg_import((char *)old_ini, strlen(old_ini)) != ESP_OK) {
            ESP_LOGE(TAG, "restore: import of old values failed");
        }
    }
    if (erase && erase[0]) {
        char buf[ERASE_MAX];
        strncpy(buf, erase, sizeof(buf) - 1);
        buf[sizeof(buf) - 1] = '\0';
        char *save = NULL;
        for (char *k = strtok_r(buf, ",", &save); k; k = strtok_r(NULL, ",", &save)) {
            ESP_LOGI(TAG, "restore: erase %s", k);
            cfg_erase_key(k);
        }
    }
}

void remote_cfg_boot_guard(void)
{
    nvs_handle_t h;
    if (nvs_open(NVS_NS, NVS_READWRITE, &h) == ESP_OK) {
        nvs_get_s(h, "pending", s_pending, sizeof(s_pending));
        nvs_get_s(h, "result", s_result, sizeof(s_result));
        if (s_pending[0]) {
            uint8_t boots = 0;
            nvs_get_u8(h, "boots", &boots);
            /* Byteberry: спад/смяна на батерията не е знак, че новото не работи — не броим */
            esp_reset_reason_t rr = esp_reset_reason();
            if (rr != ESP_RST_POWERON && rr != ESP_RST_BROWNOUT) {
                boots++;
            }
            ESP_LOGW(TAG, "settings %s not confirmed yet (boot %u of %d)", s_pending, boots, REMOTE_CFG_MAX_UNCONFIRMED_BOOTS);
            if (boots > REMOTE_CFG_MAX_UNCONFIRMED_BOOTS) {
                char *old_ini = bb_alloc(OLD_MAX + 1);
                char erase[ERASE_MAX];
                if (old_ini) {
                    nvs_get_s(h, "old", old_ini, OLD_MAX + 1);
                }
                nvs_get_s(h, "erase", erase, sizeof(erase));
                ESP_LOGE(TAG, "no successful upload with settings %s -> restoring previous values", s_pending);
                restore(old_ini, erase);
                free(old_ini);
                snprintf(s_result, sizeof(s_result), "%s:rolledback", s_pending);
                nvs_set_str(h, "result", s_result);
                nvs_erase_key(h, "pending");
                nvs_erase_key(h, "old");
                nvs_erase_key(h, "erase");
                nvs_set_u8(h, "boots", 0);
                nvs_commit(h);
                nvs_close(h);
                /* старт наново като при включване (отделен флаг на remote_ota) — мрежата да тръгне със старите стойности */
                nvs_handle_t o;
                if (nvs_open("bb_rota", NVS_READWRITE, &o) == ESP_OK) {
                    nvs_set_u8(o, "fresh", 1);
                    nvs_commit(o);
                    nvs_close(o);
                }
                session_log_close_for_sleep();
                esp_restart();
            }
            nvs_set_u8(h, "boots", boots);
            nvs_commit(h);
        }
        nvs_close(h);
    }
    build_report();
}

void remote_cfg_offer(const char *id, const char *ini)
{
    if (!id || !ini || !id[0] || !ini[0] || strlen(id) >= ID_MAX) {
        return;
    }
    if (strcmp(id, s_pending) == 0) {
        return; /* вече е на проба */
    }
    size_t il = strlen(id);
    if (strncmp(s_result, id, il) == 0 && s_result[il] == ':') {
        return; /* вече е приложена или върната */
    }
    if (s_offer_ini) {
        free(s_offer_ini);
    }
    s_offer_ini = bb_alloc(strlen(ini) + 1);
    if (!s_offer_ini) {
        return;
    }
    strcpy(s_offer_ini, ini);
    strcpy(s_offer_id, id);
    ESP_LOGI(TAG, "settings change %s offered (%u bytes)", id, (unsigned)strlen(ini));
}

void remote_cfg_mark_good(void)
{
    if (!s_pending[0] || s_applied_this_boot) {
        return; /* потвърждава се само в събуждане СЛЕД прилагането */
    }
    nvs_handle_t h;
    if (nvs_open(NVS_NS, NVS_READWRITE, &h) != ESP_OK) {
        return;
    }
    ESP_LOGI(TAG, "settings %s confirmed", s_pending);
    snprintf(s_result, sizeof(s_result), "%s:applied", s_pending);
    nvs_set_str(h, "result", s_result);
    nvs_erase_key(h, "pending");
    nvs_erase_key(h, "old");
    nvs_erase_key(h, "erase");
    nvs_set_u8(h, "boots", 0);
    nvs_commit(h);
    nvs_close(h);
    s_pending[0] = '\0';
}

static void set_result_failed(const char *id, const char *why)
{
    ESP_LOGE(TAG, "settings %s not applied: %s", id, why);
    snprintf(s_result, sizeof(s_result), "%s:failed", id);
    nvs_handle_t h;
    if (nvs_open(NVS_NS, NVS_READWRITE, &h) == ESP_OK) {
        nvs_set_str(h, "result", s_result);
        nvs_commit(h);
        nvs_close(h);
    }
}

void remote_cfg_run_pending(void)
{
    if (!s_offer_ini) {
        return;
    }
    char id[ID_MAX];
    strcpy(id, s_offer_id);
    char *ini = s_offer_ini;
    s_offer_ini = NULL;

    if (s_pending[0]) {
        /* предишна промяна още е на проба (приложена в това събуждане) — новата идва със следващата снимка */
        ESP_LOGW(TAG, "settings %s waits: %s still on trial", id, s_pending);
        free(ini);
        return;
    }
    dictionary *d = iniparser_load_ex(ini, strlen(ini));
    if (!d) {
        set_result_failed(id, "unreadable");
        free(ini);
        return;
    }

    /* старите стойности на ключовете, които се сменят */
    char *old_ini = bb_alloc(OLD_MAX + 1);
    char erase[ERASE_MAX] = "";
    char *val = bb_alloc(VAL_MAX);
    bool ok = old_ini && val;
    size_t pos = 0;
    if (ok) {
        pos = (size_t)snprintf(old_ini, OLD_MAX + 1, "[Hardware]\nmodel = NE101\n");
    }
    int changed = 0;
    for (int n = 0; ok && n < d->size; n++) {
        const char *key = d->key[n];
        if (!key || !d->val[n] || !strchr(key, ':') || strcmp(key, "Hardware:model") == 0) {
            continue;
        }
        if (strlen(key) > 15) { /* NVS: ключ до 15 знака */
            ok = false;
            break;
        }
        changed++;
        cfg_get_str(key, val, VAL_MAX, "\x01");
        if (strcmp(val, "\x01") == 0) {
            size_t el = strlen(erase);
            if (el + strlen(key) + 2 >= sizeof(erase)) {
                ok = false;
                break;
            }
            snprintf(erase + el, sizeof(erase) - el, "%s%s", el ? "," : "", key);
            continue;
        }
        const char *colon = strchr(key, ':');
        int w = snprintf(old_ini + pos, OLD_MAX + 1 - pos, "[%.*s]\n%s = \"%s\"\n", (int)(colon - key), key, colon + 1, val);
        if (w < 0 || (size_t)w >= OLD_MAX + 1 - pos) {
            ok = false;
            break;
        }
        pos += (size_t)w;
    }
    iniparser_freedict(d);
    free(val);
    if (!ok || changed == 0) {
        set_result_failed(id, changed == 0 ? "empty" : "too large or bad key");
        free(old_ini);
        free(ini);
        return;
    }

    /* първо записваме как да се върнем, после прилагаме */
    nvs_handle_t h;
    if (nvs_open(NVS_NS, NVS_READWRITE, &h) != ESP_OK) {
        free(old_ini);
        free(ini);
        return;
    }
    nvs_set_str(h, "old", old_ini);
    nvs_set_str(h, "erase", erase);
    nvs_set_str(h, "pending", id);
    nvs_set_u8(h, "boots", 0);
    if (nvs_commit(h) != ESP_OK) {
        nvs_close(h);
        set_result_failed(id, "nvs");
        free(old_ini);
        free(ini);
        return;
    }
    if (cfg_import(ini, strlen(ini)) != ESP_OK) {
        restore(old_ini, erase); /* частично приложено — връщаме веднага */
        nvs_erase_key(h, "pending");
        nvs_erase_key(h, "old");
        nvs_erase_key(h, "erase");
        nvs_commit(h);
        nvs_close(h);
        set_result_failed(id, "import");
        free(old_ini);
        free(ini);
        return;
    }
    nvs_close(h);
    strcpy(s_pending, id);
    s_applied_this_boot = true;
    ESP_LOGI(TAG, "settings %s applied (%d keys), on trial until a later upload succeeds", id, changed);
    free(old_ini);
    free(ini);
}

const char *remote_cfg_report(void)
{
    return s_report;
}

const char *remote_cfg_pending(void)
{
    return s_pending[0] ? s_pending : NULL;
}

const char *remote_cfg_result(void)
{
    return s_result[0] ? s_result : NULL;
}
