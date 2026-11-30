// Можно ли начинать запись прошивки при текущем питании — без железа.
//
// Подробности и зачем это отдельный модуль — в include/util/ota_guard.h.

#include "util/ota_guard.h"

#include <stdio.h>

namespace otaguard {

Verdict check(const PowerState& p, uint8_t warn_pct)
{
    // Аккумулятора нет: плата живёт от USB, и обрыв записи ей не грозит —
    // отключать нечего. Это не «разрешим на всякий случай», а факт,
    // установленный правилом Р-034 по току и напряжению.
    if (p.battery_absent) return Verdict::Ok;

    // Идёт заряд — значит кабель подключён. Процент при этом недостоверен
    // (Р-016), поэтому смотреть на него бессмысленно: 100 % там пишет сама
    // плата, и именно поэтому порядок проверок важен.
    if (p.charging) return Verdict::Ok;

    if (p.level < 0 || p.level > 100) return Verdict::Unknown;

    // Сравнение «строго выше порога»: порог 20 — это «на 20 % уже пора
    // садиться за зарядку», то есть запись на 3 МиБ на нём начинать не надо.
    // Уровень `Warn` в power_guard срабатывает при проценте <= порога, и
    // здесь граница та же — иначе баннер требовал бы зарядку, а обновление
    // всё ещё начиналось бы.
    if (p.level <= static_cast<int>(warn_pct)) return Verdict::BatteryLow;

    return Verdict::Ok;
}

const char* message(Verdict v)
{
    switch (v) {
    case Verdict::Ok: break;
    case Verdict::BatteryLow: return "Батарея садится — запись не начата, подключите зарядку";
    case Verdict::Unknown: return "";
    }
    return "";
}

const char* reason(Verdict v, const PowerState& p, uint8_t warn_pct, char* out, size_t out_len)
{
    if (out == nullptr || out_len == 0) return "";

    switch (v) {
    case Verdict::Ok:
        if (p.battery_absent) {
            snprintf(out, out_len, "аккумулятора нет, питание от USB");
        } else if (p.charging) {
            snprintf(out, out_len, "идёт заряд — кабель подключён");
        } else {
            snprintf(out, out_len, "заряд %d %%, это выше порога %u %%", p.level, static_cast<unsigned>(warn_pct));
        }
        break;
    case Verdict::BatteryLow:
        snprintf(
            out, out_len, "заряд %d %%, порог %u %% — подключите зарядку", p.level, static_cast<unsigned>(warn_pct));
        break;
    case Verdict::Unknown: snprintf(out, out_len, "процент заряда недостоверен и заряд не идёт — решайте сами"); break;
    }
    return out;
}

}  // namespace otaguard
