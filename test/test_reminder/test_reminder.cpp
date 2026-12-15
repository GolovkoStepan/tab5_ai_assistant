/*
 * Тесты напоминаний.
 *
 * Проверяется не «функция вернула что-то», а то, что ошибка здесь портит
 * молча: дата срока, повтор через границу месяца и года, просрочка в днях,
 * склонение («2 дня», а не «2 день») и время суток — «через 2 минуты» должно
 * наступить через две минуты, а не в полночь.
 */

#include <stdio.h>
#include <string.h>

#include <unity.h>

#include "util/reminder.h"

void setUp(void) {}
void tearDown(void) {}

namespace {

/// Момент без времени: срок «на весь день» проверяется по дате.
reminder::Moment at(int year, int month, int day, int hour = 0, int minute = 0)
{
    reminder::Moment m;
    m.year = year;
    m.month = month;
    m.day = day;
    m.hour = hour;
    m.minute = minute;
    return m;
}

/// Черновик без времени суток — самый частый случай в тестах.
reminder::Draft draft(const char* text, int year, int month, int day, int repeat = 0)
{
    reminder::Draft d;
    d.text = text;
    d.text_len = strlen(text);
    d.year = year;
    d.month = month;
    d.day = day;
    d.repeat_days = repeat;
    return d;
}

/// Черновик со временем: «через 2 минуты», «каждые 90 дней в 14:30».
reminder::Draft draft_at(const char* text, int year, int month, int day, int hour, int minute, int repeat = 0)
{
    reminder::Draft d = draft(text, year, month, day, repeat);
    d.hour = hour;
    d.minute = minute;
    d.has_time = true;
    return d;
}

}  // namespace

// --- Календарь ---

void test_leap_years()
{
    TEST_ASSERT_TRUE(reminder::is_leap_year(2024));
    TEST_ASSERT_TRUE(reminder::is_leap_year(2000));
    TEST_ASSERT_FALSE(reminder::is_leap_year(1900));
    TEST_ASSERT_FALSE(reminder::is_leap_year(2026));
}

void test_days_in_month()
{
    TEST_ASSERT_EQUAL_INT(29, reminder::days_in_month(2024, 2));
    TEST_ASSERT_EQUAL_INT(28, reminder::days_in_month(2026, 2));
    TEST_ASSERT_EQUAL_INT(31, reminder::days_in_month(2026, 1));
    TEST_ASSERT_EQUAL_INT(30, reminder::days_in_month(2026, 4));
    TEST_ASSERT_EQUAL_INT(0, reminder::days_in_month(2026, 13));
    TEST_ASSERT_EQUAL_INT(0, reminder::days_in_month(2026, 0));
}

/// Главный отказ валидации: «31 февраля» не должно сохраняться. Напоминание
/// на несуществующий день не сработает никогда, а человек будет уверен, что
/// оно есть.
void test_date_valid_rejects_nonexistent()
{
    TEST_ASSERT_TRUE(reminder::date_valid(2026, 2, 28));
    TEST_ASSERT_FALSE(reminder::date_valid(2026, 2, 29));
    TEST_ASSERT_TRUE(reminder::date_valid(2024, 2, 29));
    TEST_ASSERT_FALSE(reminder::date_valid(2026, 4, 31));
    TEST_ASSERT_FALSE(reminder::date_valid(2026, 13, 1));
    TEST_ASSERT_FALSE(reminder::date_valid(2026, 0, 1));
    TEST_ASSERT_FALSE(reminder::date_valid(2026, 1, 0));
    TEST_ASSERT_FALSE(reminder::date_valid(2019, 1, 1));
    TEST_ASSERT_FALSE(reminder::date_valid(2100, 1, 1));
}

void test_day_number_known_values()
{
    // 1970-01-01 — ноль, от него и считаем. 2020-01-01 — 18262 дня.
    TEST_ASSERT_EQUAL_INT(18262, reminder::day_number(2020, 1, 1));
    TEST_ASSERT_EQUAL_INT(18263, reminder::day_number(2020, 1, 2));
    // 2020 високосный: 18262 + 365 = 18627 (31 декабря — последний день года).
    TEST_ASSERT_EQUAL_INT(18627, reminder::day_number(2020, 12, 31));
    TEST_ASSERT_EQUAL_INT(18628, reminder::day_number(2021, 1, 1));
    TEST_ASSERT_EQUAL_INT(18658, reminder::day_number(2021, 1, 31));
    TEST_ASSERT_EQUAL_INT(-1, reminder::day_number(2019, 12, 31));
    TEST_ASSERT_EQUAL_INT(-1, reminder::day_number(2026, 2, 30));
}

void test_days_between()
{
    TEST_ASSERT_EQUAL_INT(0, reminder::days_between(2026, 3, 15, 2026, 3, 15));
    TEST_ASSERT_EQUAL_INT(1, reminder::days_between(2026, 3, 15, 2026, 3, 16));
    TEST_ASSERT_EQUAL_INT(-1, reminder::days_between(2026, 3, 15, 2026, 3, 14));
    TEST_ASSERT_EQUAL_INT(31, reminder::days_between(2026, 1, 1, 2026, 2, 1));
    TEST_ASSERT_EQUAL_INT(365, reminder::days_between(2025, 1, 1, 2026, 1, 1));
    // 2024 високосный: между 2024-01-01 и 2025-01-01 366 дней.
    TEST_ASSERT_EQUAL_INT(366, reminder::days_between(2024, 1, 1, 2025, 1, 1));
}

