// Инструменты напоминаний: схемы и обработчики. Без Arduino — тесты на хосте.
//
// Каждый обработчик решает три вопроса: что взять из аргументов, что вернуть
// модели, каким текстом объяснить отказ. Текст отказа — часть контракта: живой
// прогон (Р-025) показал, что модель исправляется по подсказке с примером
// правильного значения.
//
// **Напоминание считается созданным только после записи на карту.** Если
// `save()` отказал, запись убирается из списка и модель получает ошибку.
// Обратный порядок («сказать „поставил“, а потом сохранять») оставил бы
// человека с напоминанием, которого нет: он узнал бы об этом через три месяца.

#include "util/reminder_tools.h"

#include <stdarg.h>
#include <stdio.h>
#include <string.h>

#include "util/reminder.h"
#include "util/reminder_api.h"

namespace remindtools {

namespace schema {

/// Схемы — **только тело функции**, без внешних `{"type":"function","function":…}`:
/// их добавляет `tools::Registry::build_tools_json` при сборке запроса. Внешняя
/// обёртка здесь дала бы двойное вложение, сервер ответил бы 400 «validation
/// errors … [host]», а прошивка показала бы «Модель вернула пустой ответ» — то
/// есть инструмент молча пропал бы из чата (поймано на плате 14.12.2026).
const char* kSetReminder = R"json({
  "name": "set_reminder",
  "description": "Поставить напоминание. Время считай САМ от текущего момента: он назван в системном сообщении («Сейчас на устройстве …»). Если просят «через 2 минуты» или «в 18:00» — передай дату со временем; если «15 марта» — только дату. Напоминание показывает баннер на устройстве, когда оно включено; сам написать или позвонить устройство не может. Для повтора укажи число дней: 90 — раз в три месяца, 365 — раз в год.",
  "parameters": {
    "type": "object",
    "properties": {
      "text": {
        "type": "string",
        "description": "Что сделать, коротко и по-русски: «почистить фильтр очистителя воздуха». Не длиннее 47 русских букв — дальше текст не влезет в строку списка."
      },
      "due": {
        "type": "string",
        "description": "Срок. День: ГГГГ-ММ-ДД, например \"2026-03-15\" — напоминание на весь этот день. День и время: ГГГГ-ММ-ДДTЧЧ:ММ, например \"2026-03-15T14:30\" — напоминание в конкретную минуту (так ставится «через 2 минуты»). Время местное, без часового пояса."
      },
      "repeat": {
        "type": "integer",
        "description": "Повтор в днях: 90 — каждые три месяца, 365 — каждый год. Не указывай или 0 для разового напоминания. С повторением время суток сохраняется."
      }
    },
    "required": ["text", "due"]
  }
})json";

const char* kListReminders = R"json({
  "name": "list_reminders",
  "description": "Показать напоминания человека: что и когда пора сделать и что уже просрочено. Вызывай, когда спрашивают «что мне скоро делать», «какие у меня напоминания».",
  "parameters": {
    "type": "object",
    "properties": {}
  }
})json";

const char* kCompleteReminder = R"json({
  "name": "complete_reminder",
  "description": "Отметить напоминание выполненным: «фильтр поменял», «сделал». Разовое напоминание уйдёт в выполненные, повторяющееся сдвинется на следующий срок.",
  "parameters": {
    "type": "object",
    "properties": {
      "text": {
        "type": "string",
        "description": "Текст напоминания так, как он есть в списке (достаточно части, регистр не важен), например \"фильтр\"."
      }
    },
    "required": ["text"]
  }
})json";

const char* kDeleteReminder = R"json({
  "name": "delete_reminder",
  "description": "Удалить напоминание из списка совсем: «убери напоминание про фильтр», «отмени напоминание». В отличие от complete_reminder запись не остаётся в выполненных.",
  "parameters": {
    "type": "object",
    "properties": {
      "text": {
        "type": "string",
        "description": "Текст напоминания так, как он есть в списке (достаточно части, регистр не важен), например \"фильтр\"."
      }
    },
    "required": ["text"]
  }
})json";

}  // namespace schema

