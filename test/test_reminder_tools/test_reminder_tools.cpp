/*
 * Тесты инструментов напоминаний — на подставном хранилище.
 *
 * Настоящий ReminderStore требует SD-карту, поэтому здесь FakeStore: он живёт в
 * памяти и умеет то же, что настоящий, но без файлов. Так проверяется именно
 * логика инструментов: что вернуть модели, какую ошибку написать, что будет,
 * если карта не пишется.
 *
 * Почему это важно: ошибки здесь видит только модель. Если инструмент вернёт
 * невнятное «не удалось», модель начнёт переспрашивать или выдумывать, а
 * человек получит бессмысленный диалог. Хуже того — «напоминание поставлено»,
 * которого нет.
 */

#include <stdio.h>
#include <string.h>

#include <ArduinoJson.h>
#include <unity.h>

#include "util/reminder.h"
#include "util/reminder_api.h"
#include "util/reminder_tools.h"
#include "util/tool_registry.h"

namespace {

/// Подставное хранилище: список в памяти плюс управляемый отказ записи.
class FakeStore : public remindapi::Store {
public:
    reminder::List items;
    bool fail_save{false};
    size_t saves{0};

    reminder::List& list() override { return items; }

    bool save(char* err, size_t err_len) override
    {
        if (fail_save) {
            snprintf(err, err_len, "карта только для чтения");
            return false;
        }
        ++saves;
        return true;
    }
};

char g_out[tools::kMaxResultBytes + 1];

/// Реестр с инструментами напоминаний — один на тест.
///
/// Вызов идёт через `invoke()`, как из настоящего цикла агента: так проверяется
/// и регистрация, и разбор аргументов, и то, что обработчик нашёлся по имени.
tools::Registry g_reg;

/// Момент без времени: срок «на весь день».
reminder::Moment at(int year, int month, int day)
{
    reminder::Moment m;
    m.year = year;
    m.month = month;
    m.day = day;
    return m;
}

/// Собрать контекст вызова. Хранилище привязывается снаружи.
tools::Context make_ctx(FakeStore& store, const char* now_iso)
{
    tools::Context ctx;
    ctx.out = g_out;
    ctx.out_cap = sizeof(g_out);
    ctx.reminders = &store;
    ctx.now_iso = now_iso;
    g_out[0] = '\0';
    return ctx;
}

bool call(tools::Context& ctx, const char* name, const char* args)
{
    TEST_ASSERT_TRUE(remindtools::register_all(g_reg));
    const bool ok = g_reg.invoke(name, args, strlen(args), ctx);
    g_reg = tools::Registry();
    return ok;
}

}  // namespace

void setUp(void) {}
void tearDown(void) {}

// --- Схемы ---

/// Схемы уходят серверу как есть. Невалидный JSON — это отказ всего запроса,
/// а не «инструмент не работает»: чат перестал бы отвечать вовсе.
void test_schemas_are_valid_json()
{
    // Схемы — только тело функции, БЕЗ внешней обёртки: её добавляет
    // `Registry::build_tools_json`. Проверять `doc["function"]["name"]` здесь
    // значило бы закрепить двойное вложение, из-за которого сервер отвечал
    // 400 и инструмент молча пропадал из чата (поймано на плате 14.12.2026).
    JsonDocument doc;

    TEST_ASSERT_FALSE(deserializeJson(doc, remindtools::schema::kSetReminder));
    TEST_ASSERT_EQUAL_STRING("set_reminder", doc["name"] | "");
    TEST_ASSERT_TRUE(doc["parameters"]["properties"]["due"].is<JsonObject>());
    TEST_ASSERT_TRUE(doc["parameters"]["properties"]["text"].is<JsonObject>());
    TEST_ASSERT_TRUE(doc["function"].isNull());

    TEST_ASSERT_FALSE(deserializeJson(doc, remindtools::schema::kListReminders));
    TEST_ASSERT_EQUAL_STRING("list_reminders", doc["name"] | "");
    TEST_ASSERT_TRUE(doc["function"].isNull());

    TEST_ASSERT_FALSE(deserializeJson(doc, remindtools::schema::kCompleteReminder));
    TEST_ASSERT_EQUAL_STRING("complete_reminder", doc["name"] | "");
    TEST_ASSERT_TRUE(doc["parameters"]["properties"]["text"].is<JsonObject>());
    TEST_ASSERT_TRUE(doc["function"].isNull());

    TEST_ASSERT_FALSE(deserializeJson(doc, remindtools::schema::kDeleteReminder));
    TEST_ASSERT_EQUAL_STRING("delete_reminder", doc["name"] | "");
    TEST_ASSERT_TRUE(doc["parameters"]["properties"]["text"].is<JsonObject>());
    TEST_ASSERT_TRUE(doc["function"].isNull());
}