/// Граница месяца и года — то, где ручная арифметика всегда ошибается.
void test_add_days_across_boundaries()
{
    int y = 0;
    int m = 0;
    int d = 0;

    TEST_ASSERT_TRUE(reminder::add_days(2026, 1, 31, 1, &y, &m, &d));
    TEST_ASSERT_EQUAL_INT(2026, y);
    TEST_ASSERT_EQUAL_INT(2, m);
    TEST_ASSERT_EQUAL_INT(1, d);

    TEST_ASSERT_TRUE(reminder::add_days(2026, 12, 31, 1, &y, &m, &d));
    TEST_ASSERT_EQUAL_INT(2027, y);
    TEST_ASSERT_EQUAL_INT(1, m);
    TEST_ASSERT_EQUAL_INT(1, d);

    // 29 февраля високосного года плюс год — 28 февраля.
    TEST_ASSERT_TRUE(reminder::add_days(2024, 2, 29, 365, &y, &m, &d));
    TEST_ASSERT_EQUAL_INT(2025, y);
    TEST_ASSERT_EQUAL_INT(2, m);
    TEST_ASSERT_EQUAL_INT(28, d);

    TEST_ASSERT_TRUE(reminder::add_days(2026, 3, 1, -1, &y, &m, &d));
    TEST_ASSERT_EQUAL_INT(2026, y);
    TEST_ASSERT_EQUAL_INT(2, m);
    TEST_ASSERT_EQUAL_INT(28, d);

    // Обратно в ту же точку: прибавить и вычесть срок.
    TEST_ASSERT_TRUE(reminder::add_days(2026, 3, 15, 90, &y, &m, &d));
    TEST_ASSERT_EQUAL_INT(2026, y);
    TEST_ASSERT_EQUAL_INT(6, m);
    TEST_ASSERT_EQUAL_INT(13, d);
    TEST_ASSERT_TRUE(reminder::add_days(y, m, d, -90, &y, &m, &d));
    TEST_ASSERT_EQUAL_INT(2026, y);
    TEST_ASSERT_EQUAL_INT(3, m);
    TEST_ASSERT_EQUAL_INT(15, d);

    // За пределы допустимых лет не выходим.
    TEST_ASSERT_FALSE(reminder::add_days(2099, 12, 31, 1, &y, &m, &d));
    TEST_ASSERT_FALSE(reminder::add_days(2020, 1, 1, -1, &y, &m, &d));
}

// --- Разбор срока ---

/// Разбор срока: день и день со временем. Оба вида нужны: старый файл хранит
/// только дату, а «через 2 минуты» без времени не выразить.
void test_parse_iso_moment()
{
    reminder::Moment m;
    bool has_time = true;

    TEST_ASSERT_TRUE(reminder::parse_iso_moment("2026-03-15", &m, &has_time));
    TEST_ASSERT_FALSE(has_time);
    TEST_ASSERT_EQUAL_INT(2026, m.year);
    TEST_ASSERT_EQUAL_INT(3, m.month);
    TEST_ASSERT_EQUAL_INT(15, m.day);
    TEST_ASSERT_EQUAL_INT(0, m.hour);
    TEST_ASSERT_EQUAL_INT(0, m.minute);

    TEST_ASSERT_TRUE(reminder::parse_iso_moment("2026-03-15T14:30", &m, &has_time));
    TEST_ASSERT_TRUE(has_time);
    TEST_ASSERT_EQUAL_INT(14, m.hour);
    TEST_ASSERT_EQUAL_INT(30, m.minute);

    // Полночь — такое же время, как любое другое: флаг её отличает от «весь
    // день».
    TEST_ASSERT_TRUE(reminder::parse_iso_moment("2026-03-15T00:00", &m, &has_time));
    TEST_ASSERT_TRUE(has_time);
    TEST_ASSERT_EQUAL_INT(0, m.hour);

    // Мусор не должен превращаться в «когда-нибудь».
    TEST_ASSERT_FALSE(reminder::parse_iso_moment("2026-03-15 14:30", &m, &has_time));
    TEST_ASSERT_FALSE(reminder::parse_iso_moment("2026-03-15T14:30:00", &m, &has_time));
    TEST_ASSERT_FALSE(reminder::parse_iso_moment("2026-03-15T24:00", &m, &has_time));
    TEST_ASSERT_FALSE(reminder::parse_iso_moment("2026-03-15T14:60", &m, &has_time));
    TEST_ASSERT_FALSE(reminder::parse_iso_moment("2026-02-30T10:00", &m, &has_time));
    TEST_ASSERT_FALSE(reminder::parse_iso_moment("", &m, &has_time));
}