namespace {

using remindapi::Store;

Store* store_of(tools::Context& ctx)
{
    return static_cast<Store*>(ctx.reminders);
}

Store* require_store(tools::Context& ctx)
{
    Store* s = store_of(ctx);
    if (s == nullptr)
        tools::set_error(ctx, "напоминания недоступны: нет SD-карты или файл /reminders.json не разобран");
    return s;
}

/// Текущий момент из контекста: `now_iso` — «2026-03-15T12:00:00+03:00».
///
/// Считает его не прошивка, а вызывающий (ChatScreen читает часы): у инструмента
/// нет доступа к часам, и второй источник времени разошёлся бы с первым. Если
/// время не выставлено, состояние не посчитать — тогда честно говорим об этом,
/// а не рисуем «просрочено на 20000 дней» от 1970 года.
///
/// Берутся первые 16 символов: «2026-03-15T12:00». Секунды и смещение не нужны
/// — срок задаётся минутой, а минута в `now_iso` уже местная.
bool now(tools::Context& ctx, reminder::Moment* out)
{
    if (ctx.now_iso == nullptr || out == nullptr) return false;

    char moment[20];
    snprintf(moment, sizeof(moment), "%.16s", ctx.now_iso);

    bool has_time = false;
    reminder::Moment parsed{};
    if (!reminder::parse_iso_moment(moment, &parsed, &has_time) || !has_time) {
        // Часы могли отдать только дату (например, ручной ввод) — этого хватит:
        // решение о срочности принимается по дню, а минута 0 не сделает
        // «просрочено» там, где его нет.
        char date[16];
        snprintf(date, sizeof(date), "%.10s", ctx.now_iso);
        return reminder::parse_iso_date(date, &parsed.year, &parsed.month, &parsed.day);
    }

    *out = parsed;
    return true;
}

}  // namespace

// --- set_reminder -----------------------------------------------------------

