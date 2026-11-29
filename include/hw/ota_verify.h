#pragma once

// Годность прошивки после OTA на железе: RTC-память и esp_ota_ops.
//
// Правила (сколько попыток, когда подтверждать) — в `util/ota_verify.h`, где они
// покрыты тестами на хосте. Здесь только то, что без платы не проверить:
// переменная в RTC-памяти, вызовы `esp_ota_mark_app_valid_cancel_rollback()` и
// `esp_ota_mark_app_invalid_rollback_and_reboot()`.
//
// Почему счётчик в RTC-памяти, а не в NVS. `initArduino()` проверяет откат
// раньше, чем поднимает NVS (строки 319 и 336 в `esp32-hal-misc.c`), поэтому
// `Preferences` в этот момент недоступен. Секция `.rtc_noinit` на ESP32-P4
// помечена `NOLOAD` и переживает перезагрузку, включая перезагрузку после
// паники, — это единственное место, доступное достаточно рано.
//
// Почему не `verifyOta()`. Он вызывается внутри `initArduino()` до NVS, а нам
// нужно дождаться, пока экран отрисуется (это и есть признак живой прошивки).
// Поэтому `verifyRollbackLater()` возвращает `true` — то есть «я сам решу» —
// и решение принимается из `setup()` и `loop()`.

#include "util/ota_verify.h"

namespace hw {

class OtaVerify {
public:
    /// Учесть старт: прочитать счётчик из RTC, посчитать попытку.
    ///
    /// Вызывается в самом начале `setup()`, до всей остальной инициализации:
    /// если попытки исчерпаны, откатываться надо раньше, чем поднимать SD и
    /// Wi-Fi, иначе откат съест время, которое человек ждёт.
    otaverify::BootAction begin();

    /// Что решили на этом старте.
    otaverify::BootAction action() const { return _action; }

    /// Состояние, прочитанное из RTC (для экрана и журнала).
    const otaverify::State& state() const { return _state; }

    /// Откатиться на прежний слот и перезагрузиться. Не возвращается при успехе.
    ///
    /// @param err буфер для причины, если откат не удался
    /// @return false, только если откат невозможен (нет второго слота или он
    ///         не содержит рабочей прошивки) — тогда плата остаётся работать
    bool rollback_now(char* err, size_t err_len);

    /// Подтвердить образ: вызывается после того, как экран прожил N секунд.
    ///
    /// Повторный вызов безопасен и ничего не делает.
    void confirm();

    /// Образ уже подтверждён в этой загрузке.
    bool confirmed() const { return _state.confirmed; }

    /// Нужно ли ещё подтверждать (образ запущен после OTA и не подтверждён).
    bool needs_confirm() const { return !_state.confirmed && _state.boots > 0; }

private:
    otaverify::State _state;
    otaverify::BootAction _action = otaverify::BootAction::Normal;
    bool _confirm_called = false;
};

}  // namespace hw