void test_format_iso_moment_roundtrip()
{
    char buf[24];
    bool has_time = true;

    TEST_ASSERT_EQUAL_size_t(10, reminder::format_iso_moment(2026, 3, 15, 14, 30, false, buf, sizeof(buf)));
    TEST_ASSERT_EQUAL_STRING("2026-03-15", buf);

    TEST_ASSERT_EQUAL_size_t(16, reminder::format_iso_moment(2026, 3, 15, 14, 30, true, buf, sizeof(buf)));
    TEST_ASSERT_EQUAL_STRING("2026-03-15T14:30", buf);

    // Обратно тем же разбором — то, что записали, читается.
    reminder::Moment m;
    TEST_ASSERT_TRUE(reminder::parse_iso_moment(buf, &m, &has_time));
    TEST_ASSERT_TRUE(has_time);
    TEST_ASSERT_EQUAL_INT(14, m.hour);
    TEST_ASSERT_EQUAL_INT(30, m.minute);

    // Малый буфер — пусто, а не обрезанный срок.
    char small[8];
    TEST_ASSERT_EQUAL_size_t(0, reminder::format_iso_moment(2026, 3, 15, 14, 30, true, small, sizeof(small)));
}

// --- Состояние ---

void test_state_on()
{
    reminder::Item item;
    item.year = 2026;
    item.month = 3;
    item.day = 15;

    long days = 0;
    TEST_ASSERT_EQUAL_INT(static_cast<int>(reminder::State::Ok),
        static_cast<int>(reminder::state_on(item, at(2026, 3, 10), &days, nullptr)));
    TEST_ASSERT_EQUAL_INT(5, days);

    TEST_ASSERT_EQUAL_INT(static_cast<int>(reminder::State::Due),
        static_cast<int>(reminder::state_on(item, at(2026, 3, 15), &days, nullptr)));
    TEST_ASSERT_EQUAL_INT(0, days);

    TEST_ASSERT_EQUAL_INT(static_cast<int>(reminder::State::Overdue),
        static_cast<int>(reminder::state_on(item, at(2026, 3, 17), &days, nullptr)));
    TEST_ASSERT_EQUAL_INT(-2, days);

    // Дата проверяется по календарю, а не по времени суток: просрочка
    // начинается в полночь.
    TEST_ASSERT_EQUAL_INT(static_cast<int>(reminder::State::Overdue),
        static_cast<int>(reminder::state_on(item, at(2026, 3, 16), &days, nullptr)));

    item.archived = true;
    TEST_ASSERT_EQUAL_INT(static_cast<int>(reminder::State::Archived),
        static_cast<int>(reminder::state_on(item, at(2026, 3, 15), &days, nullptr)));
}

/// Срок со временем наступает в свою минуту, а не в полночь. Это главное
/// отличие времени от даты: «через 2 минуты» не должно работать как «сегодня».
void test_state_on_with_time()
{
    reminder::Item item;
    item.year = 2026;
    item.month = 3;
    item.day = 15;
    item.hour = 14;
    item.minute = 30;
    item.has_time = true;

    long minutes = 0;
    long days = 0;

    // За две минуты до срока — ещё впереди, хотя день тот же.
    TEST_ASSERT_EQUAL_INT(static_cast<int>(reminder::State::Ok),
        static_cast<int>(reminder::state_on(item, at(2026, 3, 15, 14, 28), &days, &minutes)));
    TEST_ASSERT_EQUAL_INT(2, minutes);
    TEST_ASSERT_EQUAL_INT(0, days);

    // Ровно в минуту — пора.
    TEST_ASSERT_EQUAL_INT(static_cast<int>(reminder::State::Due),
        static_cast<int>(reminder::state_on(item, at(2026, 3, 15, 14, 30), &days, &minutes)));
    TEST_ASSERT_EQUAL_INT(0, minutes);

    // Через минуту после — просрочено на минуту, хотя день тот же.
    TEST_ASSERT_EQUAL_INT(static_cast<int>(reminder::State::Overdue),
        static_cast<int>(reminder::state_on(item, at(2026, 3, 15, 14, 31), &days, &minutes)));
    TEST_ASSERT_EQUAL_INT(-1, minutes);

    // Срок «на весь день» в 23:00 того же дня ещё не просрочен: он наступает
    // в полночь.
    reminder::Item all_day;
    all_day.year = 2026;
    all_day.month = 3;
    all_day.day = 15;
    TEST_ASSERT_EQUAL_INT(static_cast<int>(reminder::State::Due),
        static_cast<int>(reminder::state_on(all_day, at(2026, 3, 15, 23, 59), &days, &minutes)));
}

