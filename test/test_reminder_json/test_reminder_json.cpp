/*
 * Тесты хранения напоминаний в JSON.
 *
 * Главное, что проверяется: битая запись не уносит остальные. Файл на карте
 * может испортиться от обрыва питания, и «напоминаний нет» вместо «одно не
 * прочиталось» — это молчаливая потеря данных.
 */

#include <stdio.h>
#include <string.h>

#include <unity.h>

#include "util/reminder.h"
#include "util/reminder_json.h"

void setUp(void) {}
void tearDown(void) {}

namespace {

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

reminder::Draft draft_at(const char* text, int year, int month, int day, int hour, int minute, int repeat = 0)
{
    reminder::Draft d = draft(text, year, month, day, repeat);
    d.hour = hour;
    d.minute = minute;
    d.has_time = true;
    return d;
}

reminder::Moment at(int year, int month, int day)
{
    reminder::Moment m;
    m.year = year;
    m.month = month;
    m.day = day;
    return m;
}

}  // namespace

void test_write_empty()
{
    reminder::List list;
    char buf[256];
    const size_t n = reminder::json::write(list, buf, sizeof(buf));
    TEST_ASSERT_GREATER_THAN(0, n);
    TEST_ASSERT_EQUAL_STRING("{\"reminders\":[]}", buf);
}

void test_round_trip()
{
    reminder::List list;
    char err[128];
    TEST_ASSERT_TRUE(reminder::add(list, draft("почистить фильтр", 2026, 3, 15, 90), err, sizeof(err)));
    TEST_ASSERT_TRUE(reminder::add(list, draft("позвонить в сервис", 2026, 4, 1), err, sizeof(err)));
    TEST_ASSERT_TRUE(reminder::complete(list, 1, at(2026, 4, 1), err, sizeof(err)));

    char buf[reminder::json::kFileBytes];
    TEST_ASSERT_GREATER_THAN(0, reminder::json::write(list, buf, sizeof(buf)));

    reminder::List back;
    size_t skipped = 99;
    TEST_ASSERT_TRUE(reminder::json::parse(buf, strlen(buf), back, &skipped));
    TEST_ASSERT_EQUAL_size_t(0, skipped);
    TEST_ASSERT_EQUAL_size_t(2, back.count);

    TEST_ASSERT_EQUAL_STRING("почистить фильтр", back.items[0].text);
    TEST_ASSERT_EQUAL_INT(2026, back.items[0].year);
    TEST_ASSERT_EQUAL_INT(3, back.items[0].month);
    TEST_ASSERT_EQUAL_INT(15, back.items[0].day);
    TEST_ASSERT_EQUAL_INT(90, back.items[0].repeat_days);
    TEST_ASSERT_FALSE(back.items[0].archived);

    TEST_ASSERT_EQUAL_STRING("позвонить в сервис", back.items[1].text);
    TEST_ASSERT_TRUE(back.items[1].archived);
    TEST_ASSERT_EQUAL_INT(2026, back.items[1].done_year);
    TEST_ASSERT_EQUAL_INT(4, back.items[1].done_month);
    TEST_ASSERT_EQUAL_INT(1, back.items[1].done_day);
}

/// Кавычки и слэши в тексте не должны ломать файл: иначе одно напоминание
/// делает нечитаемыми все последующие.
void test_round_trip_special_chars()
{
    reminder::List list;
    char err[128];
    const char* text = "сдать \"старый\" фильтр \\ новый";
    TEST_ASSERT_TRUE(reminder::add(list, draft(text, 2026, 3, 15), err, sizeof(err)));

    char buf[reminder::json::kFileBytes];
    TEST_ASSERT_GREATER_THAN(0, reminder::json::write(list, buf, sizeof(buf)));

    reminder::List back;
    TEST_ASSERT_TRUE(reminder::json::parse(buf, strlen(buf), back, nullptr));
    TEST_ASSERT_EQUAL_size_t(1, back.count);
    TEST_ASSERT_EQUAL_STRING(text, back.items[0].text);
}

