// Напоминания: календарная арифметика, повторы, состояния. Без Arduino.
//
// Почему своя арифметика дат, а не time_t и mktime. mktime() на ESP32 зависит
// от переменной TZ, то есть от глобального состояния, которое выставляет
// hw/clock при смене настроек. Одна и та же функция дала бы разные ответы до и
// после смены пояса, а тест на хосте — третий ответ. Здесь даты — обычные
// числа, и результат одинаков везде.
//
// Почему «дни» через порядковый номер. Разница дат и прибавление срока — это
// переход «дата → число → дата». Считать високосные годы в лоб (365/366) легко
// ошибиться на день, а ошибка на день в напоминании выглядит как «не сработало
// в срок» и ищется долго. Порядковый номер считается один раз и одинаково для
// всех функций.
//
// **Время суток — вторая координата, а не замена первой.** Срок со временем
// сравнивается по минутам, срок без времени — по дням (это прежнее поведение,
// и оно верное: «15 марта» — это весь день, а не полночь). Сравнение идёт в
// одном месте — `state_on`, — чтобы баннер, список и инструменты агента не
// разошлись в том, что считать наступившим.

#include "util/reminder.h"

#include <stdio.h>
#include <string.h>

namespace reminder {
namespace {

/// Самое раннее допустимое значение года.
///
/// Те же рамки, что у `isotime::is_valid`: RTC без заряда отдаёт «2000-01--1»,
/// и напоминание на 2000 год не должно сохраняться как настоящее.
constexpr int kMinYear = 2020;
constexpr int kMaxYear = 2099;

/// Дней от 1970-01-01 до 2020-01-01 — смещение для day_number().
///
/// Считается через ту же функцию, но константой, чтобы не завести рекурсию:
/// 50 лет по 365 плюс 13 високосных (1972, 1976, …, 2016) = 18262.
constexpr long kEpochTo2020 = 18262;

/// Дни в месяцах невисокосного года.
constexpr int kMonthDays[12] = {31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31};

/// Склонение существительного после числа.
///
/// Русский счёт: 1 день, 2 дня, 5 дней, 11 дней, 21 день. Сделать это в
/// одном месте дешевле, чем ловить «2 день» в пяти строках интерфейса.
const char* plural_days(long n)
{
    const long abs_n = n < 0 ? -n : n;
    const long tail100 = abs_n % 100;
    const long tail10 = abs_n % 10;
    if (tail100 >= 11 && tail100 <= 14) return "дней";
    if (tail10 == 1) return "день";
    if (tail10 >= 2 && tail10 <= 4) return "дня";
    return "дней";
}

/// Склонение часов: 1 час, 2 часа, 5 часов, 11 часов, 21 час.
const char* plural_hours(long n)
{
    const long abs_n = n < 0 ? -n : n;
    const long tail100 = abs_n % 100;
    const long tail10 = abs_n % 10;
    if (tail100 >= 11 && tail100 <= 14) return "часов";
    if (tail10 == 1) return "час";
    if (tail10 >= 2 && tail10 <= 4) return "часа";
    return "часов";
}

/// Склонение минут: «через 1 минуту», «через 2 минуты», «через 5 минут».
///
/// Винительный падеж, а не именительный: минуты всегда стоят после «через» или
/// «просрочено на», то есть в винительном. «Через 1 минута» — ошибка, которая
/// занимает те же байты и глазами не ловится.
const char* plural_minutes(long n)
{
    const long abs_n = n < 0 ? -n : n;
    const long tail100 = abs_n % 100;
    const long tail10 = abs_n % 10;
    if (tail100 >= 11 && tail100 <= 14) return "минут";
    if (tail10 == 1) return "минуту";
    if (tail10 >= 2 && tail10 <= 4) return "минуты";
    return "минут";
}

/// Момент в минутах от эпохи.
long moment_minutes(const Moment& now)
{
    const long d = day_number(now.year, now.month, now.day);
    if (d < 0) return -1;
    return d * 1440 + static_cast<long>(now.hour) * 60 + now.minute;
}

}  // namespace

bool is_leap_year(int year)
{
    return (year % 4 == 0 && year % 100 != 0) || (year % 400 == 0);
}

int days_in_month(int year, int month)
{
    if (month < 1 || month > 12) return 0;
    if (month == 2 && is_leap_year(year)) return 29;
    return kMonthDays[month - 1];
}

bool date_valid(int year, int month, int day)
{
    if (year < kMinYear || year > kMaxYear) return false;
    const int dim = days_in_month(year, month);
    if (dim == 0) return false;
    return day >= 1 && day <= dim;
}

bool time_valid(int hour, int minute)
{
    return hour >= 0 && hour <= 23 && minute >= 0 && minute <= 59;
}

bool moment_valid(const Moment& m)
{
    return date_valid(m.year, m.month, m.day) && time_valid(m.hour, m.minute);
}

bool parse_iso_date(const char* s, int* out_year, int* out_month, int* out_day)
{
    if (s == nullptr || out_year == nullptr || out_month == nullptr || out_day == nullptr) return false;

    // Ровно 10 символов и дефисы на своих местах: иначе это не дата.
    if (strlen(s) != 10) return false;
    if (s[4] != '-' || s[7] != '-') return false;
    for (int i = 0; i < 10; ++i) {
        if (i == 4 || i == 7) continue;
        if (s[i] < '0' || s[i] > '9') return false;
    }

    const int y = (s[0] - '0') * 1000 + (s[1] - '0') * 100 + (s[2] - '0') * 10 + (s[3] - '0');
    const int m = (s[5] - '0') * 10 + (s[6] - '0');
    const int d = (s[8] - '0') * 10 + (s[9] - '0');

    if (!date_valid(y, m, d)) return false;
    *out_year = y;
    *out_month = m;
    *out_day = d;
    return true;
}

bool parse_iso_moment(const char* s, Moment* out, bool* out_has_time)
{
    if (s == nullptr || out == nullptr) return false;
    if (out_has_time != nullptr) *out_has_time = false;

    const size_t len = strlen(s);
    // Две допустимые формы: «ГГГГ-ММ-ДД» (10) и «ГГГГ-ММ-ДДTЧЧ:ММ» (16).
    // Разделитель — «T», как в ISO-8601: пробел в аргументе модели выглядел бы
    // обычным текстом, а «T» однозначно говорит, что дальше время.
    if (len != 10 && len != 16) return false;
    if (len == 16 && (s[10] != 'T' || s[13] != ':')) return false;

    int y = 0;
    int m = 0;
    int d = 0;
    char date[11];
    memcpy(date, s, 10);
    date[10] = '\0';
    if (!parse_iso_date(date, &y, &m, &d)) return false;

    Moment r{};
    r.year = y;
    r.month = m;
    r.day = d;

    if (len == 16) {
        for (int i = 11; i < 16; ++i) {
            if (i == 13) continue;
            if (s[i] < '0' || s[i] > '9') return false;
        }
        r.hour = (s[11] - '0') * 10 + (s[12] - '0');
        r.minute = (s[14] - '0') * 10 + (s[15] - '0');
        if (!time_valid(r.hour, r.minute)) return false;
        if (out_has_time != nullptr) *out_has_time = true;
    }

    *out = r;
    return true;
}

size_t format_iso_date(int year, int month, int day, char* out, size_t out_len)
{
    if (out == nullptr || out_len == 0) return 0;
    const int n = snprintf(out, out_len, "%04d-%02d-%02d", year, month, day);
    if (n <= 0 || static_cast<size_t>(n) + 1 > out_len) {
        out[0] = '\0';
        return 0;
    }
    return static_cast<size_t>(n);
}

size_t format_iso_moment(int year, int month, int day, int hour, int minute, bool has_time, char* out, size_t out_len)
{
    if (out == nullptr || out_len == 0) return 0;
    const int n = has_time ? snprintf(out, out_len, "%04d-%02d-%02dT%02d:%02d", year, month, day, hour, minute)
                           : snprintf(out, out_len, "%04d-%02d-%02d", year, month, day);
    if (n <= 0 || static_cast<size_t>(n) + 1 > out_len) {
        out[0] = '\0';
        return 0;
    }
    return static_cast<size_t>(n);
}

long day_number(int year, int month, int day)
{
    if (!date_valid(year, month, day)) return -1;

    // Дней в годах до текущего: полные годы по 365 плюс високосные.
    long days = 0;
    for (int y = kMinYear; y < year; ++y) {
        days += is_leap_year(y) ? 366 : 365;
    }
    for (int m = 1; m < month; ++m) {
        days += days_in_month(year, m);
    }
    days += day - 1;

    return kEpochTo2020 + days;
}

long days_between(int from_year, int from_month, int from_day, int to_year, int to_month, int to_day)
{
    const long from = day_number(from_year, from_month, from_day);
    const long to = day_number(to_year, to_month, to_day);
    if (from < 0 || to < 0) return 0;
    return to - from;
}

long due_minutes(const Item& item)
{
    const long d = day_number(item.year, item.month, item.day);
    if (d < 0) return -1;
    // Срок «на весь день» начинается в полночь: он и «пора» с этой минуты.
    const long m = item.has_time ? (static_cast<long>(item.hour) * 60 + item.minute) : 0;
    return d * 1440 + m;
}

bool add_days(int year, int month, int day, long days, int* out_year, int* out_month, int* out_day)
{
    if (out_year == nullptr || out_month == nullptr || out_day == nullptr) return false;

    long n = day_number(year, month, day);
    if (n < 0) return false;
    n += days;
    if (n < 0) return false;

    // Обратный переход: от 2020-01-01 вперёд по годам и месяцам. Обычный
    // цикл, а не деление: прибавление срока в 10 лет — это десять шагов.
    long left = n - kEpochTo2020;
    if (left < 0) return false;

    int y = kMinYear;
    while (true) {
        const int len = is_leap_year(y) ? 366 : 365;
        if (left < len) break;
        left -= len;
        ++y;
        if (y > kMaxYear) return false;
    }

    int m = 1;
    while (m <= 12) {
        const int len = days_in_month(y, m);
        if (left < len) break;
        left -= len;
        ++m;
    }
    if (m > 12) return false;

    *out_year = y;
    *out_month = m;
    *out_day = static_cast<int>(left) + 1;
    return true;
}

State state_on(const Item& item, const Moment& now, long* days_left, long* minutes_left)
{
    if (days_left != nullptr) *days_left = 0;
    if (minutes_left != nullptr) *minutes_left = 0;
    if (item.archived) return State::Archived;

    const long diff_days = days_between(now.year, now.month, now.day, item.year, item.month, item.day);
    if (days_left != nullptr) *days_left = diff_days;

    // Срок «на весь день»: он наступает в полночь, поэтому `diff_days == 0`
    // означает «сегодня» на всём протяжении дня. Это прежнее поведение, и оно
    // верное: «15 марта» — не «15 марта в 00:00», а весь день.
    if (!item.has_time) {
        if (minutes_left != nullptr) *minutes_left = diff_days * 1440;
        if (diff_days > 0) return State::Ok;
        if (diff_days == 0) return State::Due;
        return State::Overdue;
    }

    // Срок со временем: сравнение по минутам. День здесь уже не решает —
    // «сегодня в 09:00» в 08:59 ещё впереди, а в 09:01 уже просрочено.
    const long a = due_minutes(item);
    const long b = moment_minutes(now);
    if (a < 0 || b < 0) {
        if (minutes_left != nullptr) *minutes_left = diff_days * 1440;
        if (diff_days > 0) return State::Ok;
        if (diff_days == 0) return State::Due;
        return State::Overdue;
    }

    const long diff_min = a - b;
    if (minutes_left != nullptr) *minutes_left = diff_min;

    if (diff_min > 0) return State::Ok;
    // Ноль минут — эта самая минута. «Пора» и «просрочено на 0 минут» — одно
    // и то же событие, и показывать ноль как просрочку бессмысленно.
    if (diff_min > -1) return State::Due;
    return State::Overdue;
}

size_t state_text(const Item& item, State state, long days_left, long minutes_left, char* out, size_t out_len)
{
    if (out == nullptr || out_len == 0) return 0;
    out[0] = '\0';

    int n = 0;
    switch (state) {
    case State::Archived: n = snprintf(out, out_len, "сделано"); break;
    case State::Due:
        // У срока со временем «сегодня» мало что говорит: человек поставил
        // «через 2 минуты» и ждёт, что это видно. Пишем время.
        n = item.has_time ? snprintf(out, out_len, "сейчас") : snprintf(out, out_len, "сегодня");
        break;
    case State::Overdue: {
        // Со временем — минутами, пока их меньше часа: «просрочено на 5 минут»
        // точнее и понятнее, чем «просрочено на 0 дней».
        if (item.has_time && minutes_left > -60) {
            const long late = -minutes_left;
            n = snprintf(out, out_len, "просрочено на %ld %s", late, plural_minutes(late));
        } else {
            const long late = -days_left;
            n = snprintf(out, out_len, "просрочено на %ld %s", late, plural_days(late));
        }
        break;
    }
    case State::Ok: {
        // «через 1 день» — не «завтра»: завтра наступает после полуночи, а
        // срок может быть и сегодня вечером. Точность здесь важнее красоты.
        if (item.has_time && minutes_left < 60) {
            n = snprintf(out, out_len, "через %ld %s", minutes_left, plural_minutes(minutes_left));
        } else if (item.has_time && minutes_left < 1440) {
            const long hours = minutes_left / 60;
            n = snprintf(out, out_len, "через %ld %s", hours, plural_hours(hours));
        } else {
            n = snprintf(out, out_len, "через %ld %s", days_left, plural_days(days_left));
        }
        break;
    }
    }

    if (n <= 0 || static_cast<size_t>(n) + 1 > out_len) {
        out[0] = '\0';
        return 0;
    }
    return static_cast<size_t>(n);
}

size_t due_text(const Item& item, char* out, size_t out_len)
{
    if (out == nullptr || out_len == 0) return 0;

    // Со временем дата пишется с часами и минутами: иначе список показывал бы
    // «15.03.2027» для срока «15.03.2027 14:30», и человек не смог бы отличить
    // его от напоминания на весь день.
    char date[24];
    int date_len = 0;
    if (item.has_time) {
        date_len = snprintf(
            date, sizeof(date), "%02d.%02d.%04d %02d:%02d", item.day, item.month, item.year, item.hour, item.minute);
    } else {
        date_len = snprintf(date, sizeof(date), "%02d.%02d.%04d", item.day, item.month, item.year);
    }
    if (date_len <= 0 || static_cast<size_t>(date_len) + 1 > sizeof(date)) {
        out[0] = '\0';
        return 0;
    }

    int n = 0;
    if (item.repeat_days > 0) {
        n = snprintf(out, out_len, "%s · каждые %u дн.", date, static_cast<unsigned>(item.repeat_days));
    } else {
        n = snprintf(out, out_len, "%s", date);
    }

    if (n <= 0 || static_cast<size_t>(n) + 1 > out_len) {
        out[0] = '\0';
        return 0;
    }
    return static_cast<size_t>(n);
}

bool validate(const Draft& draft, char* err, size_t err_len)
{
    if (err != nullptr && err_len > 0) err[0] = '\0';

    if (draft.text == nullptr || draft.text_len == 0) {
        if (err != nullptr && err_len > 0) snprintf(err, err_len, "нужен текст напоминания");
        return false;
    }
    // Без завершающего нуля длина считается по всему буферу: текст может
    // прийти из поля ввода, где ноль стоит только в конце.
    if (draft.text_len >= kMaxText) {
        if (err != nullptr && err_len > 0) {
            snprintf(err, err_len, "текст длиннее %u байт — сократите", static_cast<unsigned>(kMaxText - 1));
        }
        return false;
    }
    if (!date_valid(draft.year, draft.month, draft.day)) {
        if (err != nullptr && err_len > 0) {
            snprintf(err, err_len, "дата неверна: %02d.%02d.%04d", draft.day, draft.month, draft.year);
        }
        return false;
    }
    // Время проверяется только когда оно задано: срок «на весь день» времени
    // не имеет, и требовать от него «0:00» значило бы менять поведение старого
    // файла.
    if (draft.has_time && !time_valid(draft.hour, draft.minute)) {
        if (err != nullptr && err_len > 0) {
            snprintf(err, err_len, "время неверно: %02d:%02d — нужно 00:00..23:59", draft.hour, draft.minute);
        }
        return false;
    }
    if (draft.repeat_days < 0 || draft.repeat_days > kCycleLongest) {
        if (err != nullptr && err_len > 0) {
            snprintf(err, err_len, "повтор — от 0 до %d дней (0 — разовое)", kCycleLongest);
        }
        return false;
    }
    return true;
}

bool add(List& list, const Draft& draft, char* err, size_t err_len)
{
    if (err != nullptr && err_len > 0) err[0] = '\0';

    if (!validate(draft, err, err_len)) return false;
    if (list.count >= kMaxReminders) {
        if (err != nullptr && err_len > 0) {
            snprintf(err, err_len, "список полон: %u напоминаний", static_cast<unsigned>(kMaxReminders));
        }
        return false;
    }

    Item& item = list.items[list.count];
    item = Item{};
    memcpy(item.text, draft.text, draft.text_len);
    item.text[draft.text_len] = '\0';
    item.year = static_cast<uint16_t>(draft.year);
    item.month = static_cast<uint8_t>(draft.month);
    item.day = static_cast<uint8_t>(draft.day);
    item.has_time = draft.has_time;
    item.hour = static_cast<uint8_t>(draft.has_time ? draft.hour : 0);
    item.minute = static_cast<uint8_t>(draft.has_time ? draft.minute : 0);
    item.repeat_days = static_cast<uint16_t>(draft.repeat_days);
    ++list.count;
    return true;
}

bool is_past(const Item& item, const Moment& now)
{
    if (!moment_valid(now)) return false;

    // Срок «на весь день» прошёл только когда прошёл весь день: сегодняшнее
    // напоминание ещё не просрочено, даже если время уже 23:00.
    if (!item.has_time) return days_between(now.year, now.month, now.day, item.year, item.month, item.day) < 0;

    // Со временем — по минутам: «сегодня в 14:30» в 15:00 уже прошло, хотя
    // день тот же.
    const long a = due_minutes(item);
    const long b = moment_minutes(now);
    if (a < 0 || b < 0) return false;
    return a < b;
}

bool complete(List& list, size_t index, const Moment& now, char* err, size_t err_len)
{
    if (err != nullptr && err_len > 0) err[0] = '\0';
    if (index >= list.count) {
        if (err != nullptr && err_len > 0) snprintf(err, err_len, "нет такого напоминания");
        return false;
    }

    Item& item = list.items[index];
    if (item.archived) return true;  // уже сделано — не ошибка

    if (!date_valid(now.year, now.month, now.day)) {
        if (err != nullptr && err_len > 0) snprintf(err, err_len, "часы не выставлены — нечего отметить");
        return false;
    }

    if (item.repeat_days > 0) {
        // Повторяющееся не архивируется: сдвигаем срок от ПРЕЖНЕГО срока. Если
        // плата пролежала выключенной полгода, срок не должен прыгать на
        // сегодня — иначе ритм, заданный человеком, тихо сместится.
        int ny = 0;
        int nm = 0;
        int nd = 0;
        if (!add_days(item.year, item.month, item.day, item.repeat_days, &ny, &nm, &nd)) {
            if (err != nullptr && err_len > 0) snprintf(err, err_len, "следующий срок вышел за 2099 год");
            return false;
        }
        item.year = static_cast<uint16_t>(ny);
        item.month = static_cast<uint8_t>(nm);
        item.day = static_cast<uint8_t>(nd);
        // Время суток переносится вместе с датой: «каждые 90 дней в 14:30»
        // должно оставаться в 14:30, а не срабатывать в полночь.
    } else {
        item.archived = true;
    }

    item.done_year = static_cast<uint16_t>(now.year);
    item.done_month = static_cast<uint8_t>(now.month);
    item.done_day = static_cast<uint8_t>(now.day);
    return true;
}

bool remove(List& list, size_t index)
{
    if (index >= list.count) return false;
    for (size_t i = index; i + 1 < list.count; ++i) {
        list.items[i] = list.items[i + 1];
    }
    --list.count;
    return true;
}

bool shift_days(List& list, size_t index, long delta)
{
    if (index >= list.count) return false;
    Item& item = list.items[index];
    int ny = 0;
    int nm = 0;
    int nd = 0;
    if (!add_days(item.year, item.month, item.day, delta, &ny, &nm, &nd)) return false;
    item.year = static_cast<uint16_t>(ny);
    item.month = static_cast<uint8_t>(nm);
    item.day = static_cast<uint8_t>(nd);
    // Время суток не трогаем: «отложить на день» — это про дату.
    return true;
}

size_t fold_case(const char* src, size_t src_len, char* out, size_t out_len)
{
    if (src == nullptr || out == nullptr || out_len == 0) return 0;

    size_t n = 0;
    size_t i = 0;
    while (i < src_len) {
        // Латиница — один байт, кириллица — два. Верхний регистр отличается от
        // нижнего ровно в этих пределах: А-Я (0xD0 0x90..0xAF) против а-я
        // (0xD0 0xB0..0xBF) и Ё/ё (0xD0 0x81 / 0xD1 0x91). Строчные остались
        // как есть, поэтому верхние подтягиваем к ним, а не наоборот.
        const unsigned char c = static_cast<unsigned char>(src[i]);
        if (c < 0x80) {
            char low = static_cast<char>(c);
            if (low >= 'A' && low <= 'Z') low = static_cast<char>(low - 'A' + 'a');
            if (n + 2 > out_len) return 0;
            out[n++] = low;
            ++i;
            continue;
        }

        // Двухбайтовый UTF-8. Здесь три разных случая, и путать их нельзя:
        // строчные «а..п» — D0 B0..BF, «р..я» — D1 80..8F. Поэтому заглавные
        // А..П (D0 90..9F) переходят во второй байт +0x20 при том же первом,
        // а Р..Я (D0 A0..AF) — в другой первый байт (D1). Прибавление 0x20 ко
        // второму байту у Р..Я дало бы D0 C0..CF, то есть не кириллицу и даже
        // не корректный UTF-8. «Ё» (D0 81) — отдельный случай.
        if (c == 0xD0 && i + 1 < src_len) {
            const unsigned char c2 = static_cast<unsigned char>(src[i + 1]);
            if (n + 3 > out_len) return 0;
            if (c2 >= 0x90 && c2 <= 0x9F) {
                out[n++] = static_cast<char>(c);
                out[n++] = static_cast<char>(c2 + 0x20);
            } else if (c2 >= 0xA0 && c2 <= 0xAF) {
                out[n++] = static_cast<char>(0xD1);
                out[n++] = static_cast<char>(c2 - 0x20);
            } else if (c2 == 0x81) {
                // «Ё»: первый байт строчной — D1, а не D0.
                out[n++] = static_cast<char>(0xD1);
                out[n++] = static_cast<char>(0x91);
            } else {
                out[n++] = static_cast<char>(c);
                out[n++] = static_cast<char>(c2);
            }
            i += 2;
            continue;
        }

        if (n + 2 > out_len) return 0;
        out[n++] = static_cast<char>(c);
        ++i;
    }

    if (n + 1 > out_len) return 0;
    out[n] = '\0';
    return n;
}

size_t find_text(const List& list, const char* text, size_t text_len)
{
    if (text == nullptr || text_len == 0) return kNotFound;

    char needle[kMaxText * 2];
    if (fold_case(text, text_len, needle, sizeof(needle)) == 0) return kNotFound;

    // Ищем вхождение, а не точное совпадение: человек и модель называют
    // напоминание частью — «позвонить» вместо «позвонить в сервис». Точное
    // сравнение заставляло бы повторять текст целиком, а его не помнят наизусть.
    for (size_t i = 0; i < list.count; ++i) {
        char hay[kMaxText * 2];
        if (fold_case(list.items[i].text, strlen(list.items[i].text), hay, sizeof(hay)) == 0) continue;
        if (strstr(hay, needle) != nullptr) return i;
    }
    return kNotFound;
}

size_t due_count(const List& list, const Moment& now)
{
    size_t n = 0;
    for (size_t i = 0; i < list.count; ++i) {
        const State st = state_on(list.items[i], now, nullptr, nullptr);
        if (st == State::Due || st == State::Overdue) ++n;
    }
    return n;
}

size_t banner_text(const List& list, const Moment& now, char* out, size_t out_len)
{
    if (out == nullptr || out_len == 0) return 0;
    out[0] = '\0';

    // Ищем самое срочное: минимальная разница в минутах, а не в днях — иначе
    // «через 5 минут» и «через 10 минут» выглядели бы одинаково.
    const Item* worst = nullptr;
    long worst_minutes = 0;
    for (size_t i = 0; i < list.count; ++i) {
        const Item& item = list.items[i];
        if (item.archived) continue;

        long left_min = 0;
        const State st = state_on(item, now, nullptr, &left_min);
        if (st != State::Due && st != State::Overdue) continue;

        if (worst == nullptr || left_min < worst_minutes) {
            worst = &item;
            worst_minutes = left_min;
        }
    }

    if (worst == nullptr) return 0;

    long days_left = 0;
    long minutes_left = 0;
    const State st = state_on(*worst, now, &days_left, &minutes_left);

    char state[64];
    state_text(*worst, st, days_left, minutes_left, state, sizeof(state));

    const size_t extra = due_count(list, now) - 1;
    int n = 0;
    if (extra > 0) {
        n = snprintf(out, out_len, "Напоминание: %s — %s · ещё %u", worst->text, state, static_cast<unsigned>(extra));
    } else {
        n = snprintf(out, out_len, "Напоминание: %s — %s", worst->text, state);
    }

    if (n <= 0 || static_cast<size_t>(n) + 1 > out_len) {
        out[0] = '\0';
        return 0;
    }
    return static_cast<size_t>(n);
}

}  // namespace reminder