/// Срок в прошлом — отдельная проверка, потому что `validate` часов не знает,
/// а принять «вчера» значит показать «просрочено» сразу после просьбы.
void test_is_past()
{
    reminder::Item all_day;
    all_day.year = 2026;
    all_day.month = 3;
    all_day.day = 15;
    TEST_ASSERT_TRUE(reminder::is_past(all_day, at(2026, 3, 16)));
    TEST_ASSERT_FALSE(reminder::is_past(all_day, at(2026, 3, 15, 23, 59)));
    TEST_ASSERT_FALSE(reminder::is_past(all_day, at(2026, 3, 14)));

    reminder::Item timed = all_day;
    timed.hour = 14;
    timed.minute = 30;
    timed.has_time = true;
    TEST_ASSERT_TRUE(reminder::is_past(timed, at(2026, 3, 15, 14, 31)));
    TEST_ASSERT_FALSE(reminder::is_past(timed, at(2026, 3, 15, 14, 30)));
    TEST_ASSERT_FALSE(reminder::is_past(timed, at(2026, 3, 15, 14, 29)));

    // Часы не выставлены — не «прошло»: без времени судить не о чем.
    TEST_ASSERT_FALSE(reminder::is_past(timed, at(1970, 1, 1)));
}

// --- Тексты ---

void test_state_text_plurals()
{
    char buf[64];
    reminder::Item all_day;
    all_day.year = 2026;
    all_day.month = 3;
    all_day.day = 15;

    reminder::state_text(all_day, reminder::State::Due, 0, 0, buf, sizeof(buf));
    TEST_ASSERT_EQUAL_STRING("сегодня", buf);

    reminder::state_text(all_day, reminder::State::Ok, 1, 1440, buf, sizeof(buf));
    TEST_ASSERT_EQUAL_STRING("через 1 день", buf);
    reminder::state_text(all_day, reminder::State::Ok, 2, 2880, buf, sizeof(buf));
    TEST_ASSERT_EQUAL_STRING("через 2 дня", buf);
    reminder::state_text(all_day, reminder::State::Ok, 5, 7200, buf, sizeof(buf));
    TEST_ASSERT_EQUAL_STRING("через 5 дней", buf);
    reminder::state_text(all_day, reminder::State::Ok, 11, 15840, buf, sizeof(buf));
    TEST_ASSERT_EQUAL_STRING("через 11 дней", buf);
    reminder::state_text(all_day, reminder::State::Ok, 21, 30240, buf, sizeof(buf));
    TEST_ASSERT_EQUAL_STRING("через 21 день", buf);
    reminder::state_text(all_day, reminder::State::Ok, 22, 31680, buf, sizeof(buf));
    TEST_ASSERT_EQUAL_STRING("через 22 дня", buf);

    reminder::state_text(all_day, reminder::State::Overdue, -1, -1440, buf, sizeof(buf));
    TEST_ASSERT_EQUAL_STRING("просрочено на 1 день", buf);
    reminder::state_text(all_day, reminder::State::Overdue, -3, -4320, buf, sizeof(buf));
    TEST_ASSERT_EQUAL_STRING("просрочено на 3 дня", buf);
    reminder::state_text(all_day, reminder::State::Overdue, -12, -17280, buf, sizeof(buf));
    TEST_ASSERT_EQUAL_STRING("просрочено на 12 дней", buf);
}

/// Склонение минут и часов: «через 2 минуты», «просрочено на 1 минуту».
void test_state_text_minutes()
{
    char buf[64];
    reminder::Item timed;
    timed.year = 2026;
    timed.month = 3;
    timed.day = 15;
    timed.hour = 14;
    timed.minute = 30;
    timed.has_time = true;

    reminder::state_text(timed, reminder::State::Ok, 0, 2, buf, sizeof(buf));
    TEST_ASSERT_EQUAL_STRING("через 2 минуты", buf);
    reminder::state_text(timed, reminder::State::Ok, 0, 1, buf, sizeof(buf));
    TEST_ASSERT_EQUAL_STRING("через 1 минуту", buf);
    reminder::state_text(timed, reminder::State::Ok, 0, 5, buf, sizeof(buf));
    TEST_ASSERT_EQUAL_STRING("через 5 минут", buf);
    reminder::state_text(timed, reminder::State::Ok, 0, 11, buf, sizeof(buf));
    TEST_ASSERT_EQUAL_STRING("через 11 минут", buf);

    // Больше часа, но меньше суток — часами: «через 3 часа» понятнее, чем
    // «через 180 минут».
    reminder::state_text(timed, reminder::State::Ok, 0, 180, buf, sizeof(buf));
    TEST_ASSERT_EQUAL_STRING("через 3 часа", buf);
    reminder::state_text(timed, reminder::State::Ok, 0, 60, buf, sizeof(buf));
    TEST_ASSERT_EQUAL_STRING("через 1 час", buf);

    reminder::state_text(timed, reminder::State::Due, 0, 0, buf, sizeof(buf));
    TEST_ASSERT_EQUAL_STRING("сейчас", buf);

    reminder::state_text(timed, reminder::State::Overdue, 0, -1, buf, sizeof(buf));
    TEST_ASSERT_EQUAL_STRING("просрочено на 1 минуту", buf);
    reminder::state_text(timed, reminder::State::Overdue, 0, -5, buf, sizeof(buf));
    TEST_ASSERT_EQUAL_STRING("просрочено на 5 минут", buf);

    // Больше часа просрочки — уже днями: «просрочено на 90 минут» читается хуже
    // и не помогает человеку.
    reminder::state_text(timed, reminder::State::Overdue, -1, -1440, buf, sizeof(buf));
    TEST_ASSERT_EQUAL_STRING("просрочено на 1 день", buf);
}