/// Битая запись пропускается, остальные читаются. Иначе одна опечатка руками
/// уносит весь список.
void test_parse_skips_bad_items()
{
    const char* text =
        "{\"reminders\":["
        "{\"text\":\"хорошее\",\"due\":\"2026-03-15\",\"repeat\":0},"
        "{\"text\":\"битая дата\",\"due\":\"2026-02-30\",\"repeat\":0},"
        "{\"text\":\"\",\"due\":\"2026-03-15\",\"repeat\":0},"
        "{\"text\":\"плохой формат\",\"due\":\"15.03.2026\",\"repeat\":0},"
        "{\"text\":\"тоже хорошее\",\"due\":\"2026-04-01\",\"repeat\":30}"
        "]}";

    reminder::List back;
    size_t skipped = 0;
    TEST_ASSERT_TRUE(reminder::json::parse(text, strlen(text), back, &skipped));
    TEST_ASSERT_EQUAL_size_t(2, back.count);
    TEST_ASSERT_EQUAL_size_t(3, skipped);
    TEST_ASSERT_EQUAL_STRING("хорошее", back.items[0].text);
    TEST_ASSERT_EQUAL_STRING("тоже хорошее", back.items[1].text);
    TEST_ASSERT_EQUAL_INT(30, back.items[1].repeat_days);
}

/// Архивное без даты «сделано» — противоречие, а не «сделано когда-то».
void test_parse_archived_needs_done_date()
{
    const char* text =
        "{\"reminders\":["
        "{\"text\":\"без даты\",\"due\":\"2026-03-15\",\"repeat\":0,\"archived\":true},"
        "{\"text\":\"с датой\",\"due\":\"2026-03-15\",\"repeat\":0,\"archived\":true,\"done\":\"2026-03-16\"}"
        "]}";

    reminder::List back;
    size_t skipped = 0;
    TEST_ASSERT_TRUE(reminder::json::parse(text, strlen(text), back, &skipped));
    TEST_ASSERT_EQUAL_size_t(1, back.count);
    TEST_ASSERT_EQUAL_size_t(1, skipped);
    TEST_ASSERT_EQUAL_STRING("с датой", back.items[0].text);
}

void test_parse_broken_json()
{
    reminder::List back;
    TEST_ASSERT_FALSE(reminder::json::parse("{\"reminders\":[", 15, back, nullptr));
    TEST_ASSERT_FALSE(reminder::json::parse("[]", 2, back, nullptr));
    TEST_ASSERT_FALSE(reminder::json::parse("", 0, back, nullptr));
    TEST_ASSERT_FALSE(reminder::json::parse("{}", 2, back, nullptr));

    // Синтаксически верный, но пустой список — это не ошибка.
    TEST_ASSERT_TRUE(reminder::json::parse("{\"reminders\":[]}", 16, back, nullptr));
    TEST_ASSERT_EQUAL_size_t(0, back.count);
}

/// Больше пределa — лишние считаются пропущенными, а не роняют разбор.
void test_parse_over_limit()
{
    reminder::List list;
    char err[128];
    for (size_t i = 0; i < reminder::kMaxReminders; ++i) {
        TEST_ASSERT_TRUE(reminder::add(list, draft("x", 2026, 3, 15), err, sizeof(err)));
    }

    char buf[reminder::json::kFileBytes];
    TEST_ASSERT_GREATER_THAN(0, reminder::json::write(list, buf, sizeof(buf)));

    reminder::List back;
    size_t skipped = 0;
    TEST_ASSERT_TRUE(reminder::json::parse(buf, strlen(buf), back, &skipped));
    TEST_ASSERT_EQUAL_size_t(reminder::kMaxReminders, back.count);
    TEST_ASSERT_EQUAL_size_t(0, skipped);
}

/// Буфер меньше нужного — честный ноль, а не обрезанный JSON. Обрезанный файл
/// потом не прочитается вовсе, и напоминания пропадут молча.
void test_write_small_buffer()
{
    reminder::List list;
    char err[128];
    TEST_ASSERT_TRUE(reminder::add(list, draft("почистить фильтр", 2026, 3, 15, 90), err, sizeof(err)));

    char small[20];
    TEST_ASSERT_EQUAL_size_t(0, reminder::json::write(list, small, sizeof(small)));
}

/// Кириллица в файле — как есть, без \u-экранирования: файл должен читаться
/// глазами на компьютере.
void test_write_keeps_utf8_readable()
{
    reminder::List list;
    char err[128];
    TEST_ASSERT_TRUE(reminder::add(list, draft("фильтр", 2026, 3, 15), err, sizeof(err)));

    char buf[reminder::json::kFileBytes];
    TEST_ASSERT_GREATER_THAN(0, reminder::json::write(list, buf, sizeof(buf)));
    TEST_ASSERT_NOT_NULL(strstr(buf, "фильтр"));
}