/// Собранный список инструментов — то, что реально уходит серверу. Здесь и
/// нашлось двойное вложение: каждая схема по отдельности была валидным JSON,
/// а вместе они давали `function.function`, и RouterAI отвечал 400.
void test_build_tools_json_shape()
{
    tools::Registry reg;
    TEST_ASSERT_TRUE(remindtools::register_all(reg));

    // 12 КБ: четыре схемы вместе — около 8 КБ, а буфер меньше молча вернул бы
    // `false`, и тест проверял бы собственную тесноту, а не форму.
    static char out[12288];
    TEST_ASSERT_TRUE(reg.build_tools_json(out, sizeof(out)));

    JsonDocument doc;
    TEST_ASSERT_FALSE(deserializeJson(doc, out));
    JsonArrayConst arr = doc.as<JsonArrayConst>();
    TEST_ASSERT_EQUAL_size_t(4, arr.size());

    for (JsonVariantConst v : arr) {
        // Внешняя обёртка одна: type=function, function=объект с name.
        // `JsonObjectConst`, а не `JsonObject`: `v` — константное
        // представление, и `is<JsonObject>()` на нём всегда false.
        TEST_ASSERT_EQUAL_STRING("function", v["type"] | "");
        TEST_ASSERT_TRUE(v["function"].is<JsonObjectConst>());
        TEST_ASSERT_TRUE(v["function"]["name"].is<const char*>());
        // Внутри function не должно быть ещё одного function — это и ломало
        // запрос: у сервера не хватало поля, и он отвечал «missing host».
        TEST_ASSERT_TRUE(v["function"]["function"].isNull());
        TEST_ASSERT_TRUE(v["function"]["parameters"].is<JsonObjectConst>());
    }
}

/// Схема не должна молча забыть обязательные поля: сервер их не проверяет
/// (Р-025), но модель по ним ориентируется.
void test_set_schema_required_fields()
{
    JsonDocument doc;
    TEST_ASSERT_FALSE(deserializeJson(doc, remindtools::schema::kSetReminder));
    JsonArrayConst req = doc["parameters"]["required"].as<JsonArrayConst>();
    TEST_ASSERT_EQUAL_size_t(2, req.size());

    bool has_text = false;
    bool has_due = false;
    for (JsonVariantConst v : req) {
        const char* s = v | "";
        if (strcmp(s, "text") == 0) has_text = true;
        if (strcmp(s, "due") == 0) has_due = true;
    }
    TEST_ASSERT_TRUE(has_text);
    TEST_ASSERT_TRUE(has_due);
}

/// Схема должна обещать время в сроке: иначе модель не узнает, что «через 2
/// минуты» вообще выразимо, и ответит «не могу» (так и случилось на плате).
void test_set_schema_mentions_time()
{
    JsonDocument doc;
    TEST_ASSERT_FALSE(deserializeJson(doc, remindtools::schema::kSetReminder));

    const char* due_desc = doc["parameters"]["properties"]["due"]["description"] | "";
    TEST_ASSERT_NOT_NULL(strstr(due_desc, "TЧЧ:ММ"));
    TEST_ASSERT_NOT_NULL(strstr(due_desc, "через 2 минуты"));

    const char* desc = doc["description"] | "";
    TEST_ASSERT_NOT_NULL(strstr(desc, "баннер"));
}

// --- set_reminder ---

void test_set_reminder_ok()
{
    FakeStore store;
    tools::Context ctx = make_ctx(store, "2026-03-15T12:00:00+03:00");

    const char* args = R"({"text": "почистить фильтр", "due": "2026-06-13", "repeat": 90})";
    TEST_ASSERT_TRUE(call(ctx, "set_reminder", args));

    TEST_ASSERT_EQUAL_size_t(1, store.items.count);
    TEST_ASSERT_EQUAL_STRING("почистить фильтр", store.items.items[0].text);
    TEST_ASSERT_EQUAL_INT(2026, store.items.items[0].year);
    TEST_ASSERT_EQUAL_INT(6, store.items.items[0].month);
    TEST_ASSERT_EQUAL_INT(13, store.items.items[0].day);
    TEST_ASSERT_EQUAL_INT(90, store.items.items[0].repeat_days);
    TEST_ASSERT_FALSE(store.items.items[0].has_time);
    TEST_ASSERT_EQUAL_size_t(1, store.saves);

    TEST_ASSERT_NOT_NULL(strstr(g_out, "Напоминание поставлено"));
    TEST_ASSERT_NOT_NULL(strstr(g_out, "13.06.2026"));
    // «через 90 дней» — модель перескажет это человеку.
    TEST_ASSERT_NOT_NULL(strstr(g_out, "через 90 дней"));
}

