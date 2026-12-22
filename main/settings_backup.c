/**
 * Byteberry: резервно копие на настройките (виж settings_backup.h).
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <sys/stat.h>
#include "esp_log.h"
#include "esp_heap_caps.h"
#include "esp_rom_crc.h"
#include "nvs.h"
#include "config.h"
#include "ota.h"
#include "storage.h"
#include "remote_cfg.h"
#include "settings_backup.h"

#define TAG "-->BACKUP"
#define NVS_NS "bb_bak"                       /* в основния NVS дял, отделно от настройките ("cfg") */
#define CFG_PART "cfg"
#define USER_NS "userspace"
#define FACTORY_NS "factoryspace"
#define FILE_PATH STORAGE_ROOT "/bb_settings.ini"
#define FILE_TMP  STORAGE_ROOT "/bb_settings.tmp"
#define FACT_PATH STORAGE_ROOT "/bb_factory.ini"
#define BUF_MAX OTA_CFG_MAX_SIZE
#define NVS_COPY_MAX 3900                     /* второто копие в NVS — само ако се събира */
#define MIN_USER_KEYS 3                       /* под толкова ключа приемаме, че настройките липсват */

static void *bb_alloc(size_t n)
{
    void *p = heap_caps_malloc(n, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    return p ? p : malloc(n);
}

static int count_str_keys(const char *ns)
{
    int n = 0;
    nvs_iterator_t it = NULL;
    esp_err_t r = nvs_entry_find(CFG_PART, ns, NVS_TYPE_STR, &it);
    while (r == ESP_OK) {
        n++;
        r = nvs_entry_next(&it);
    }
    nvs_release_iterator(it);
    return n;
}

static bool write_file(const char *path, const char *data, size_t len)
{
    FILE *f = fopen(FILE_TMP, "w");
    if (!f) {
        return false;
    }
    bool ok = fwrite(data, 1, len, f) == len;
    ok = (fflush(f) == 0) && ok;
    fsync(fileno(f));
    fclose(f);
    if (!ok) {
        unlink(FILE_TMP);
        return false;
    }
    unlink(path);
    return rename(FILE_TMP, path) == 0;
}

static char *read_file(const char *path, size_t *len)
{
    FILE *f = fopen(path, "r");
    if (!f) {
        return NULL;
    }
    char *buf = bb_alloc(BUF_MAX + 1);
    if (!buf) {
        fclose(f);
        return NULL;
    }
    size_t n = fread(buf, 1, BUF_MAX, f);
    fclose(f);
    buf[n] = '\0';
    *len = n;
    return buf;
}

/* Фабричните идентификатори (сериен номер, ключ...) — "key = value" на ред. */
static size_t export_factory(char *buf, size_t sz)
{
    nvs_handle_t h;
    if (nvs_open_from_partition(CFG_PART, FACTORY_NS, NVS_READONLY, &h) != ESP_OK) {
        return 0;
    }
    size_t pos = 0;
    nvs_iterator_t it = NULL;
    esp_err_t r = nvs_entry_find(CFG_PART, FACTORY_NS, NVS_TYPE_STR, &it);
    while (r == ESP_OK) {
        nvs_entry_info_t info;
        nvs_entry_info(it, &info);
        char val[256];
        size_t l = sizeof(val);
        if (nvs_get_str(h, info.key, val, &l) == ESP_OK && !strchr(val, '\n')) {
            int w = snprintf(buf + pos, sz - pos, "%s = %s\n", info.key, val);
            if (w < 0 || (size_t)w >= sz - pos) {
                break;
            }
            pos += (size_t)w;
        }
        r = nvs_entry_next(&it);
    }
    nvs_release_iterator(it);
    nvs_close(h);
    return pos;
}

static void restore_factory(void)
{
    size_t len = 0;
    char *data = read_file(FACT_PATH, &len);
    if (!data) {
        return;
    }
    nvs_handle_t h;
    if (nvs_open_from_partition(CFG_PART, FACTORY_NS, NVS_READWRITE, &h) == ESP_OK) {
        int restored = 0;
        char *save = NULL;
        for (char *line = strtok_r(data, "\n", &save); line; line = strtok_r(NULL, "\n", &save)) {
            char *eq = strstr(line, " = ");
            if (!eq) {
                continue;
            }
            *eq = '\0';
            size_t l = 0;
            if (nvs_get_str(h, line, NULL, &l) == ESP_ERR_NVS_NOT_FOUND) {
                nvs_set_str(h, line, eq + 3);
                restored++;
            }
        }
        if (restored) {
            nvs_commit(h);
            ESP_LOGW(TAG, "restored %d factory keys from backup", restored);
        }
        nvs_close(h);
    }
    free(data);
}

bool settings_backup_restore_if_needed(void)
{
    int have = count_str_keys(USER_NS);
    if (have >= MIN_USER_KEYS) {
        return false;
    }
    if (storage_ensure_mounted() != ESP_OK) {
        ESP_LOGE(TAG, "settings missing (%d keys) and storage not mounted", have);
        return false;
    }
    restore_factory();

    size_t len = 0;
    char *ini = read_file(FILE_PATH, &len);
    const char *from = "file";
    if (!ini || len == 0) {
        free(ini);
        ini = NULL;
        nvs_handle_t h;
        if (nvs_open(NVS_NS, NVS_READONLY, &h) == ESP_OK) {
            size_t l = 0;
            if (nvs_get_str(h, "ini", NULL, &l) == ESP_OK && l > 1) {
                ini = bb_alloc(l);
                if (ini && nvs_get_str(h, "ini", ini, &l) == ESP_OK) {
                    len = strlen(ini);
                    from = "nvs";
                } else {
                    free(ini);
                    ini = NULL;
                }
            }
            nvs_close(h);
        }
    }
    if (!ini) {
        ESP_LOGW(TAG, "settings missing (%d keys) and there is no backup", have);
        return false;
    }
    ESP_LOGW(TAG, "settings missing (%d keys) -> restoring from backup (%s, %u bytes)", have, from, (unsigned)len);
    esp_err_t r = cfg_import(ini, len);
    free(ini);
    if (r != ESP_OK) {
        ESP_LOGE(TAG, "restore failed");
        return false;
    }
    ESP_LOGW(TAG, "settings restored from backup");
    return true;
}

void settings_backup_save_if_changed(void)
{
    const char *p = remote_cfg_pending();
    if (p && p[0]) {
        return; /* настройки „на проба“ — копието се прави, когато се потвърдят */
    }
    if (count_str_keys(USER_NS) < MIN_USER_KEYS) {
        return; /* няма какво да пазим (и не презаписваме доброто копие с празно) */
    }
    char *buf = bb_alloc(BUF_MAX);
    if (!buf) {
        return;
    }
    size_t written = 0;
    if (cfg_export_userspace_ini(buf, BUF_MAX, &written) != ESP_OK || written == 0) {
        free(buf);
        return;
    }
    uint32_t crc = esp_rom_crc32_le(0, (const uint8_t *)buf, written);

    nvs_handle_t h;
    if (nvs_open(NVS_NS, NVS_READWRITE, &h) != ESP_OK) {
        free(buf);
        return;
    }
    uint32_t old = 0;
    nvs_get_u32(h, "crc", &old);
    struct stat st;
    bool file_ok = stat(FILE_PATH, &st) == 0 && st.st_size > 0;
    if (old == crc && file_ok) {
        nvs_close(h);
        free(buf);
        return;
    }
    bool ok = write_file(FILE_PATH, buf, written);
    if (written < NVS_COPY_MAX) {
        buf[written] = '\0';
        nvs_set_str(h, "ini", buf);
    } else {
        nvs_erase_key(h, "ini");
    }
    /* фабричните ключове — същия формат на отделен файл */
    size_t fl = export_factory(buf, BUF_MAX);
    if (fl > 0) {
        write_file(FACT_PATH, buf, fl);
    }
    if (ok) {
        nvs_set_u32(h, "crc", crc);
    }
    nvs_commit(h);
    nvs_close(h);
    free(buf);
    ESP_LOGI(TAG, "settings backup %s (%u bytes)", ok ? "saved" : "FAILED", (unsigned)written);
}

void settings_backup_clear(void)
{
    unlink(FILE_PATH);
    unlink(FACT_PATH);
    nvs_handle_t h;
    if (nvs_open(NVS_NS, NVS_READWRITE, &h) == ESP_OK) {
        nvs_erase_all(h);
        nvs_commit(h);
        nvs_close(h);
    }
    ESP_LOGW(TAG, "settings backup cleared (factory reset)");
}
