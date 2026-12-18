/**
 * Byteberry: дистанционно обновяване на фърмуера и предпазител при неуспешна версия.
 *
 * Платформата отговаря на всяко изпращане (webhook) с JSON. Ако за камерата е избрана друга версия,
 * отговорът съдържа {"ota":{"version":"NE101_V1.9-bb2","url":"https://...bin"}}. Камерата сваля файла
 * след успешното изпращане на снимката, проверява версията в него и рестартира в новата.
 *
 * Предпазител: новата версия е „на проба“, докато не изпрати успешно снимка. Ако след
 * REMOTE_OTA_MAX_UNCONFIRMED_BOOTS събуждания все още не е изпратила нищо, камерата се връща
 * към предишната версия.
 */
#ifndef REMOTE_OTA_H
#define REMOTE_OTA_H

#include <stdbool.h>

#ifndef REMOTE_OTA_MAX_UNCONFIRMED_BOOTS
#define REMOTE_OTA_MAX_UNCONFIRMED_BOOTS 8
#endif
#ifndef REMOTE_OTA_MIN_BATTERY
#define REMOTE_OTA_MIN_BATTERY 25   /* % — под това не обновяваме */
#endif

#ifdef __cplusplus
extern "C" {
#endif

/** Рано при стартиране (след cfg_init): брои събужданията на непотвърдена версия и връща назад при нужда. */
void remote_ota_boot_guard(void);

/** true веднъж след обновяване/връщане: тогава стартът се третира като включване (а не като настройки). */
bool remote_ota_take_fresh_boot(void);

/** Отговорът на платформата предлага версия (url + version). */
void remote_ota_offer(const char *url, const char *version);

/** След успешно изпращане: потвърждава текущата версия. */
void remote_ota_mark_good(void);

/** След успешно изпращане: ако има предложена версия — сваля я и рестартира (при успех не се връща). */
void remote_ota_run_pending(void);

/** "pending" (на проба), "rolledback" (току-що върната) или NULL — за полето fwStatus. */
const char *remote_ota_status(void);

#ifdef __cplusplus
}
#endif

#endif /* REMOTE_OTA_H */