void test_due_text()
{
    char buf[64];

    reminder::Item item;
    item.year = 2026;
    item.month = 3;
    item.day = 15;
    reminder::due_text(item, buf, sizeof(buf));
    TEST_ASSERT_EQUAL_STRING("15.03.2026", buf);

    item.repeat_days = 90;
    reminder::due_text(item, buf, sizeof(buf));
    TEST_ASSERT_EQUAL_STRING("15.03.2026 · каждые 90 дн.", buf);

    // Со временем видно и время: иначе в списке «15.03.2026» и «15.03.2026
    // 14:30» выглядели бы одинаково.
    item.repeat_days = 0;
    item.hour = 14;
    item.minute = 30;
    item.has_time = true;
    reminder::due_text(item, buf, sizeof(buf));
    TEST_ASSERT_EQUAL_STRING("15.03.2026 14:30", buf);
}

/// Малый буфер не даёт обрезанной даты: лучше пусто, чем «15.03.20».
void test_texts_do_not_truncate()
{
    char small[8];
    reminder::Item item;
    item.year = 2026;
    item.month = 3;
    item.day = 15;
    item.hour = 14;
    item.minute = 30;
    item.has_time = true;
    TEST_ASSERT_EQUAL_INT(0, reminder::due_text(item, small, sizeof(small)));

    TEST_ASSERT_EQUAL_INT(0, reminder::state_text(item, reminder::State::Overdue, -3, -4320, small, sizeof(small)));
}

// --- Список ---

void test_add_and_validate()
{
    reminder::List list;
    char err[128];

    TEST_ASSERT_FALSE(reminder::add(list, draft("", 2026, 3, 15), err, sizeof(err)));
    TEST_ASSERT_NOT_NULL(strstr(err, "текст"));

    TEST_ASSERT_FALSE(reminder::add(list, draft("фильтр", 2026, 2, 30), err, sizeof(err)));
    TEST_ASSERT_NOT_NULL(strstr(err, "дата"));

    TEST_ASSERT_FALSE(reminder::add(list, draft("фильтр", 2026, 3, 15, -1), err, sizeof(err)));
    TEST_ASSERT_FALSE(reminder::add(list, draft("фильтр", 2026, 3, 15, 3651), err, sizeof(err)));

    // Время проверяется, только когда оно задано: срок «на весь день» его не
    // имеет, и требовать «0:00» значило бы менять поведение старого файла.
    TEST_ASSERT_FALSE(reminder::add(list, draft_at("фильтр", 2026, 3, 15, 24, 0), err, sizeof(err)));
    TEST_ASSERT_NOT_NULL(strstr(err, "время"));
    TEST_ASSERT_FALSE(reminder::add(list, draft_at("фильтр", 2026, 3, 15, 12, 60), err, sizeof(err)));

    TEST_ASSERT_TRUE(reminder::add(list, draft("почистить фильтр", 2026, 3, 15, 90), err, sizeof(err)));
    TEST_ASSERT_EQUAL_size_t(1, list.count);
    TEST_ASSERT_EQUAL_STRING("почистить фильтр", list.items[0].text);
    TEST_ASSERT_EQUAL_INT(2026, list.items[0].year);
    TEST_ASSERT_EQUAL_INT(90, list.items[0].repeat_days);
    TEST_ASSERT_FALSE(list.items[0].has_time);

    TEST_ASSERT_TRUE(reminder::add(list, draft_at("позвонить", 2026, 3, 15, 14, 30), err, sizeof(err)));
    TEST_ASSERT_EQUAL_size_t(2, list.count);
    TEST_ASSERT_TRUE(list.items[1].has_time);
    TEST_ASSERT_EQUAL_INT(14, list.items[1].hour);
    TEST_ASSERT_EQUAL_INT(30, list.items[1].minute);
}

/// Текст ровно по границе: 95 байт влезают, 96 — нет (нужен завершающий ноль).
void test_add_text_length_limit()
{
    char text[reminder::kMaxText + 1];
    memset(text, 'a', sizeof(text));
    text[reminder::kMaxText] = '\0';

    reminder::List list;
    char err[128];
    reminder::Draft d = draft(text, 2026, 3, 15);
    d.text_len = reminder::kMaxText - 1;
    TEST_ASSERT_TRUE(reminder::add(list, d, err, sizeof(err)));
    TEST_ASSERT_EQUAL_size_t(reminder::kMaxText - 1, strlen(list.items[0].text));

    d.text_len = reminder::kMaxText;
    TEST_ASSERT_FALSE(reminder::add(list, d, err, sizeof(err)));
}

void test_add_overflow()
{
    reminder::List list;
    char err[128];
    for (size_t i = 0; i < reminder::kMaxReminders; ++i) {
        TEST_ASSERT_TRUE(reminder::add(list, draft("x", 2026, 3, 15), err, sizeof(err)));
    }
    TEST_ASSERT_FALSE(reminder::add(list, draft("x", 2026, 3, 15), err, sizeof(err)));
    TEST_ASSERT_NOT_NULL(strstr(err, "полон"));
}

