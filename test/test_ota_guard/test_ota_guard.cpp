/*
 * Тесты правила «можно ли начинать запись прошивки при таком питании».
 *
 * Правило записано в плане v1.2.0 как работающее, а в коде его не было до
 * 30.11.2026. Поэтому проверяется не только сам отказ, но и все случаи, когда
 * отказ НЕ нужен: без этого правило легко сделать таким, что обновляться
 * нельзя никогда.
 *
 * Что важно и легко испортить:
 *   - при заряде процент на Tab5 врёт (всегда 100 %), значит отказ по нему
 *     невозможен;
 *   - без аккумулятора процент тоже недостоверен, но обновляться можно;
 *   - порядок проверок: «идёт заряд» должен перебивать низкий процент, иначе
 *     поставивший плату на зарядку человек получил бы отказ;
 *   - граница порога та же, что у баннера о разряде: на 20 % уже нельзя.
 */

#include <unity.h>

#include <string.h>

#include "util/ota_guard.h"

void setUp(void) {}
void tearDown(void) {}

namespace {

otaguard::PowerState state(int level, bool charging, bool absent = false)
{
    otaguard::PowerState p;
    p.level = level;
    p.charging = charging;
    p.battery_absent = absent;
    return p;
}

}  // namespace

// --- Разрешение ---

void test_full_battery_is_ok()
{
    TEST_ASSERT_EQUAL(static_cast<int>(otaguard::Verdict::Ok), static_cast<int>(otaguard::check(state(80, false), 20)));
}

void test_just_above_warn_is_ok()
{
    // 21 % — первый процент, на котором писать можно: порог 20 означает
    // «на 20 уже пора садиться за зарядку», а не «на 20 ещё пиши».
    TEST_ASSERT_EQUAL(static_cast<int>(otaguard::Verdict::Ok), static_cast<int>(otaguard::check(state(21, false), 20)));
}

void test_charging_allows_any_level()
{
    // На заряде процент недостоверен, и 100 % там пишет сама плата.
    // Отказ по такому числу был бы отказом всем, кто поставил плату на
    // зарядку именно ради обновления.
    TEST_ASSERT_EQUAL(static_cast<int>(otaguard::Verdict::Ok), static_cast<int>(otaguard::check(state(100, true), 20)));
    TEST_ASSERT_EQUAL(static_cast<int>(otaguard::Verdict::Ok), static_cast<int>(otaguard::check(state(-1, true), 20)));
}

void test_no_battery_is_ok()
{
    // Пустой отсек: плата работает от USB. Процент при этом гуляет, и
    // запрещать обновление из-за недостоверного числа не за что.
    TEST_ASSERT_EQUAL(
        static_cast<int>(otaguard::Verdict::Ok), static_cast<int>(otaguard::check(state(-1, false, true), 20)));
    TEST_ASSERT_EQUAL(
        static_cast<int>(otaguard::Verdict::Ok), static_cast<int>(otaguard::check(state(3, false, true), 20)));
}

// --- Отказ ---

void test_at_warn_threshold_is_refused()
{
    // Та же граница, что у баннера (`power_guard::level` срабатывает при
    // проценте <= порога). Разные границы дали бы состояние «баннер требует
    // зарядку, а запись начинается».
    TEST_ASSERT_EQUAL(
        static_cast<int>(otaguard::Verdict::BatteryLow), static_cast<int>(otaguard::check(state(20, false), 20)));
}

void test_below_warn_is_refused()
{
    TEST_ASSERT_EQUAL(
        static_cast<int>(otaguard::Verdict::BatteryLow), static_cast<int>(otaguard::check(state(8, false), 20)));
    TEST_ASSERT_EQUAL(
        static_cast<int>(otaguard::Verdict::BatteryLow), static_cast<int>(otaguard::check(state(0, false), 20)));
}

void test_custom_threshold_is_respected()
{
    // Пороги правятся на устройстве (Ctrl+G), и правило обязано ходить за
    // настройкой, а не за константой.
    TEST_ASSERT_EQUAL(
        static_cast<int>(otaguard::Verdict::BatteryLow), static_cast<int>(otaguard::check(state(25, false), 30)));
    TEST_ASSERT_EQUAL(static_cast<int>(otaguard::Verdict::Ok), static_cast<int>(otaguard::check(state(25, false), 20)));
}