/// Главный новый случай: «через 2 минуты». Срок задаётся минутой, и в списке
/// это видно временем, а не только датой.
void test_set_reminder_with_time()
{
    FakeStore store;
    tools::Context ctx = make_ctx(store, "2026-03-15T12:00:00+03:00");

    const char* args = R"({"text": "позвонить", "due": "2026-03-15T12:02"})";
    TEST_ASSERT_TRUE(call(ctx, "set_reminder", args));

    TEST_ASSERT_EQUAL_size_t(1, store.items.count);
    TEST_ASSERT_TRUE(store.items.items[0].has_time);
    TEST_ASSERT_EQUAL_INT(12, store.items.items[0].hour);
    TEST_ASSERT_EQUAL_INT(2, store.items.items[0].minute);

    TEST_ASSERT_NOT_NULL(strstr(g_out, "15.03.2026 12:02"));
    TEST_ASSERT_NOT_NULL(strstr(g_out, "через 2 минуты"));
}

/// Срок в прошлом не принимается: иначе человек получил бы «просрочено» сразу
/// после просьбы поставить напоминание.
void test_set_reminder_rejects_past()
{
    FakeStore store;
    tools::Context ctx = make_ctx(store, "2026-03-15T12:00:00+03:00");

    // Вчерашний день.
    TEST_ASSERT_FALSE(call(ctx, "set_reminder", R"({"text": "фильтр", "due": "2026-03-14"})"));
    TEST_ASSERT_EQUAL_size_t(0, store.items.count);
    TEST_ASSERT_NOT_NULL(strstr(g_out, "уже прошёл"));

    // Сегодня, но минута уже прошла.
    TEST_ASSERT_FALSE(call(ctx, "set_reminder", R"({"text": "фильтр", "due": "2026-03-15T11:59"})"));
    TEST_ASSERT_EQUAL_size_t(0, store.items.count);

    // Сегодняшний день без времени — ещё не прошёл: срок на весь день.
    TEST_ASSERT_TRUE(call(ctx, "set_reminder", R"({"text": "фильтр", "due": "2026-03-15"})"));
    TEST_ASSERT_EQUAL_size_t(1, store.items.count);
}

/// Без `due` напоминание поставить нельзя: «когда-нибудь» — не напоминание.
void test_set_reminder_needs_due()
{
    FakeStore store;
    tools::Context ctx = make_ctx(store, "2026-03-15T12:00:00+03:00");

    const char* args = R"({"text": "почистить фильтр"})";
    TEST_ASSERT_FALSE(call(ctx, "set_reminder", args));
    TEST_ASSERT_EQUAL_size_t(0, store.items.count);
    TEST_ASSERT_EQUAL_size_t(0, store.saves);
    TEST_ASSERT_NOT_NULL(strstr(g_out, "Ошибка"));
    TEST_ASSERT_NOT_NULL(strstr(g_out, "due"));
}

/// Несуществующий день: «31 февраля» модель вполне может посчитать сама.
void test_set_reminder_rejects_nonexistent_day()
{
    FakeStore store;
    tools::Context ctx = make_ctx(store, "2026-03-15T12:00:00+03:00");

    const char* args = R"({"text": "фильтр", "due": "2026-02-30"})";
    TEST_ASSERT_FALSE(call(ctx, "set_reminder", args));
    TEST_ASSERT_EQUAL_size_t(0, store.items.count);
    TEST_ASSERT_NOT_NULL(strstr(g_out, "2026-02-30"));
    TEST_ASSERT_NOT_NULL(strstr(g_out, "31 февраля"));
}

/// Запись на карту не прошла — в списке не должно остаться напоминания, а
/// модель должна получить ошибку. Иначе человеку обещано то, чего нет.
void test_set_reminder_rolls_back_on_save_failure()
{
    FakeStore store;
    store.fail_save = true;
    tools::Context ctx = make_ctx(store, "2026-03-15T12:00:00+03:00");

    const char* args = R"({"text": "фильтр", "due": "2026-06-13"})";
    TEST_ASSERT_FALSE(call(ctx, "set_reminder", args));
    TEST_ASSERT_EQUAL_size_t(0, store.items.count);
    TEST_ASSERT_NOT_NULL(strstr(g_out, "Ошибка"));
    TEST_ASSERT_NOT_NULL(strstr(g_out, "карта только для чтения"));
}