/// Повторяющееся: срок сдвигается от прежнего, а не от сегодня. Плата могла
/// пролежать выключенной, и ритм не должен «догонять» сегодняшний день.
void test_complete_repeating_shifts_from_due()
{
    reminder::List list;
    char err[128];
    TEST_ASSERT_TRUE(reminder::add(list, draft("фильтр", 2026, 3, 15, 90), err, sizeof(err)));

    // Отмечаем 20 марта — через пять дней после срока.
    TEST_ASSERT_TRUE(reminder::complete(list, 0, at(2026, 3, 20), err, sizeof(err)));
    TEST_ASSERT_EQUAL_INT(2026, list.items[0].year);
    TEST_ASSERT_EQUAL_INT(6, list.items[0].month);
    TEST_ASSERT_EQUAL_INT(13, list.items[0].day);
    TEST_ASSERT_FALSE(list.items[0].archived);
    TEST_ASSERT_EQUAL_INT(2026, list.items[0].done_year);
    TEST_ASSERT_EQUAL_INT(3, list.items[0].done_month);
    TEST_ASSERT_EQUAL_INT(20, list.items[0].done_day);
}

/// Повтор со временем: «каждые 90 дней в 14:30» остаётся в 14:30, а не
/// превращается в полночь.
void test_complete_repeating_keeps_time()
{
    reminder::List list;
    char err[128];
    TEST_ASSERT_TRUE(reminder::add(list, draft_at("полив", 2026, 3, 15, 14, 30, 7), err, sizeof(err)));

    TEST_ASSERT_TRUE(reminder::complete(list, 0, at(2026, 3, 15, 14, 30), err, sizeof(err)));
    TEST_ASSERT_EQUAL_INT(22, list.items[0].day);
    TEST_ASSERT_TRUE(list.items[0].has_time);
    TEST_ASSERT_EQUAL_INT(14, list.items[0].hour);
    TEST_ASSERT_EQUAL_INT(30, list.items[0].minute);
}

void test_complete_one_off_archives()
{
    reminder::List list;
    char err[128];
    TEST_ASSERT_TRUE(reminder::add(list, draft("позвонить", 2026, 3, 15), err, sizeof(err)));

    TEST_ASSERT_TRUE(reminder::complete(list, 0, at(2026, 3, 15), err, sizeof(err)));
    TEST_ASSERT_TRUE(list.items[0].archived);
    TEST_ASSERT_EQUAL_INT(2026, list.items[0].done_year);

    // Повторное «сделано» — не ошибка: человек мог нажать дважды.
    TEST_ASSERT_TRUE(reminder::complete(list, 0, at(2026, 3, 16), err, sizeof(err)));
}

void test_complete_without_clock()
{
    reminder::List list;
    char err[128];
    TEST_ASSERT_TRUE(reminder::add(list, draft("фильтр", 2026, 3, 15), err, sizeof(err)));

    // Часы не выставлены: отметка «сделано» без даты бессмысленна, и лучше
    // отказать словами, чем записать мусор.
    TEST_ASSERT_FALSE(reminder::complete(list, 0, at(1970, 1, 1), err, sizeof(err)));
    TEST_ASSERT_NOT_NULL(strstr(err, "часы"));
    TEST_ASSERT_FALSE(list.items[0].archived);
}

/// Повтор, который упирается в предел лет, отказывает, а не молчит.
void test_complete_repeating_at_year_limit()
{
    reminder::List list;
    char err[128];
    TEST_ASSERT_TRUE(reminder::add(list, draft("поверка", 2099, 12, 31, 3650), err, sizeof(err)));
    TEST_ASSERT_FALSE(reminder::complete(list, 0, at(2099, 12, 31), err, sizeof(err)));
    TEST_ASSERT_NOT_NULL(strstr(err, "2099"));
}

void test_remove_and_shift()
{
    reminder::List list;
    char err[128];
    TEST_ASSERT_TRUE(reminder::add(list, draft("a", 2026, 3, 15), err, sizeof(err)));
    TEST_ASSERT_TRUE(reminder::add(list, draft("b", 2026, 4, 15), err, sizeof(err)));
    TEST_ASSERT_TRUE(reminder::add(list, draft("c", 2026, 5, 15), err, sizeof(err)));

    TEST_ASSERT_TRUE(reminder::remove(list, 1));
    TEST_ASSERT_EQUAL_size_t(2, list.count);
    TEST_ASSERT_EQUAL_STRING("a", list.items[0].text);
    TEST_ASSERT_EQUAL_STRING("c", list.items[1].text);
    TEST_ASSERT_FALSE(reminder::remove(list, 5));

    TEST_ASSERT_TRUE(reminder::shift_days(list, 1, 1));
    TEST_ASSERT_EQUAL_INT(16, list.items[1].day);
    TEST_ASSERT_TRUE(reminder::shift_days(list, 1, -1));
    TEST_ASSERT_EQUAL_INT(15, list.items[1].day);

    // Сдвиг за пределы лет не проходит и дату не портит.
    TEST_ASSERT_FALSE(reminder::shift_days(list, 1, 100000));
    TEST_ASSERT_EQUAL_INT(15, list.items[1].day);
}

