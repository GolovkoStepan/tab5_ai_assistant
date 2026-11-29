// Годность прошивки после OTA на железе.
//
// Правила — в util/ota_verify (тесты на хосте), здесь RTC-память и esp_ota_ops.

#include "hw/ota_verify.h"

#include <Arduino.h>
#include <esp_attr.h>
#include <esp_ota_ops.h>
#include <string.h>

#include "version.h"

extern "C" {
// Своё определение: штатное слабое — заглушка `return true`, из-за которой
// образ подтверждался бы сразу и откат не наступил бы никогда.
bool verifyRollbackLater();
}

bool verifyRollbackLater()
{
    // true — «я решу сам, прикладной код». false означало бы «решай прямо
    // сейчас, внутри initArduino», где ещё нет ни NVS, ни экрана, а значит и
    // признака живой прошивки. Решение принимает hw::OtaVerify.
    return true;
}

namespace hw {
namespace {

/// Состояние попыток в RTC-памяти.
///
/// `RTC_NOINIT_ATTR` — секция `.rtc_noinit`, помеченная в линкер-скрипте P4 как
/// `NOLOAD`: при старте не заливается, значение переживает перезагрузку, в том
/// числе перезагрузку после паники. Проверено по `sections.ld` 27.11.2026.
///
/// Выровнено на 4 байта: ARM/RISC-V при невыровненном доступе к 32-битному полю
/// (магия) упадут, а паника в этом месте превратилась бы в цикл.
RTC_NOINIT_ATTR otaverify::State g_state;

}  // namespace

otaverify::BootAction OtaVerify::begin()
{
    // Копируем из RTC в объект: дальше работаем с обычной памятью, а обратно
    // пишем только то, что действительно изменилось.
    _state = g_state;

    // Прочитать состояние раздела: если образ даже не в PENDING_VERIFY, откат
    // невозможен в принципе (esp_ota_mark_app_invalid_rollback_and_reboot
    // вернёт ESP_ERR_OTA_ROLLBACK_INVALID_STATE). Это не ошибка — просто
    // нечего подтверждать: обычная работа, а не OTA. И счётчик попыток в этом
    // случае трогать нельзя: иначе каждая загрузка съедала бы попытку, и через
    // три включения исправная плата сочла бы себя нерабочей. Именно это и
    // случилось на живой плате 28.11.2026 — правило вынесено в
    // `otaverify::for_partition`, где его проверяет тест.
    const esp_partition_t* running = esp_ota_get_running_partition();
    esp_ota_img_states_t ota_state = ESP_OTA_IMG_UNDEFINED;
    const bool state_known = running != nullptr && esp_ota_get_state_partition(running, &ota_state) == ESP_OK;
    const bool pending = state_known && ota_state == ESP_OTA_IMG_PENDING_VERIFY;

    _action = otaverify::for_partition(pending, _state, APP_VERSION);

    // Всё, что мы посчитали, пишем обратно сразу: если прошивка упадёт через
    // секунду, счётчик уже должен быть на месте, иначе следующий старт увидит
    // «попыток не было» и цикл не кончится никогда.
    g_state = _state;

    return _action;
}

bool OtaVerify::rollback_now(char* err, size_t err_len)
{
    const esp_err_t rc = esp_ota_mark_app_invalid_rollback_and_reboot();

    // Успешный вызов не возвращается: плата перезагружается в прежний слот.
    // Дошли сюда — откат не удался, и об этом надо сказать честно: дальше
    // остаётся только кабель.
    if (err != nullptr && err_len > 0) {
        snprintf(err, err_len, "откат не удался (код %d) — нужен кабель", static_cast<int>(rc));
    }
    return false;
}

void OtaVerify::confirm()
{
    if (_confirm_called) return;
    if (_state.confirmed) return;

    const esp_partition_t* running = esp_ota_get_running_partition();
    if (running == nullptr) return;

    esp_ota_img_states_t ota_state = ESP_OTA_IMG_UNDEFINED;
    if (esp_ota_get_state_partition(running, &ota_state) != ESP_OK) return;

    // Подтверждаем только образ, который ждёт подтверждения. Если он уже
    // подтверждён (или это не OTA-запуск), вызов вернул бы ошибку и оставил
    // бы в журнале пугающую строку на ровном месте.
    if (ota_state != ESP_OTA_IMG_PENDING_VERIFY) {
        _confirm_called = true;
        return;
    }

    _confirm_called = true;
    if (esp_ota_mark_app_valid_cancel_rollback() != ESP_OK) {
        // Не подтвердили — счётчик в RTC останется, и после перезагрузки плата
        // попробует откатиться. Это лучше, чем сделать вид, что всё хорошо.
        return;
    }

    otaverify::mark_confirmed(_state);
    g_state = _state;
}

}  // namespace hw