/// Список полон — отказ с объяснением, а не молчаливая потеря.
void test_set_reminder_list_full()
{
    FakeStore store;
    char err[64];
    for (size_t i = 0; i < reminder::kMaxReminders; ++i) {
        reminder::Draft d;
        d.text = "x";
        d.text_len = 1;
        d.year = 2026;
        d.month = 6;
        d.day = 1;
        TEST_ASSERT_TRUE(reminder::add(store.items, d, err, sizeof(err)));
    }

    tools::Context ctx = make_ctx(store, "2026-03-15T12:00:00+03:00");
    const char* args = R"({"text": "ещё одно", "due": "2026-06-13"})";
    TEST_ASSERT_FALSE(call(ctx, "set_reminder", args));
    TEST_ASSERT_EQUAL_size_t(reminder::kMaxReminders, store.items.count);
    TEST_ASSERT_NOT_NULL(strstr(g_out, "полон"));
}

/// Текст длиннее 95 байт — это НЕ «нет поля». Иначе модель правит верные
/// аргументы и повторяет тот же вызов, а человек видит «инструмент сломался».
void test_set_reminder_text_too_long()
{
    FakeStore store;
    tools::Context ctx = make_ctx(store, "2026-03-15T12:00:00+03:00");

    // 100 байт латиницы: заведомо длиннее предела в 95.
    const char* args =
        R"({"text": "aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa", "due": "2026-06-13"})";
    TEST_ASSERT_FALSE(call(ctx, "set_reminder", args));
    TEST_ASSERT_EQUAL_size_t(0, store.items.count);
    TEST_ASSERT_NOT_NULL(strstr(g_out, "длиннее"));
    TEST_ASSERT_NOT_NULL(strstr(g_out, "сократи"));
    // Хвост проверяется отдельно: буфер был на 160 байт, и «и повтори вызов»
    // отрезалось бы, а начало фразы выглядело бы целым. Обрезку видно только
    // по концу сообщения.
    TEST_ASSERT_NOT_NULL(strstr(g_out, "и повтори вызов"));
    // Про «нет поля» здесь говорить нельзя: поле есть.
    TEST_ASSERT_NULL(strstr(g_out, "нет поля"));
}

/// Секунды и часовой пояс — «поле есть, но с лишним». Ответ должен просить
/// оставить только день и минуту, а не сообщать, что поля нет.
void test_set_reminder_due_with_seconds()
{
    FakeStore store;
    tools::Context ctx = make_ctx(store, "2026-03-15T12:00:00+03:00");

    const char* args = R"({"text": "фильтр", "due": "2026-06-13T00:00:00+03:00"})";
    TEST_ASSERT_FALSE(call(ctx, "set_reminder", args));
    TEST_ASSERT_EQUAL_size_t(0, store.items.count);
    TEST_ASSERT_NOT_NULL(strstr(g_out, "лишнее"));
    TEST_ASSERT_NOT_NULL(strstr(g_out, "без секунд"));
    TEST_ASSERT_NULL(strstr(g_out, "нет поля"));
}

/// День со временем без секунд влезает в поле — это не «лишнее».
void test_set_reminder_due_with_time_alone_is_ok()
{
    FakeStore store;
    tools::Context ctx = make_ctx(store, "2026-03-15T12:00:00+03:00");

    TEST_ASSERT_TRUE(call(ctx, "set_reminder", R"({"text": "фильтр", "due": "2026-06-13T18:30"})"));
    TEST_ASSERT_EQUAL_size_t(1, store.items.count);
    TEST_ASSERT_TRUE(store.items.items[0].has_time);
}

/// То же для `complete_reminder`: длинный образец — не «нет поля».
void test_complete_reminder_text_too_long()
{
    FakeStore store;
    tools::Context ctx = make_ctx(store, "2026-03-15T12:00:00+03:00");
    const char* add = R"({"text": "почистить фильтр", "due": "2026-06-13"})";
    TEST_ASSERT_TRUE(call(ctx, "set_reminder", add));

    const char* args =
        R"({"text": "aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa"})";
    TEST_ASSERT_FALSE(call(ctx, "complete_reminder", args));
    TEST_ASSERT_NOT_NULL(strstr(g_out, "длиннее"));
    TEST_ASSERT_NULL(strstr(g_out, "нет поля"));
    // Список не тронут: отказ не должен ничего отмечать.
    TEST_ASSERT_EQUAL_size_t(1, store.items.count);
    TEST_ASSERT_FALSE(store.items.items[0].archived);
}

