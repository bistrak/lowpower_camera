#ifndef SESSION_LOG_H
#define SESSION_LOG_H

#include "esp_err.h"
#include "esp_http_server.h"

/** Number of boot sessions to keep on LittleFS (session_log_0 = current ... _{N-1} = oldest). */
#ifndef SESSION_LOG_BOOT_SLOTS
#define SESSION_LOG_BOOT_SLOTS 12  /* Byteberry: ~1 денонощие при снимка на 2 часа */
#endif

#ifdef __cplusplus
extern "C" {
#endif

/**
 * Rotate session_log_{0..N-1}.txt (drop oldest), then open session_log_0.txt for this boot
 * and mirror ESP_LOG output to it (and UART).
 */
void session_log_init(void);

/** Flush current session log file to flash (call before deep sleep / power-down paths). */
void session_log_flush(void);

/**
 * Pause writer for file stat/read:
 * - takes the internal mutex
 * - flush+fsync+closes current writer (slot0)
 * Mutex is kept held until resume.
 * @return true if paused successfully (mutex held)
 */
bool session_log_pause_for_stat(void);

/**
 * Resume writer after session_log_pause_for_stat().
 * Reopen slot0 with "a" and release mutex.
 */
void session_log_resume_after_stat(bool paused);

/**
 * Close writer before deep sleep (flush+fsync+fclose). No reopen.
 */
void session_log_close_for_sleep(void);

/**
 * Close log file and restore default esp_log output (call before LittleFS format/unmount).
 */
void session_log_detach(void);

/**
 * HTTP GET: send merged logs (oldest boot -> newest) as text/plain attachment (chunked).
 */
esp_err_t session_log_http_export(httpd_req_t *req);

/**
 * Byteberry: text of the previous boot sessions (slots N-1 .. 1, older -> newer), at most max_bytes
 * (the newest part is kept). Caller frees the result. NULL if there is nothing.
 * The current boot (slot 0) is not included: it is still being written and ends up in the next upload.
 */
char *session_log_collect_previous(size_t max_bytes, size_t *out_len);

#ifdef __cplusplus
}
#endif

#endif /* SESSION_LOG_H */