/// Время суток переживает запись и чтение: иначе «через 2 минуты» после
/// перезагрузки превратилось бы в «сегодня».
void test_round_trip_with_time()
{
    reminder::List list;
    char err[128];
    TEST_ASSERT_TRUE(reminder::add(list, draft_at("позвонить", 2026, 3, 15, 14, 30), err, sizeof(err)));
    TEST_ASSERT_TRUE(reminder::add(list, draft_at("полив", 2026, 4, 1, 9, 0, 7), err, sizeof(err)));

    char buf[reminder::json::kFileBytes];
    TEST_ASSERT_GREATER_THAN(0, reminder::json::write(list, buf, sizeof(buf)));
    // В файле видно и время: человек, открывший карту, понимает срок.
    TEST_ASSERT_NOT_NULL(strstr(buf, "2026-03-15T14:30"));
    TEST_ASSERT_NOT_NULL(strstr(buf, "2026-04-01T09:00"));

    reminder::List back;
    size_t skipped = 0;
    TEST_ASSERT_TRUE(reminder::json::parse(buf, strlen(buf), back, &skipped));
    TEST_ASSERT_EQUAL_size_t(0, skipped);
    TEST_ASSERT_EQUAL_size_t(2, back.count);

    TEST_ASSERT_TRUE(back.items[0].has_time);
    TEST_ASSERT_EQUAL_INT(14, back.items[0].hour);
    TEST_ASSERT_EQUAL_INT(30, back.items[0].minute);
    TEST_ASSERT_TRUE(back.items[1].has_time);
    TEST_ASSERT_EQUAL_INT(9, back.items[1].hour);
    TEST_ASSERT_EQUAL_INT(7, back.items[1].repeat_days);
}

/// Старый файл без времени читается как прежде: срок на весь день. Иначе
/// обновление прошивки превратило бы все напоминания в «полночь».
void test_parse_old_file_without_time()
{
    const char* text =
        "{\"reminders\":["
        "{\"text\":\"старое\",\"due\":\"2026-03-15\",\"repeat\":90}"
        "]}";

    reminder::List back;
    size_t skipped = 0;
    TEST_ASSERT_TRUE(reminder::json::parse(text, strlen(text), back, &skipped));
    TEST_ASSERT_EQUAL_size_t(0, skipped);
    TEST_ASSERT_EQUAL_size_t(1, back.count);
    TEST_ASSERT_FALSE(back.items[0].has_time);
    TEST_ASSERT_EQUAL_INT(0, back.items[0].hour);
    TEST_ASSERT_EQUAL_INT(0, back.items[0].minute);
}

/// Битая дата со временем пропускается так же, как битая дата.
void test_parse_skips_bad_time()
{
    const char* text =
        "{\"reminders\":["
        "{\"text\":\"хорошее\",\"due\":\"2026-03-15T14:30\",\"repeat\":0},"
        "{\"text\":\"плохой час\",\"due\":\"2026-03-15T24:00\",\"repeat\":0},"
        "{\"text\":\"плохая минута\",\"due\":\"2026-03-15T10:61\",\"repeat\":0}"
        "]}";

    reminder::List back;
    size_t skipped = 0;
    TEST_ASSERT_TRUE(reminder::json::parse(text, strlen(text), back, &skipped));
    TEST_ASSERT_EQUAL_size_t(1, back.count);
    TEST_ASSERT_EQUAL_size_t(2, skipped);
    TEST_ASSERT_TRUE(back.items[0].has_time);
}

int main(int, char**)
{
    UNITY_BEGIN();

    RUN_TEST(test_write_empty);
    RUN_TEST(test_round_trip);
    RUN_TEST(test_round_trip_special_chars);
    RUN_TEST(test_parse_skips_bad_items);
    RUN_TEST(test_parse_archived_needs_done_date);
    RUN_TEST(test_parse_broken_json);
    RUN_TEST(test_parse_over_limit);
    RUN_TEST(test_write_small_buffer);
    RUN_TEST(test_write_keeps_utf8_readable);
    RUN_TEST(test_round_trip_with_time);
    RUN_TEST(test_parse_old_file_without_time);
    RUN_TEST(test_parse_skips_bad_time);

    return UNITY_END();
}