/// Нет хранилища (SD не поднялась) — честный отказ, а не падение.
void test_no_store()
{
    FakeStore store;
    tools::Context ctx = make_ctx(store, "2026-03-15T12:00:00+03:00");
    ctx.reminders = nullptr;

    const char* args = R"({"text": "фильтр", "due": "2026-06-13"})";
    TEST_ASSERT_FALSE(call(ctx, "set_reminder", args));
    TEST_ASSERT_NOT_NULL(strstr(g_out, "SD"));

    TEST_ASSERT_FALSE(call(ctx, "delete_reminder", R"({"text": "фильтр"})"));
    TEST_ASSERT_NOT_NULL(strstr(g_out, "SD"));
}

// --- list_reminders ---

void test_list_empty()
{
    FakeStore store;
    tools::Context ctx = make_ctx(store, "2026-03-15T12:00:00+03:00");

    TEST_ASSERT_TRUE(call(ctx, "list_reminders", "{}"));
    TEST_ASSERT_NOT_NULL(strstr(g_out, "Напоминаний нет"));
}

void test_list_with_states()
{
    FakeStore store;
    char err[64];
    reminder::Draft a;
    a.text = "фильтр";
    a.text_len = strlen("фильтр");
    a.year = 2026;
    a.month = 3;
    a.day = 10;
    TEST_ASSERT_TRUE(reminder::add(store.items, a, err, sizeof(err)));

    reminder::Draft b;
    b.text = "батарейка";
    b.text_len = strlen("батарейка");
    b.year = 2026;
    b.month = 4;
    b.day = 1;
    b.repeat_days = 365;
    TEST_ASSERT_TRUE(reminder::add(store.items, b, err, sizeof(err)));

    reminder::Draft c;
    c.text = "позвонить";
    c.text_len = strlen("позвонить");
    c.year = 2026;
    c.month = 3;
    c.day = 15;
    TEST_ASSERT_TRUE(reminder::add(store.items, c, err, sizeof(err)));

    tools::Context ctx = make_ctx(store, "2026-03-15T12:00:00+03:00");
    TEST_ASSERT_TRUE(call(ctx, "list_reminders", "{}"));

    TEST_ASSERT_NOT_NULL(strstr(g_out, "Напоминания (3)"));
    TEST_ASSERT_NOT_NULL(strstr(g_out, "фильтр"));
    TEST_ASSERT_NOT_NULL(strstr(g_out, "просрочено на 5 дней"));
    TEST_ASSERT_NOT_NULL(strstr(g_out, "батарейка"));
    TEST_ASSERT_NOT_NULL(strstr(g_out, "через 17 дней"));
    TEST_ASSERT_NOT_NULL(strstr(g_out, "позвонить"));
    TEST_ASSERT_NOT_NULL(strstr(g_out, "сегодня"));
}

/// Срок со временем в списке виден минутами: «сегодня» не отличило бы его от
/// напоминания на весь день.
void test_list_shows_time()
{
    FakeStore store;
    char err[64];
    reminder::Draft d;
    d.text = "позвонить";
    d.text_len = strlen("позвонить");
    d.year = 2026;
    d.month = 3;
    d.day = 15;
    d.hour = 12;
    d.minute = 2;
    d.has_time = true;
    TEST_ASSERT_TRUE(reminder::add(store.items, d, err, sizeof(err)));

    tools::Context ctx = make_ctx(store, "2026-03-15T12:00:00+03:00");
    TEST_ASSERT_TRUE(call(ctx, "list_reminders", "{}"));

    TEST_ASSERT_NOT_NULL(strstr(g_out, "15.03.2026 12:02"));
    TEST_ASSERT_NOT_NULL(strstr(g_out, "через 2 минуты"));
}

/// Часы не выставлены: список показываем, но не врём про «просрочено».
void test_list_without_clock()
{
    FakeStore store;
    char err[64];
    reminder::Draft d;
    d.text = "фильтр";
    d.text_len = strlen("фильтр");
    d.year = 2026;
    d.month = 3;
    d.day = 10;
    TEST_ASSERT_TRUE(reminder::add(store.items, d, err, sizeof(err)));

    tools::Context ctx = make_ctx(store, nullptr);
    TEST_ASSERT_TRUE(call(ctx, "list_reminders", "{}"));

    TEST_ASSERT_NOT_NULL(strstr(g_out, "фильтр"));
    TEST_ASSERT_NULL(strstr(g_out, "просрочено"));
    TEST_ASSERT_NOT_NULL(strstr(g_out, "Часы не выставлены"));
}

