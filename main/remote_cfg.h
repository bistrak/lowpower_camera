/**
 * Byteberry: дистанционна промяна на настройките на камерата с автоматично връщане.
 *
 * Платформата отговаря на снимка с {"config":{"id":"…","ini":"[img]\nquality = 12\n…"}} — само
 * променените ключове. Камерата запомня старите им стойности, прилага новите (cfg_import) и ги смята
 * „на проба“, докато не изпрати успешно снимка в ПОСЛЕДВАЩО събуждане (Wi-Fi, адрес и т.н. важат
 * от следващото събуждане). Ако REMOTE_CFG_MAX_UNCONFIRMED_BOOTS събуждания подред не успее —
 * връща старите стойности и рестартира.
 *
 * Със всяка снимка камерата праща текущите си настройки (паролите и ключовете — скрити),
 * id на промяната на проба (cfgPending) и резултата от последната (cfgResult: "<id>:applied|rolledback|failed").
 */
#ifndef REMOTE_CFG_H
#define REMOTE_CFG_H

#include <stdbool.h>

#ifndef REMOTE_CFG_MAX_UNCONFIRMED_BOOTS
#define REMOTE_CFG_MAX_UNCONFIRMED_BOOTS 4
#endif

#ifdef __cplusplus
extern "C" {
#endif

/** Рано при стартиране (след cfg_init, в главната задача): връща назад при нужда, снима настройките за доклада. */
void remote_cfg_boot_guard(void);

/** Отговорът на платформата съдържа промяна. */
void remote_cfg_offer(const char *id, const char *ini);

/** След успешно изпращане: потвърждава промяна, приложена в предишно събуждане. */
void remote_cfg_mark_good(void);

/** След успешно изпращане: прилага предложената промяна (ако има). */
void remote_cfg_run_pending(void);

/** Текущите настройки (INI, паролите скрити) — NULL ако няма. Валидно до края на събуждането. */
const char *remote_cfg_report(void);
/** id на промяната на проба или NULL. */
const char *remote_cfg_pending(void);
/** "<id>:applied|rolledback|failed" за последната промяна или NULL. */
const char *remote_cfg_result(void);

#ifdef __cplusplus
}
#endif

#endif /* REMOTE_CFG_H */