/// «Отложить на день» — про дату, а не про время: 14:30 остаётся 14:30.
void test_shift_keeps_time()
{
    reminder::List list;
    char err[128];
    TEST_ASSERT_TRUE(reminder::add(list, draft_at("полив", 2026, 3, 15, 14, 30), err, sizeof(err)));

    TEST_ASSERT_TRUE(reminder::shift_days(list, 0, 1));
    TEST_ASSERT_EQUAL_INT(16, list.items[0].day);
    TEST_ASSERT_TRUE(list.items[0].has_time);
    TEST_ASSERT_EQUAL_INT(14, list.items[0].hour);
    TEST_ASSERT_EQUAL_INT(30, list.items[0].minute);
}

// --- Баннер ---

void test_due_count()
{
    reminder::List list;
    char err[128];
    TEST_ASSERT_TRUE(reminder::add(list, draft("прошло", 2026, 3, 10), err, sizeof(err)));
    TEST_ASSERT_TRUE(reminder::add(list, draft("сегодня", 2026, 3, 15), err, sizeof(err)));
    TEST_ASSERT_TRUE(reminder::add(list, draft("потом", 2026, 4, 1), err, sizeof(err)));

    TEST_ASSERT_EQUAL_size_t(2, reminder::due_count(list, at(2026, 3, 15)));
    TEST_ASSERT_EQUAL_size_t(0, reminder::due_count(list, at(2026, 3, 1)));

    // Выполненное разовое не считается: оно уже сделано.
    TEST_ASSERT_TRUE(reminder::complete(list, 1, at(2026, 3, 15), err, sizeof(err)));
    TEST_ASSERT_EQUAL_size_t(1, reminder::due_count(list, at(2026, 3, 15)));
}

void test_banner_shows_most_overdue()
{
    char buf[192];
    reminder::List list;
    char err[128];

    TEST_ASSERT_EQUAL_INT(0, reminder::banner_text(list, at(2026, 3, 15), buf, sizeof(buf)));
    TEST_ASSERT_EQUAL_STRING("", buf);

    TEST_ASSERT_TRUE(reminder::add(list, draft("свежее", 2026, 3, 14), err, sizeof(err)));
    TEST_ASSERT_TRUE(reminder::add(list, draft("давнее", 2026, 3, 1), err, sizeof(err)));

    reminder::banner_text(list, at(2026, 3, 15), buf, sizeof(buf));
    TEST_ASSERT_EQUAL_STRING("Напоминание: давнее — просрочено на 14 дней · ещё 1", buf);
}

/// Одно наступившее — без «ещё 0».
void test_banner_single()
{
    char buf[192];
    reminder::List list;
    char err[128];
    TEST_ASSERT_TRUE(reminder::add(list, draft("фильтр", 2026, 3, 15), err, sizeof(err)));

    reminder::banner_text(list, at(2026, 3, 15), buf, sizeof(buf));
    TEST_ASSERT_EQUAL_STRING("Напоминание: фильтр — сегодня", buf);
}

/// Баннер со временем: «через 2 минуты» ещё не показывается, а в свою минуту —
/// «сейчас». Это и есть весь смысл времени в сроке.
void test_banner_with_time()
{
    char buf[192];
    reminder::List list;
    char err[128];
    TEST_ASSERT_TRUE(reminder::add(list, draft_at("позвонить", 2026, 3, 15, 14, 30), err, sizeof(err)));

    TEST_ASSERT_EQUAL_INT(0, reminder::banner_text(list, at(2026, 3, 15, 14, 28), buf, sizeof(buf)));
    TEST_ASSERT_EQUAL_STRING("", buf);

    reminder::banner_text(list, at(2026, 3, 15, 14, 30), buf, sizeof(buf));
    TEST_ASSERT_EQUAL_STRING("Напоминание: позвонить — сейчас", buf);

    reminder::banner_text(list, at(2026, 3, 15, 14, 45), buf, sizeof(buf));
    TEST_ASSERT_EQUAL_STRING("Напоминание: позвонить — просрочено на 15 минут", buf);
}

/// Самое срочное — не самое просроченное по дням, а ближайшее по минутам.
void test_banner_picks_nearest_minute()
{
    char buf[192];
    reminder::List list;
    char err[128];
    TEST_ASSERT_TRUE(reminder::add(list, draft_at("полив", 2026, 3, 15, 14, 0), err, sizeof(err)));
    TEST_ASSERT_TRUE(reminder::add(list, draft_at("таблетки", 2026, 3, 15, 14, 25), err, sizeof(err)));

    // Наступили оба, но «полив» просрочен на 30 минут, а «таблетки» — на 5:
    // показываем то, что ближе, — полив просрочен раньше, его и показываем.
    reminder::banner_text(list, at(2026, 3, 15, 14, 30), buf, sizeof(buf));
    TEST_ASSERT_EQUAL_STRING("Напоминание: полив — просрочено на 30 минут · ещё 1", buf);
}