/// Результат не влезает — говорим «показано N из M», а не обрываем молча.
void test_list_reports_truncation()
{
    FakeStore store;
    char err[64];
    // `Draft` хранит указатель на текст, поэтому строки живут в отдельном
    // массиве: локальный буфер истёк бы до вызова `add()`.
    static char keep[40][reminder::kMaxText];
    for (size_t i = 0; i < 40; ++i) {
        snprintf(keep[i], sizeof(keep[i]), "напоминание номер %u с длинным текстом", static_cast<unsigned>(i));

        reminder::Draft d;
        d.text = keep[i];
        d.text_len = strlen(keep[i]);
        d.year = 2026;
        d.month = 6;
        d.day = 1;
        TEST_ASSERT_TRUE(reminder::add(store.items, d, err, sizeof(err)));
    }

    tools::Context ctx = make_ctx(store, "2026-03-15T12:00:00+03:00");
    ctx.out_cap = 400;  // тесно намеренно
    TEST_ASSERT_TRUE(call(ctx, "list_reminders", "{}"));
    TEST_ASSERT_NOT_NULL(strstr(g_out, "показано"));
    TEST_ASSERT_NOT_NULL(strstr(g_out, "из 40"));
}

// --- complete_reminder ---

void test_complete_one_off()
{
    FakeStore store;
    char err[64];
    reminder::Draft d;
    d.text = "позвонить в сервис";
    d.text_len = strlen("позвонить в сервис");
    d.year = 2026;
    d.month = 3;
    d.day = 10;
    TEST_ASSERT_TRUE(reminder::add(store.items, d, err, sizeof(err)));

    tools::Context ctx = make_ctx(store, "2026-03-15T12:00:00+03:00");
    const char* args = R"({"text": "позвонить"})";
    TEST_ASSERT_TRUE(call(ctx, "complete_reminder", args));

    TEST_ASSERT_TRUE(store.items.items[0].archived);
    TEST_ASSERT_EQUAL_INT(15, store.items.items[0].done_day);
    TEST_ASSERT_NOT_NULL(strstr(g_out, "Отмечено выполненным"));
}

/// Повторяющееся сдвигается от прежнего срока, а не от сегодня.
void test_complete_repeating()
{
    FakeStore store;
    char err[64];
    reminder::Draft d;
    d.text = "фильтр";
    d.text_len = strlen("фильтр");
    d.year = 2026;
    d.month = 3;
    d.day = 10;
    d.repeat_days = 90;
    TEST_ASSERT_TRUE(reminder::add(store.items, d, err, sizeof(err)));

    tools::Context ctx = make_ctx(store, "2026-03-15T12:00:00+03:00");
    const char* args = R"({"text": "ФИЛЬТР"})";
    TEST_ASSERT_TRUE(call(ctx, "complete_reminder", args));

    // 10 марта + 90 дней = 8 июня.
    TEST_ASSERT_EQUAL_INT(2026, store.items.items[0].year);
    TEST_ASSERT_EQUAL_INT(6, store.items.items[0].month);
    TEST_ASSERT_EQUAL_INT(8, store.items.items[0].day);
    TEST_ASSERT_FALSE(store.items.items[0].archived);
    TEST_ASSERT_NOT_NULL(strstr(g_out, "Следующий срок"));
    TEST_ASSERT_NOT_NULL(strstr(g_out, "08.06.2026"));
}

/// Не нашли — перечисляем, что есть: иначе модель выдумает название.
void test_complete_not_found_lists_others()
{
    FakeStore store;
    char err[64];
    reminder::Draft a;
    a.text = "фильтр";
    a.text_len = strlen("фильтр");
    a.year = 2026;
    a.month = 3;
    a.day = 10;
    TEST_ASSERT_TRUE(reminder::add(store.items, a, err, sizeof(err)));

    reminder::Draft b;
    b.text = "батарейка";
    b.text_len = strlen("батарейка");
    b.year = 2026;
    b.month = 4;
    b.day = 1;
    TEST_ASSERT_TRUE(reminder::add(store.items, b, err, sizeof(err)));

    tools::Context ctx = make_ctx(store, "2026-03-15T12:00:00+03:00");
    const char* args = R"({"text": "пылесос"})";
    TEST_ASSERT_FALSE(call(ctx, "complete_reminder", args));

    TEST_ASSERT_NOT_NULL(strstr(g_out, "Ошибка"));
    TEST_ASSERT_NOT_NULL(strstr(g_out, "фильтр"));
    TEST_ASSERT_NOT_NULL(strstr(g_out, "батарейка"));
}

/// Пустой список: «есть: (ничего)» — иначе фраза кончалась бы двоеточием.
void test_complete_not_found_on_empty_list()
{
    FakeStore store;
    tools::Context ctx = make_ctx(store, "2026-03-15T12:00:00+03:00");
    const char* args = R"({"text": "фильтр"})";
    TEST_ASSERT_FALSE(call(ctx, "complete_reminder", args));
    TEST_ASSERT_NOT_NULL(strstr(g_out, "(ничего)"));
}