// --- Неизвестность ---

void test_unknown_level_is_allowed_with_caveat()
{
    // INA226 не ответил, аккумулятор есть, заряда нет — процент неизвестен.
    // Запрещать нельзя: неизвестность бывает и на исправной плате, а канал
    // обновления нужен именно тогда, когда что-то не так.
    TEST_ASSERT_EQUAL(
        static_cast<int>(otaguard::Verdict::Unknown), static_cast<int>(otaguard::check(state(-1, false), 20)));
}

void test_out_of_range_level_is_unknown()
{
    // Мусор из настроек или из платы не должен читаться как «заряд полный».
    TEST_ASSERT_EQUAL(
        static_cast<int>(otaguard::Verdict::Unknown), static_cast<int>(otaguard::check(state(101, false), 20)));
}

// --- Тексты ---

void test_ok_message_is_empty()
{
    TEST_ASSERT_EQUAL_STRING("", otaguard::message(otaguard::Verdict::Ok));
    TEST_ASSERT_EQUAL_STRING("", otaguard::message(otaguard::Verdict::Unknown));
}

void test_refusal_message_says_action()
{
    // Текст для баннера: что случилось и что делать. Числа нет — процент на
    // разряде виден в трее, а на заряде врёт.
    const char* m = otaguard::message(otaguard::Verdict::BatteryLow);
    TEST_ASSERT_NOT_NULL(strstr(m, "не начата"));
    TEST_ASSERT_NOT_NULL(strstr(m, "зарядку"));
    TEST_ASSERT_NULL(strstr(m, "%"));
}

void test_reason_explains_every_verdict()
{
    char buf[128];

    otaguard::reason(otaguard::Verdict::Ok, state(80, false), 20, buf, sizeof(buf));
    TEST_ASSERT_NOT_NULL(strstr(buf, "80"));
    TEST_ASSERT_NOT_NULL(strstr(buf, "20"));

    otaguard::reason(otaguard::Verdict::BatteryLow, state(8, false), 20, buf, sizeof(buf));
    TEST_ASSERT_NOT_NULL(strstr(buf, "8"));

    otaguard::reason(otaguard::Verdict::Ok, state(-1, true), 20, buf, sizeof(buf));
    TEST_ASSERT_NOT_NULL(strstr(buf, "заряд"));

    otaguard::reason(otaguard::Verdict::Ok, state(-1, false, true), 20, buf, sizeof(buf));
    TEST_ASSERT_NOT_NULL(strstr(buf, "аккумулятора нет"));

    otaguard::reason(otaguard::Verdict::Unknown, state(-1, false), 20, buf, sizeof(buf));
    TEST_ASSERT_NOT_NULL(strstr(buf, "недостоверен"));
}

void test_reason_survives_tiny_buffer()
{
    // Обрезка по буферу не должна падать и не должна оставлять буфер без нуля:
    // эту строку печатает Serial, а `snprintf` уже гарантирует завершение.
    char tiny[8];
    otaguard::reason(otaguard::Verdict::BatteryLow, state(8, false), 20, tiny, sizeof(tiny));
    TEST_ASSERT_TRUE(strlen(tiny) < sizeof(tiny));
}

int main(int, char**)
{
    UNITY_BEGIN();
    RUN_TEST(test_full_battery_is_ok);
    RUN_TEST(test_just_above_warn_is_ok);
    RUN_TEST(test_charging_allows_any_level);
    RUN_TEST(test_no_battery_is_ok);
    RUN_TEST(test_at_warn_threshold_is_refused);
    RUN_TEST(test_below_warn_is_refused);
    RUN_TEST(test_custom_threshold_is_respected);
    RUN_TEST(test_unknown_level_is_allowed_with_caveat);
    RUN_TEST(test_out_of_range_level_is_unknown);
    RUN_TEST(test_ok_message_is_empty);
    RUN_TEST(test_refusal_message_says_action);
    RUN_TEST(test_reason_explains_every_verdict);
    RUN_TEST(test_reason_survives_tiny_buffer);
    return UNITY_END();
}