// --- Поиск по тексту ---

/// Модель начинает текст с большой буквы, а человек говорит «фильтр». Поиск
/// без учёта регистра — иначе «сделал фильтр» не находит «Фильтр».
void test_find_text_case_insensitive()
{
    reminder::List list;
    char err[128];
    TEST_ASSERT_TRUE(reminder::add(list, draft("Почистить ФИЛЬТР", 2026, 3, 15), err, sizeof(err)));
    TEST_ASSERT_TRUE(reminder::add(list, draft("Сдать ёлку", 2026, 4, 1), err, sizeof(err)));
    TEST_ASSERT_TRUE(reminder::add(list, draft("ПЫЛЕСОС", 2026, 5, 1), err, sizeof(err)));

    TEST_ASSERT_EQUAL_size_t(0, reminder::find_text(list, "почистить фильтр", strlen("почистить фильтр")));
    TEST_ASSERT_EQUAL_size_t(0, reminder::find_text(list, "ПОЧИСТИТЬ ФИЛЬТР", strlen("ПОЧИСТИТЬ ФИЛЬТР")));
    TEST_ASSERT_EQUAL_size_t(1, reminder::find_text(list, "сдать ЁЛКУ", strlen("сдать ЁЛКУ")));
    // Модель и человек называют часть текста — «пылесос» вместо «ПЫЛЕСОС».
    TEST_ASSERT_EQUAL_size_t(2, reminder::find_text(list, "пылесос", strlen("пылесос")));
    TEST_ASSERT_EQUAL_size_t(reminder::kNotFound, reminder::find_text(list, "батарейка", strlen("батарейка")));
    TEST_ASSERT_EQUAL_size_t(reminder::kNotFound, reminder::find_text(list, "", 0));
}

/// «Ё» — единственная заглавная кириллическая буква с другим первым байтом в
/// нижнем регистре (D0 81 → D1 91). Спутать легко, а «ёлка» перестала бы
/// находиться.
void test_fold_case_yo()
{
    char buf[64];
    TEST_ASSERT_GREATER_THAN(0, reminder::fold_case("Ёлка", strlen("Ёлка"), buf, sizeof(buf)));
    TEST_ASSERT_EQUAL_STRING("ёлка", buf);

    TEST_ASSERT_GREATER_THAN(0, reminder::fold_case("АБВ abc", strlen("АБВ abc"), buf, sizeof(buf)));
    TEST_ASSERT_EQUAL_STRING("абв abc", buf);

    // Р..Я переходят в ДРУГОЙ первый байт (D1 80..8F), а не в +0x20: сложение
    // второго байта дало бы D0 C0..CF — не кириллицу и не корректный UTF-8.
    TEST_ASSERT_GREATER_THAN(0, reminder::fold_case("ПЫЛЕСОС", strlen("ПЫЛЕСОС"), buf, sizeof(buf)));
    TEST_ASSERT_EQUAL_STRING("пылесос", buf);

    TEST_ASSERT_GREATER_THAN(0, reminder::fold_case("Ё", strlen("Ё"), buf, sizeof(buf)));
    TEST_ASSERT_EQUAL_STRING("ё", buf);
}

int main(int, char**)
{
    UNITY_BEGIN();

    RUN_TEST(test_leap_years);
    RUN_TEST(test_days_in_month);
    RUN_TEST(test_date_valid_rejects_nonexistent);
    RUN_TEST(test_day_number_known_values);
    RUN_TEST(test_days_between);
    RUN_TEST(test_add_days_across_boundaries);

    RUN_TEST(test_parse_iso_moment);
    RUN_TEST(test_format_iso_moment_roundtrip);

    RUN_TEST(test_state_on);
    RUN_TEST(test_state_on_with_time);
    RUN_TEST(test_is_past);
    RUN_TEST(test_state_text_plurals);
    RUN_TEST(test_state_text_minutes);
    RUN_TEST(test_due_text);
    RUN_TEST(test_texts_do_not_truncate);

    RUN_TEST(test_add_and_validate);
    RUN_TEST(test_add_text_length_limit);
    RUN_TEST(test_add_overflow);
    RUN_TEST(test_complete_repeating_shifts_from_due);
    RUN_TEST(test_complete_repeating_keeps_time);
    RUN_TEST(test_complete_one_off_archives);
    RUN_TEST(test_complete_without_clock);
    RUN_TEST(test_complete_repeating_at_year_limit);
    RUN_TEST(test_remove_and_shift);
    RUN_TEST(test_shift_keeps_time);

    RUN_TEST(test_due_count);
    RUN_TEST(test_banner_shows_most_overdue);
    RUN_TEST(test_banner_single);
    RUN_TEST(test_banner_with_time);
    RUN_TEST(test_banner_picks_nearest_minute);

    RUN_TEST(test_find_text_case_insensitive);
    RUN_TEST(test_fold_case_yo);

    return UNITY_END();
}