namespace {

bool set_reminder(const char* args, size_t args_len, tools::Context& ctx)
{
    Store* store = require_store(ctx);
    if (store == nullptr) return false;

    char text[reminder::kMaxText];
    if (!tools::arg_string(args, args_len, "text", text, sizeof(text))) {
        // Две разные причины одного `false`: поля нет (или оно не строка) и
        // поле есть, но длиннее буфера. Вторую надо назвать словами: иначе
        // модель правит аргументы, которые и так верные, и повторяет то же
        // самое, а человек видит «инструмент сломался».
        if (tools::arg_string_len(args, args_len, "text") >= sizeof(text)) {
            // 192, а не 160: само сообщение — 165 байт, «%u» заменяются на
            // двузначные числа, и в 160 всё это не влезало — хвост «и повтори
            // вызов» отрезался бы.
            char msg[192];
            snprintf(msg, sizeof(msg),
                "текст напоминания длиннее %u байт (это примерно %u русских букв) — сократи его и повтори вызов",
                static_cast<unsigned>(reminder::kMaxText - 1), static_cast<unsigned>((reminder::kMaxText - 1) / 2));
            tools::set_error(ctx, msg);
            return false;
        }
        tools::set_error(ctx,
            "в аргументах нет поля «text» или оно не строка. Пример: {\"text\": \"почистить фильтр\", "
            "\"due\": \"2026-03-15\"}");
        return false;
    }

    // 24, а не 16: «2026-03-15T14:30» — 16 байт плюс ноль. Секунды и часовой
    // пояс сюда не пролезают намеренно: их отсекает отдельная ветка ниже.
    char due[24];
    if (!tools::arg_string(args, args_len, "due", due, sizeof(due))) {
        // Строка длиннее буфера — не «нет поля». Сюда попадает, например,
        // «2026-03-15T00:00:00+03:00»: модель перестаралась, и ей надо сказать,
        // что именно лишнее, а не заставить править аргументы наугад.
        if (tools::arg_string_len(args, args_len, "due") >= sizeof(due)) {
            tools::set_error(ctx,
                "в поле «due» лишнее: нужен день ГГГГ-ММ-ДД или день со временем ГГГГ-ММ-ДДTЧЧ:ММ, "
                "без секунд и часового пояса. Пример: {\"text\": \"почистить фильтр\", \"due\": \"2026-03-15\"} "
                "или {\"text\": \"позвонить\", \"due\": \"2026-03-15T14:30\"}");
            return false;
        }
        // Без даты напоминание бессмысленно: «напомни когда-нибудь» — это не
        // напоминание. Подсказка с примером помогает модели исправиться.
        tools::set_error(ctx,
            "в аргументах нет поля «due» или оно не строка. Посчитай срок сам и передай ГГГГ-ММ-ДД "
            "(на весь день) или ГГГГ-ММ-ДДTЧЧ:ММ (на минуту), например "
            "{\"text\": \"почистить фильтр\", \"due\": \"2026-03-15\", \"repeat\": 90}");
        return false;
    }

    reminder::Moment due_at{};
    bool due_has_time = false;
    if (!reminder::parse_iso_moment(due, &due_at, &due_has_time)) {
        // 320: «срок «%s» неверен...» с 23-байтной строкой срока — 302 байта,
        // и в 256 хвост «часы — от 00 до 23» отрезался бы молча.
        char msg[320];
        snprintf(msg, sizeof(msg),
            "срок «%s» неверен. Нужен день ГГГГ-ММ-ДД или день со временем ГГГГ-ММ-ДДTЧЧ:ММ, "
            "например \"2026-03-15\" или \"2026-03-15T14:30\". Значения проверяются: 31 февраля не бывает, "
            "часы — от 00 до 23.",
            due);
        tools::set_error(ctx, msg);
        return false;
    }

    const int repeat = tools::arg_int(args, args_len, "repeat", 0);

    // Время суток при повторе сохраняется: «каждые 90 дней в 14:30» должно
    // оставаться в 14:30. Повтор при сроке «на весь день» времени не получает.
    reminder::Draft draft;
    draft.text = text;
    draft.text_len = strlen(text);
    draft.year = due_at.year;
    draft.month = due_at.month;
    draft.day = due_at.day;
    draft.hour = due_at.hour;
    draft.minute = due_at.minute;
    draft.has_time = due_has_time;
    draft.repeat_days = repeat;

    char err[192];
    if (!reminder::validate(draft, err, sizeof(err))) {
        tools::set_error(ctx, err);
        return false;
    }

    // Срок в прошлом — не напоминание, а задача, которая «уже просрочена» с
    // первой секунды. Модель легко ошибается на день, и молча принять вчера
    // значит показать человеку «просрочено на 1 день» сразу после просьбы.
    reminder::Item probe{};
    memcpy(probe.text, text, draft.text_len);
    probe.text[draft.text_len] = '\0';
    probe.year = static_cast<uint16_t>(draft.year);
    probe.month = static_cast<uint8_t>(draft.month);
    probe.day = static_cast<uint8_t>(draft.day);
    probe.hour = static_cast<uint8_t>(draft.hour);
    probe.minute = static_cast<uint8_t>(draft.minute);
    probe.has_time = draft.has_time;
    reminder::Moment current{};
    if (now(ctx, &current) && reminder::is_past(probe, current)) {
        tools::set_error(ctx,
            "этот срок уже прошёл. Посчитай заново от текущего момента из системного сообщения "
            "и передай будущее время, например {\"text\": \"позвонить\", \"due\": \"2026-03-15T18:30\"}");
        return false;
    }

    if (!reminder::add(store->list(), draft, err, sizeof(err))) {
        tools::set_error(ctx, err);
        return false;
    }

    // Записали в память — сразу на карту. Не вышло — откатываем: модели нельзя
    // отвечать «поставил», если после перезагрузки напоминания не будет.
    if (!store->save(err, sizeof(err))) {
        reminder::remove(store->list(), store->list().count - 1);
        // Буфер с запасом на префикс: причина приходит из err[160], и
        // snprintf молча обрезал бы её — модель получила бы обрубок фразы
        // («не сохранилось: нет кар»), который читается как другая причина.
        char msg[224];
        snprintf(msg, sizeof(msg), "напоминание не сохранилось: %s", err);
        tools::set_error(ctx, msg);
        return false;
    }

    const reminder::Item& item = store->list().items[store->list().count - 1];

    // Дату — по-русски: модель перескажет ответ человеку, и «15.03.2026» он
    // поймёт, а ISO-дату пришлось бы переводить в голове.
    char human[64];
    reminder::due_text(item, human, sizeof(human));

    char state[64];
    state[0] = '\0';
    if (now(ctx, &current)) {
        long days_left = 0;
        long minutes_left = 0;
        const reminder::State st = reminder::state_on(item, current, &days_left, &minutes_left);
        reminder::state_text(item, st, days_left, minutes_left, state, sizeof(state));
    }

    if (state[0] != '\0') {
        tools::set_resultf(ctx, "Напоминание поставлено: %s — срок %s (%s).", item.text, human, state);
    } else {
        tools::set_resultf(ctx, "Напоминание поставлено: %s — срок %s.", item.text, human);
    }
    return true;
}

/// Дописать в буфер, не выходя за его границу.
///
/// Отдельная функция, а не лямбда внутри `list_reminders`: `va_start` в
/// замыкании — неопределённое поведение на части платформ (cppcheck называет
/// это ошибкой, и он прав). Здесь же обычная функция с `...` в конце.
///
/// @return false, если очередной кусок не помещается целиком
static bool append_fmt(char* out, size_t cap, size_t& used, const char* fmt, ...)
{
    if (used + 1 >= cap) return false;
    va_list ap;
    va_start(ap, fmt);
    const int n = vsnprintf(out + used, cap - used, fmt, ap);
    va_end(ap);
    if (n <= 0 || static_cast<size_t>(n) >= cap - used) return false;
    used += static_cast<size_t>(n);
    return true;
}

// --- list_reminders ---------------------------------------------------------

bool list_reminders(const char* args, size_t args_len, tools::Context& ctx)
{
    (void)args;
    (void)args_len;

    Store* store = require_store(ctx);
    if (store == nullptr) return false;

    const reminder::List& list = store->list();
    if (list.count == 0) {
        tools::set_result(
            ctx, "Напоминаний нет. Поставить — попроси словами: «напомни почистить фильтр через 90 дней».");
        return true;
    }

    reminder::Moment current{};
    const bool have_today = now(ctx, &current);

    // Собирается счётом в буфер вызывающего: результат уходит модели одним
    // куском, и обрезать его посреди строки нельзя — половина списка выглядела
    // бы как весь список.
    size_t used = 0;
    char* out = ctx.out;
    const size_t cap = ctx.out_cap;
    if (out == nullptr || cap == 0) {
        tools::set_error(ctx, "внутренняя ошибка: некуда положить список");
        return false;
    }

    if (!append_fmt(out, cap, used, "Напоминания (%u):\n", static_cast<unsigned>(list.count))) return false;

    size_t shown = 0;
    for (size_t i = 0; i < list.count; ++i) {
        const reminder::Item& item = list.items[i];

        char due[48];
        reminder::due_text(item, due, sizeof(due));

        char state[64];
        state[0] = '\0';
        if (have_today) {
            long days_left = 0;
            long minutes_left = 0;
            const reminder::State st = reminder::state_on(item, current, &days_left, &minutes_left);
            reminder::state_text(item, st, days_left, minutes_left, state, sizeof(state));
        }

        const bool ok = state[0] != '\0' ? append_fmt(out, cap, used, "- %s — %s, %s\n", item.text, due, state)
                                         : append_fmt(out, cap, used, "- %s — %s\n", item.text, due);
        if (!ok) {
            append_fmt(out, cap, used, "…показано %u из %u (результат не помещается)\n", static_cast<unsigned>(shown),
                static_cast<unsigned>(list.count));
            return true;
        }
        ++shown;
    }

    if (!have_today) {
        append_fmt(out, cap, used, "Часы не выставлены — сколько осталось, не посчитать. Время придёт по сети.\n");
    }
    return true;
}

/// Сообщить модели, что по образцу ничего не нашлось, и перечислить, что есть.
///
/// Общая часть `complete_reminder` и `delete_reminder`: без списка модель
/// начнёт выдумывать названия.
bool report_not_found(tools::Context& ctx, const char* text, const reminder::List& list)
{
    size_t used = 0;
    char* out = ctx.out;
    const size_t cap = ctx.out_cap;
    if (out == nullptr || cap == 0) return false;
    const int n = snprintf(out, cap, "Ошибка: напоминания «%s» нет. Есть: ", text);
    if (n > 0 && static_cast<size_t>(n) < cap) {
        used = static_cast<size_t>(n);
        if (list.count == 0) {
            snprintf(out + used, cap - used, "(ничего)");
        } else {
            for (size_t i = 0; i < list.count && used + 1 < cap; ++i) {
                const int m = snprintf(out + used, cap - used, "%s%s", i == 0 ? "" : ", ", list.items[i].text);
                if (m <= 0 || static_cast<size_t>(m) >= cap - used) break;
                used += static_cast<size_t>(m);
            }
        }
    }
    return false;
}

// --- complete_reminder ------------------------------------------------------

bool complete_reminder(const char* args, size_t args_len, tools::Context& ctx)
{
    Store* store = require_store(ctx);
    if (store == nullptr) return false;

    char text[reminder::kMaxText];
    if (!tools::arg_string(args, args_len, "text", text, sizeof(text))) {
        // Здесь текст — образец для поиска, а не данные: слишком длинный просто
        // ни с чем не совпадёт. Но сказать «нет поля», когда оно есть, нельзя —
        // модель начнёт искать ошибку в аргументах.
        if (tools::arg_string_len(args, args_len, "text") >= sizeof(text)) {
            tools::set_error(ctx,
                "образец для поиска длиннее 95 байт. Передай короткую часть названия, например {\"text\": \"фильтр\"}");
            return false;
        }
        tools::set_error(
            ctx, "в аргументах нет поля «text». Напиши, какое напоминание сделано, например {\"text\": \"фильтр\"}");
        return false;
    }

    const size_t index = reminder::find_text(store->list(), text, strlen(text));
    if (index == reminder::kNotFound) return report_not_found(ctx, text, store->list());

    reminder::Moment current{};
    if (!now(ctx, &current)) {
        tools::set_error(ctx, "часы не выставлены — нечего отметить. Скажи человеку, что нужно подключиться к сети.");
        return false;
    }

    // Копия до правки: если запись на карту не пройдёт, вернуть как было.
    const reminder::Item before = store->list().items[index];

    char err[160];
    if (!reminder::complete(store->list(), index, current, err, sizeof(err))) {
        tools::set_error(ctx, err);
        return false;
    }

    if (!store->save(err, sizeof(err))) {
        // Без отката память говорила бы «сделано», а карта — «пора»: после
        // перезагрузки напоминание вернулось бы, и человек пометил бы второй раз.
        store->list().items[index] = before;
        char msg[224];
        snprintf(msg, sizeof(msg), "не сохранилось: %s", err);
        tools::set_error(ctx, msg);
        return false;
    }

    const reminder::Item& after = store->list().items[index];
    if (after.archived) {
        tools::set_resultf(ctx, "Отмечено выполненным: %s.", before.text);
    } else {
        char due[48];
        reminder::due_text(after, due, sizeof(due));
        tools::set_resultf(ctx, "Сделано: %s. Следующий срок — %s.", before.text, due);
    }
    return true;
}

// --- delete_reminder --------------------------------------------------------

bool delete_reminder(const char* args, size_t args_len, tools::Context& ctx)
{
    Store* store = require_store(ctx);
    if (store == nullptr) return false;

    char text[reminder::kMaxText];
    if (!tools::arg_string(args, args_len, "text", text, sizeof(text))) {
        if (tools::arg_string_len(args, args_len, "text") >= sizeof(text)) {
            tools::set_error(ctx,
                "образец для поиска длиннее 95 байт. Передай короткую часть названия, например {\"text\": \"фильтр\"}");
            return false;
        }
        tools::set_error(
            ctx, "в аргументах нет поля «text». Напиши, какое напоминание удалить, например {\"text\": \"фильтр\"}");
        return false;
    }

    reminder::List& list = store->list();
    const size_t index = reminder::find_text(list, text, strlen(text));
    if (index == reminder::kNotFound) return report_not_found(ctx, text, list);

    // Копия до удаления: если запись на карту не пройдёт, вернуть как было.
    // `remove()` сдвигает массив, поэтому откат — не простое присваивание, а
    // вставка на прежнее место со сдвигом хвоста вправо (без копии всего
    // списка на стеке — Р-086).
    const reminder::Item before = list.items[index];
    if (!reminder::remove(list, index)) {
        tools::set_error(ctx, "не удалось удалить напоминание из списка");
        return false;
    }

    char err[160];
    if (!store->save(err, sizeof(err))) {
        if (list.count < reminder::kMaxReminders) {
            memmove(&list.items[index + 1], &list.items[index], (list.count - index) * sizeof(reminder::Item));
            list.items[index] = before;
            ++list.count;
        }
        char msg[224];
        snprintf(msg, sizeof(msg), "не сохранилось: %s", err);
        tools::set_error(ctx, msg);
        return false;
    }

    tools::set_resultf(ctx, "Удалено напоминание: %s.", before.text);
    return true;
}

}  // namespace

bool register_all(tools::Registry& reg)
{
    return reg.add("set_reminder", schema::kSetReminder, set_reminder) &&
           reg.add("list_reminders", schema::kListReminders, list_reminders) &&
           reg.add("complete_reminder", schema::kCompleteReminder, complete_reminder) &&
           reg.add("delete_reminder", schema::kDeleteReminder, delete_reminder);
}

}  // namespace remindtools