/// Запись не прошла — состояние откатывается. Иначе память говорит «сделано»,
/// а карта — «пора», и после перезагрузки напоминание вернётся.
void test_complete_rolls_back_on_save_failure()
{
    FakeStore store;
    char err[64];
    reminder::Draft d;
    d.text = "фильтр";
    d.text_len = strlen("фильтр");
    d.year = 2026;
    d.month = 3;
    d.day = 10;
    d.repeat_days = 90;
    TEST_ASSERT_TRUE(reminder::add(store.items, d, err, sizeof(err)));
    store.fail_save = true;

    tools::Context ctx = make_ctx(store, "2026-03-15T12:00:00+03:00");
    const char* args = R"({"text": "фильтр"})";
    TEST_ASSERT_FALSE(call(ctx, "complete_reminder", args));

    // Срок прежний, отметки «сделано» нет.
    TEST_ASSERT_EQUAL_INT(3, store.items.items[0].month);
    TEST_ASSERT_EQUAL_INT(10, store.items.items[0].day);
    TEST_ASSERT_EQUAL_INT(0, store.items.items[0].done_year);
    TEST_ASSERT_NOT_NULL(strstr(g_out, "Ошибка"));
}

/// Часы не выставлены — отказ, а не запись «сделано 1970-01-01».
void test_complete_without_clock()
{
    FakeStore store;
    char err[64];
    reminder::Draft d;
    d.text = "фильтр";
    d.text_len = strlen("фильтр");
    d.year = 2026;
    d.month = 3;
    d.day = 10;
    TEST_ASSERT_TRUE(reminder::add(store.items, d, err, sizeof(err)));

    tools::Context ctx = make_ctx(store, nullptr);
    const char* args = R"({"text": "фильтр"})";
    TEST_ASSERT_FALSE(call(ctx, "complete_reminder", args));
    TEST_ASSERT_FALSE(store.items.items[0].archived);
    TEST_ASSERT_NOT_NULL(strstr(g_out, "часы"));
}

// --- delete_reminder ---

/// Удаляет нужную запись, остальные сдвигаются и остаются на месте.
void test_delete_reminder_ok()
{
    FakeStore store;
    tools::Context ctx = make_ctx(store, "2026-03-15T12:00:00+03:00");
    TEST_ASSERT_TRUE(call(ctx, "set_reminder", R"({"text": "фильтр", "due": "2026-06-13"})"));
    TEST_ASSERT_TRUE(call(ctx, "set_reminder", R"({"text": "батарейка", "due": "2026-07-01"})"));
    TEST_ASSERT_TRUE(call(ctx, "set_reminder", R"({"text": "позвонить", "due": "2026-08-01"})"));
    TEST_ASSERT_EQUAL_size_t(3, store.items.count);

    TEST_ASSERT_TRUE(call(ctx, "delete_reminder", R"({"text": "батарей"})"));
    TEST_ASSERT_EQUAL_size_t(2, store.items.count);
    TEST_ASSERT_EQUAL_STRING("фильтр", store.items.items[0].text);
    TEST_ASSERT_EQUAL_STRING("позвонить", store.items.items[1].text);
    TEST_ASSERT_NOT_NULL(strstr(g_out, "Удалено напоминание: батарейка"));
}

/// Не нашли — перечисляем, что есть, и список не трогаем.
void test_delete_not_found_lists_others()
{
    FakeStore store;
    char err[64];
    reminder::Draft a;
    a.text = "фильтр";
    a.text_len = strlen("фильтр");
    a.year = 2026;
    a.month = 3;
    a.day = 10;
    TEST_ASSERT_TRUE(reminder::add(store.items, a, err, sizeof(err)));

    reminder::Draft b;
    b.text = "батарейка";
    b.text_len = strlen("батарейка");
    b.year = 2026;
    b.month = 4;
    b.day = 1;
    TEST_ASSERT_TRUE(reminder::add(store.items, b, err, sizeof(err)));

    tools::Context ctx = make_ctx(store, "2026-03-15T12:00:00+03:00");
    TEST_ASSERT_FALSE(call(ctx, "delete_reminder", R"({"text": "пылесос"})"));
    TEST_ASSERT_NOT_NULL(strstr(g_out, "Ошибка"));
    TEST_ASSERT_NOT_NULL(strstr(g_out, "фильтр"));
    TEST_ASSERT_NOT_NULL(strstr(g_out, "батарейка"));
    TEST_ASSERT_EQUAL_size_t(2, store.items.count);
}

