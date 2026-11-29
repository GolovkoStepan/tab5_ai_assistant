// Правила годности прошивки после OTA — без Arduino.
//
// Подробности и обоснование — в include/util/ota_verify.h.

#include "util/ota_verify.h"

#include <stdio.h>
#include <string.h>

namespace otaverify {
namespace {

void copy_version(char* dst, size_t dst_len, const char* src)
{
    if (dst == nullptr || dst_len == 0) return;
    size_t i = 0;
    if (src != nullptr) {
        while (i + 1 < dst_len && src[i] != '\0') {
            dst[i] = src[i];
            ++i;
        }
    }
    dst[i] = '\0';
}

}  // namespace

State fresh()
{
    State state;
    state.magic = kStateMagic;
    state.version[0] = '\0';
    state.boots = 0;
    state.confirmed = false;
    return state;
}

bool valid(const State& state)
{
    return state.magic == kStateMagic;
}

BootAction on_boot(State& state, const char* version)
{
    // Мусор в RTC-памяти — это не «много попыток», а «мы ничего не знаем».
    // Считаем, что попыток не было: иначе первая же перезагрузка после снятия
    // питания откатывала бы исправную прошивку.
    if (!valid(state)) {
        state = fresh();
    }

    const bool have_version = version != nullptr && version[0] != '\0';

    // Версия не известна — судить не о чем. Откат по неизвестной причине хуже,
    // чем запуск, который, возможно, работает.
    if (!have_version) {
        return BootAction::Normal;
    }

    // **Сначала версия, потом «подтверждена».** Обратный порядок — дефект,
    // найденный на плате 28.11.2026: после OTA на 1.2.2 плата стартовала из
    // нового слота, видела `confirmed = true` от прежней 1.2.0 и считала старт
    // обычным. То есть новая прошивка не подтверждалась и не считалась вовсе,
    // и откат вершил загрузчик по своим правилам — на втором старте вместо
    // третьего, а наш счётчик в этом не участвовал.
    //
    // Другая версия — другая сборка: её попытки и её подтверждение начинаются
    // с чистого листа.
    if (strcmp(state.version, version) != 0) {
        copy_version(state.version, sizeof(state.version), version);
        state.boots = 0;
        state.confirmed = false;
    }

    // Эта версия уже подтверждена — старт обычный, счётчик не трогаем.
    if (state.confirmed) {
        return BootAction::Normal;
    }

    // `boots` — сколько стартов этой версии уже сделано без подтверждения.
    // Этот старт добавляет ещё один.
    if (state.boots < kMaxUnconfirmedBoots) {
        ++state.boots;
        // Первый старт — обычная проверка; последний допустимый — «последний
        // шанс»: если и он не кончится подтверждением, следующий старт откатит.
        return state.boots == 1 ? BootAction::PendingVerify : BootAction::LastChance;
    }

    // Допустимые попытки исчерпаны: сколько бы раз плата ни перезагружалась,
    // счётчик выше не растёт (uint8_t переполнился бы и «много попыток» стало
    // бы «ноль попыток», то есть откат отменился бы сам собой).
    if (state.boots < kMaxUnconfirmedBoots + 1) ++state.boots;
    return BootAction::Rollback;
}

BootAction for_partition(bool pending, State& state, const char* version)
{
    // Обычная загрузка: загрузчик ничего не ждёт, откатывать нечего. Счётчик
    // не трогаем — иначе каждое включение платы съедало бы попытку, и через
    // три включения исправная прошивка сочла бы себя нерабочей. На живой плате
    // это и случилось: `ota check` после третьей загрузки сказал бы «откат».
    if (!pending) {
        // Состояние от прошлой неудачной попытки (образ откатился, а счётчик
        // остался) не должно тянуться дальше: текущая прошивка работает.
        if (should_rollback(state)) state = fresh();
        return BootAction::Normal;
    }
    return on_boot(state, version);
}

void mark_confirmed(State& state)
{
    state.magic = kStateMagic;
    state.confirmed = true;
    state.boots = 0;
}

bool should_rollback(const State& state)
{
    return valid(state) && !state.confirmed && state.boots > kMaxUnconfirmedBoots;
}

size_t rollback_reason(const State& state, char* out, size_t out_len)
{
    if (out == nullptr || out_len == 0) return 0;

    (void)state;
    int n = snprintf(out, out_len, "прошивка не подтвердилась за %u старта — возвращаю прежнюю",
        static_cast<unsigned>(kMaxUnconfirmedBoots));
    if (n <= 0) {
        out[0] = '\0';
        return 0;
    }
    if (static_cast<size_t>(n) >= out_len) return out_len - 1;
    return static_cast<size_t>(n);
}

}  // namespace otaverify
