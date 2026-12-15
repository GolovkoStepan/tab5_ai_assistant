// Напоминания на SD: /reminders.json. Логика и формат — в util/.
//
// Файл лежит в корне карты, а не в /notes: напоминание — не документ архива.
// Документы читает модель через инструменты, и «почистить фильтр через 90
// дней» в архиве искалось бы как заметка. Это разные вещи: архив — знания,
// напоминания — сроки.

#include "hw/reminder_store.h"

#include <SD_MMC.h>
#include <esp_heap_caps.h>
#include <esp_log.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <new>

#include "hw/clock.h"
#include "util/reminder_json.h"

namespace hw {
namespace {

constexpr const char* kTag = "reminders";

/// Файл в корне карты. Путь от точки монтирования, как у config.json.
constexpr const char* kPath = "/reminders.json";
constexpr const char* kTempPath = "/reminders.json.tmp";

}  // namespace

/// Выделить список в PSRAM при первом обращении.
///
/// Список — 7 КБ (64 записи по 112 байт). Глобальный объект хранилища с таким
/// полем в `.bss` отбирал бы эти 7 КБ у внутренней RAM, а её на плате и так
/// тесно: TLS-рукопожатие и SDIO-буферы C6 делят её же. Проверено 14.12.2026:
/// +12 КБ статики (список, системная инструкция, экран) — и запись голоса
/// стала спорадически падать на отправке тела (`send payload failed` через 30 с
/// ожидания TLS-записи), хотя старая прошивка проходила 10 из 10 раз.
///
/// Выделяем лениво, а не в конструкторе: глобальные конструкторы выполняются
/// до `initArduino()` и PSRAM ещё не подключена к куче. `begin()` зовётся из
/// `setup()` уже после неё.
bool ReminderStore::ensure_list()
{
    if (_list != nullptr) return true;
    _list = static_cast<reminder::List*>(heap_caps_malloc(sizeof(reminder::List), MALLOC_CAP_SPIRAM));
    if (_list == nullptr) {
        ESP_LOGW(kTag, "PSRAM недоступна — список напоминаний во внутренней RAM");
        _list = static_cast<reminder::List*>(malloc(sizeof(reminder::List)));
    }
    if (_list == nullptr) {
        ESP_LOGE(kTag, "нет памяти под список напоминаний");
        return false;
    }
    new (_list) reminder::List();
    return true;
}

reminder::List& ReminderStore::list()
{
    // Единственный случай, когда памяти не нашлось ни в PSRAM, ни в куче, —
    // падение платы от нехватки всего сразу. Остановиться здесь честнее, чем
    // разыменовать пустой указатель; но до этого места дело не доходит:
    // `begin()` вернул бы false, и инструменты получили бы nullptr.
    if (!ensure_list() && _list == nullptr) abort();
    return *_list;
}

bool ReminderStore::now(reminder::Moment* out)
{
    if (out == nullptr) return false;

    // Часы берём системные, как и везде: их выставляет hw::clock по NTP или
    // подхватывает из RTC при старте.
    const time_t now = time(nullptr);
    if (now < clock_sync::kMinValidEpoch) return false;

    struct tm t{};
    localtime_r(&now, &t);
    out->year = t.tm_year + 1900;
    out->month = t.tm_mon + 1;
    out->day = t.tm_mday;
    out->hour = t.tm_hour;
    out->minute = t.tm_min;
    return reminder::moment_valid(*out);
}

bool ReminderStore::begin()
{
    _skipped = 0;
    _loaded = false;
    _card_ok = false;
    if (!ensure_list()) return false;
    // memset, а не `*_list = reminder::List{}`: присваивание из временного
    // объекта положило бы 7 КБ на стек задачи (а стек задачи `loop` — 24 КБ,
    // и его уже один раз переполняло TLS-рукопожатие). _list — тривиальная
    // POD-структура, нули здесь и есть «пустой список».
    memset(_list, 0, sizeof(*_list));

    // Карта не смонтирована: open() в этом случае тоже вернёт false, и отличить
    // «файла ещё нет» от «карты нет» было бы нечем. Отличать надо: без карты
    // сохранить напоминание невозможно, и экран обязан сказать это словами, а
    // не показать пустой список как обычный.
    if (SD_MMC.totalBytes() == 0) {
        ESP_LOGW(kTag, "карта недоступна, напоминания не работают");
        return false;
    }
    _card_ok = true;

    File f = SD_MMC.open(kPath, FILE_READ);
    if (!f) {
        // Файла нет — это нормальное состояние первой загрузки.
        ESP_LOGI(kTag, "напоминаний нет (%s не найден)", kPath);
        _loaded = true;
        return true;
    }

    const size_t size = f.size();
    if (size == 0 || size >= reminder::json::kFileBytes) {
        f.close();
        ESP_LOGW(kTag, "файл напоминаний пуст или слишком велик (%u байт)", static_cast<unsigned>(size));
        return false;
    }

    // Буфер в PSRAM: 20 КБ — это заметная доля внутренней RAM задачи, а
    // напоминания читаются редко и не в горячем пути.
    char* buf = static_cast<char*>(heap_caps_malloc(reminder::json::kFileBytes, MALLOC_CAP_SPIRAM));
    if (buf == nullptr) buf = static_cast<char*>(malloc(reminder::json::kFileBytes));
    if (buf == nullptr) {
        f.close();
        ESP_LOGE(kTag, "нет памяти под файл напоминаний");
        return false;
    }

    const size_t n = f.read(reinterpret_cast<uint8_t*>(buf), size);
    f.close();
    if (n != size) {
        free(buf);
        ESP_LOGW(kTag, "прочитано %u из %u байт", static_cast<unsigned>(n), static_cast<unsigned>(size));
        return false;
    }

    const bool ok = reminder::json::parse(buf, n, *_list, &_skipped);
    free(buf);

    if (!ok) {
        // Файл не разобран и не перезаписывается: `ready()` остаётся false,
        // экран и агент скажут «файл не разобран», пока человек его не
        // поправит или не удалит. Иначе первое же сохранение затёрло бы
        // прежние записи.
        ESP_LOGW(kTag, "файл напоминаний не разобрался");
        return false;
    }

    if (_skipped > 0) {
        ESP_LOGW(kTag, "пропущено записей: %u из файла", static_cast<unsigned>(_skipped));
    }
    ESP_LOGI(kTag, "напоминаний: %u", static_cast<unsigned>(_list->count));
    _loaded = true;
    return true;
}

bool ReminderStore::save(char* err, size_t err_len)
{
    if (err != nullptr && err_len > 0) err[0] = '\0';
    if (!_loaded) {
        // begin() не прочитал файл (битый или нет карты): запись затёрла бы
        // прежние напоминания. Экран и агент это и так проверяют, но отказ
        // здесь — последняя страховка от молчаливой потери списка.
        if (err != nullptr && err_len > 0) snprintf(err, err_len, "напоминания не прочитаны — файл не перезаписываю");
        return false;
    }
    if (!ensure_list()) {
        if (err != nullptr && err_len > 0) snprintf(err, err_len, "нет памяти под файл напоминаний");
        return false;
    }

    // Буфер в PSRAM по той же причине, что и при чтении.
    char* buf = static_cast<char*>(heap_caps_malloc(reminder::json::kFileBytes, MALLOC_CAP_SPIRAM));
    if (buf == nullptr) buf = static_cast<char*>(malloc(reminder::json::kFileBytes));
    if (buf == nullptr) {
        if (err != nullptr && err_len > 0) snprintf(err, err_len, "нет памяти под файл напоминаний");
        return false;
    }

    const size_t n = reminder::json::write(*_list, buf, reminder::json::kFileBytes);
    if (n == 0) {
        free(buf);
        if (err != nullptr && err_len > 0) {
            snprintf(err, err_len, "напоминания не помещаются в файл (%u байт)",
                static_cast<unsigned>(reminder::json::kFileBytes));
        }
        return false;
    }

    File f = SD_MMC.open(kTempPath, FILE_WRITE);
    if (!f) {
        free(buf);
        if (err != nullptr && err_len > 0) snprintf(err, err_len, "не удалось создать %s", kTempPath);
        return false;
    }

    const size_t written = f.write(reinterpret_cast<const uint8_t*>(buf), n);
    f.close();
    free(buf);

    if (written != n) {
        SD_MMC.remove(kTempPath);
        if (err != nullptr && err_len > 0) {
            snprintf(err, err_len, "записано %u из %u байт", static_cast<unsigned>(written), static_cast<unsigned>(n));
        }
        return false;
    }

    // Rename поверх существующего файла на FAT32 не работает, поэтому старый
    // удаляется — но только ПОСЛЕ успешной записи .tmp: если замена не пройдёт,
    // новый текст останется в .tmp рядом, и его можно спасти руками. В
    // сообщении об отказе имя этого файла называется прямо, иначе человек
    // решит, что список потерян целиком.
    if (SD_MMC.exists(kPath)) SD_MMC.remove(kPath);
    if (!SD_MMC.rename(kTempPath, kPath)) {
        if (err != nullptr && err_len > 0) {
            snprintf(err, err_len, "не удалось заменить %s (новый список остался в %s)", kPath, kTempPath);
        }
        return false;
    }
    return true;
}

}  // namespace hw