/// Пустой список: «есть: (ничего)».
void test_delete_not_found_on_empty_list()
{
    FakeStore store;
    tools::Context ctx = make_ctx(store, "2026-03-15T12:00:00+03:00");
    TEST_ASSERT_FALSE(call(ctx, "delete_reminder", R"({"text": "фильтр"})"));
    TEST_ASSERT_NOT_NULL(strstr(g_out, "(ничего)"));
}

/// Запись не прошла — запись возвращается на прежнее место, соседи не теряются.
void test_delete_rolls_back_on_save_failure()
{
    FakeStore store;
    tools::Context ctx = make_ctx(store, "2026-03-15T12:00:00+03:00");
    TEST_ASSERT_TRUE(call(ctx, "set_reminder", R"({"text": "фильтр", "due": "2026-06-13"})"));
    TEST_ASSERT_TRUE(call(ctx, "set_reminder", R"({"text": "батарейка", "due": "2026-07-01"})"));
    TEST_ASSERT_TRUE(call(ctx, "set_reminder", R"({"text": "позвонить", "due": "2026-08-01"})"));
    store.fail_save = true;

    TEST_ASSERT_FALSE(call(ctx, "delete_reminder", R"({"text": "батарей"})"));
    TEST_ASSERT_NOT_NULL(strstr(g_out, "не сохранилось"));
    TEST_ASSERT_EQUAL_size_t(3, store.items.count);
    TEST_ASSERT_EQUAL_STRING("фильтр", store.items.items[0].text);
    TEST_ASSERT_EQUAL_STRING("батарейка", store.items.items[1].text);
    TEST_ASSERT_EQUAL_STRING("позвонить", store.items.items[2].text);
}

/// Длинный образец — не «нет поля».
void test_delete_text_too_long()
{
    FakeStore store;
    tools::Context ctx = make_ctx(store, "2026-03-15T12:00:00+03:00");
    const char* args =
        R"({"text": "aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa"})";
    TEST_ASSERT_FALSE(call(ctx, "delete_reminder", args));
    TEST_ASSERT_NOT_NULL(strstr(g_out, "длиннее"));
    TEST_ASSERT_NULL(strstr(g_out, "нет поля"));
}

// --- Реестр ---

/// Все четыре инструмента влезают в реестр и находятся по имени.
void test_registry_holds_all()
{
    tools::Registry reg;
    TEST_ASSERT_TRUE(remindtools::register_all(reg));
    TEST_ASSERT_EQUAL_size_t(4, reg.count());
    TEST_ASSERT_NOT_NULL(reg.find("set_reminder"));
    TEST_ASSERT_NOT_NULL(reg.find("list_reminders"));
    TEST_ASSERT_NOT_NULL(reg.find("complete_reminder"));
    TEST_ASSERT_NOT_NULL(reg.find("delete_reminder"));
}

int main(int, char**)
{
    UNITY_BEGIN();

    RUN_TEST(test_schemas_are_valid_json);
    RUN_TEST(test_build_tools_json_shape);
    RUN_TEST(test_set_schema_required_fields);
    RUN_TEST(test_set_schema_mentions_time);

    RUN_TEST(test_set_reminder_ok);
    RUN_TEST(test_set_reminder_with_time);
    RUN_TEST(test_set_reminder_rejects_past);
    RUN_TEST(test_set_reminder_needs_due);
    RUN_TEST(test_set_reminder_rejects_nonexistent_day);
    RUN_TEST(test_set_reminder_rolls_back_on_save_failure);
    RUN_TEST(test_set_reminder_list_full);
    RUN_TEST(test_set_reminder_text_too_long);
    RUN_TEST(test_set_reminder_due_with_seconds);
    RUN_TEST(test_set_reminder_due_with_time_alone_is_ok);
    RUN_TEST(test_complete_reminder_text_too_long);
    RUN_TEST(test_no_store);

    RUN_TEST(test_list_empty);
    RUN_TEST(test_list_with_states);
    RUN_TEST(test_list_shows_time);
    RUN_TEST(test_list_without_clock);
    RUN_TEST(test_list_reports_truncation);

    RUN_TEST(test_complete_one_off);
    RUN_TEST(test_complete_repeating);
    RUN_TEST(test_complete_not_found_lists_others);
    RUN_TEST(test_complete_not_found_on_empty_list);
    RUN_TEST(test_complete_rolls_back_on_save_failure);
    RUN_TEST(test_complete_without_clock);

    RUN_TEST(test_delete_reminder_ok);
    RUN_TEST(test_delete_not_found_lists_others);
    RUN_TEST(test_delete_not_found_on_empty_list);
    RUN_TEST(test_delete_rolls_back_on_save_failure);
    RUN_TEST(test_delete_text_too_long);

    RUN_TEST(test_registry_holds_all);

    return UNITY_END();
}
