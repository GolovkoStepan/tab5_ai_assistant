// Напоминания в JSON: разбор и сборка. Тестируется на хосте.
//
// Почему свой разбор дат, а не sscanf("%d-%d-%d"). sscanf с `%d` принимает
// «2026-3-5» и «2026-03-05» одинаково, но так же он примет «2026-3-5junk»,
// молча остановившись на мусоре. Здесь строка проверяется целиком: поле даты
// либо ровно `ГГГГ-ММ-ДД`, либо запись пропускается. Ошибка в дате иначе
// превращается в напоминание «когда-нибудь».

#include "util/reminder_json.h"

#include <ArduinoJson.h>
#include <stdio.h>
#include <string.h>

namespace reminder {
namespace json {
namespace {

/// Экранировать строку для JSON. ArduinoJson делает это сам, но текст может
/// прийти уже с кавычками из поля ввода — доверять ему нельзя.
size_t json_escape_local(const char* src, char* out, size_t out_len)
{
    size_t n = 0;
    for (const char* p = src; *p != '\0'; ++p) {
        const unsigned char c = static_cast<unsigned char>(*p);
        const char* esc = nullptr;
        char buf[8];
        if (c == '"') {
            esc = "\\\"";
        } else if (c == '\\') {
            esc = "\\\\";
        } else if (c == '\n') {
            esc = "\\n";
        } else if (c < 0x20) {
            snprintf(buf, sizeof(buf), "\\u%04x", c);
            esc = buf;
        }

        if (esc != nullptr) {
            const size_t len = strlen(esc);
            if (n + len + 1 > out_len) return 0;
            memcpy(out + n, esc, len);
            n += len;
        } else {
            if (n + 2 > out_len) return 0;
            out[n++] = static_cast<char>(c);
        }
    }
    if (n + 1 > out_len) return 0;
    out[n] = '\0';
    return n;
}

}  // namespace

size_t write(const List& list, char* out, size_t out_len)
{
    if (out == nullptr || out_len == 0) return 0;

    size_t n = 0;
    auto put = [&](const char* s) -> bool {
        const size_t len = strlen(s);
        if (n + len + 1 > out_len) return false;
        memcpy(out + n, s, len);
        n += len;
        out[n] = '\0';
        return true;
    };

    if (!put("{\"reminders\":[")) return 0;

    for (size_t i = 0; i < list.count; ++i) {
        const Item& item = list.items[i];

        char due[24];
        if (format_iso_moment(
                item.year, item.month, item.day, item.hour, item.minute, item.has_time, due, sizeof(due)) == 0) {
            return 0;
        }

        // Текст экранируется во временный буфер: kMaxText * 2 с запасом на
        // удвоение кавычек и слэшей. Арена не нужна — запись редкая.
        char text[kMaxText * 2 + 8];
        if (json_escape_local(item.text, text, sizeof(text)) == 0) continue;

        char line[kBytesPerItem];
        int m = 0;
        if (item.archived) {
            char done[16];
            if (format_iso_date(item.done_year, item.done_month, item.done_day, done, sizeof(done)) == 0) {
                m = snprintf(line, sizeof(line), "%s{\"text\":\"%s\",\"due\":\"%s\",\"repeat\":%u,\"archived\":true}",
                    i == 0 ? "" : ",", text, due, static_cast<unsigned>(item.repeat_days));
            } else {
                m = snprintf(line, sizeof(line),
                    "%s{\"text\":\"%s\",\"due\":\"%s\",\"repeat\":%u,\"archived\":true,\"done\":\"%s\"}",
                    i == 0 ? "" : ",", text, due, static_cast<unsigned>(item.repeat_days), done);
            }
        } else if (item.done_year != 0) {
            char done[16];
            if (format_iso_date(item.done_year, item.done_month, item.done_day, done, sizeof(done)) > 0) {
                m = snprintf(line, sizeof(line), "%s{\"text\":\"%s\",\"due\":\"%s\",\"repeat\":%u,\"done\":\"%s\"}",
                    i == 0 ? "" : ",", text, due, static_cast<unsigned>(item.repeat_days), done);
            } else {
                m = snprintf(line, sizeof(line), "%s{\"text\":\"%s\",\"due\":\"%s\",\"repeat\":%u}", i == 0 ? "" : ",",
                    text, due, static_cast<unsigned>(item.repeat_days));
            }
        } else {
            m = snprintf(line, sizeof(line), "%s{\"text\":\"%s\",\"due\":\"%s\",\"repeat\":%u}", i == 0 ? "" : ",",
                text, due, static_cast<unsigned>(item.repeat_days));
        }

        if (m <= 0 || static_cast<size_t>(m) >= sizeof(line)) return 0;
        if (!put(line)) return 0;
    }

    if (!put("]}")) return 0;
    return n;
}

bool parse(const char* text, size_t len, List& out, size_t* skipped)
{
    if (skipped != nullptr) *skipped = 0;
    // memset, а не `out = List{}`: присваивание из временного объекта положило
    // бы 7 КБ на стек вызывающего (а `parse()` зовут и из `loop()` по `Ctrl+R`).
    // List — POD без конструкторов, нули и есть пустой список.
    memset(&out, 0, sizeof(out));
    if (text == nullptr || len == 0) return false;

    // Фильтр: ёмкость считается по числу записей в файле. Читать больше, чем
    // помещается в список, незачем — лишние записи просто пропускаются, и
    // человек увидит «показано 64 из N» (см. экран).
    JsonDocument doc;
    const DeserializationError err = deserializeJson(doc, text, len, DeserializationOption::NestingLimit(4));
    if (err) return false;

    JsonVariant root = doc.as<JsonVariant>();
    if (!root.is<JsonObjectConst>()) return false;

    JsonArrayConst arr = root["reminders"].as<JsonArrayConst>();
    if (arr.isNull()) return false;

    size_t bad = 0;
    for (JsonObjectConst obj : arr) {
        const char* txt = obj["text"] | "";
        const char* due = obj["due"] | "";
        const int repeat = obj["repeat"] | 0;
        const bool archived = obj["archived"] | false;
        const char* done = obj["done"] | "";

        Moment due_m{};
        bool due_has_time = false;
        if (txt[0] == '\0' || !parse_iso_moment(due, &due_m, &due_has_time) || repeat < 0 || repeat > kCycleLongest) {
            ++bad;
            continue;
        }
        // Длина текста проверяется в байтах, как её и хранит Item: 96 байт —
        // это 47 русских букв, и обрезать текст молча нельзя (обрезка
        // выглядела бы как конец фразы).
        if (strlen(txt) >= kMaxText) {
            ++bad;
            continue;
        }

        if (out.count >= kMaxReminders) {
            ++bad;
            continue;
        }

        Item& item = out.items[out.count];
        item = Item{};
        snprintf(item.text, sizeof(item.text), "%s", txt);
        item.year = static_cast<uint16_t>(due_m.year);
        item.month = static_cast<uint8_t>(due_m.month);
        item.day = static_cast<uint8_t>(due_m.day);
        item.has_time = due_has_time;
        item.hour = static_cast<uint8_t>(due_m.hour);
        item.minute = static_cast<uint8_t>(due_m.minute);
        item.repeat_days = static_cast<uint16_t>(repeat);
        item.archived = archived;

        int dy = 0;
        int dm = 0;
        int dd = 0;
        if (done[0] != '\0' && parse_iso_date(done, &dy, &dm, &dd)) {
            item.done_year = static_cast<uint16_t>(dy);
            item.done_month = static_cast<uint8_t>(dm);
            item.done_day = static_cast<uint8_t>(dd);
        }

        // Архивное без «done» — противоречие: разовое, отмеченное выполненным,
        // должно помнить когда. Считаем битым, иначе в списке появится
        // «сделано» без даты, и человек не поймёт, когда это было.
        if (item.archived && item.done_year == 0) {
            ++bad;
            continue;
        }

        ++out.count;
    }

    if (skipped != nullptr) *skipped = bad;
    return true;
}

}  // namespace json
}  // namespace reminder
