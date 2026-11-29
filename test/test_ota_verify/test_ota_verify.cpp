// Тесты правил годности прошивки после OTA.
//
// Главное, что здесь проверяется, — не «сработает ли откат», а что счётчик
// попыток не откатывает исправную прошивку и не оставляет плату в вечном цикле
// перезагрузок.

#include <unity.h>

#include <string.h>

#include "util/ota_verify.h"

namespace {

otaverify::State garbage()
{
    otaverify::State state;
    memset(&state, 0xA5, sizeof(state));  // мусор после холодного старта
    return state;
}

}  // namespace

void test_fresh_state_is_valid_and_empty()
{
    const otaverify::State state = otaverify::fresh();
    TEST_ASSERT_TRUE(otaverify::valid(state));
    TEST_ASSERT_EQUAL_UINT8(0, state.boots);
    TEST_ASSERT_FALSE(state.confirmed);
    TEST_ASSERT_FALSE(otaverify::should_rollback(state));
}

void test_garbage_rtс_is_not_valid()
{
    TEST_ASSERT_FALSE(otaverify::valid(garbage()));
}

void test_first_boot_after_ota_is_pending_verify()
{
    otaverify::State state = otaverify::fresh();
    const otaverify::BootAction action = otaverify::on_boot(state, "1.2.0");

    TEST_ASSERT_EQUAL_INT(static_cast<int>(otaverify::BootAction::PendingVerify), static_cast<int>(action));
    TEST_ASSERT_EQUAL_UINT8(1, state.boots);
    TEST_ASSERT_EQUAL_STRING("1.2.0", state.version);
}

void test_second_boot_is_last_chance()
{
    otaverify::State state = otaverify::fresh();
    otaverify::on_boot(state, "1.2.0");  // первый старт не подтвердился
    const otaverify::BootAction action = otaverify::on_boot(state, "1.2.0");

    // Вторая попытка ещё идёт: откат начнётся только если и она не подтвердится.
    TEST_ASSERT_EQUAL_INT(static_cast<int>(otaverify::BootAction::LastChance), static_cast<int>(action));
    TEST_ASSERT_EQUAL_UINT8(2, state.boots);
    TEST_ASSERT_FALSE(otaverify::should_rollback(state));
}

void test_third_boot_rolls_back()
{
    otaverify::State state = otaverify::fresh();
    otaverify::on_boot(state, "1.2.0");
    otaverify::on_boot(state, "1.2.0");
    const otaverify::BootAction action = otaverify::on_boot(state, "1.2.0");

    TEST_ASSERT_EQUAL_INT(static_cast<int>(otaverify::BootAction::Rollback), static_cast<int>(action));
    TEST_ASSERT_TRUE(otaverify::should_rollback(state));
}

void test_confirmed_image_boots_normally_forever()
{
    otaverify::State state = otaverify::fresh();
    otaverify::on_boot(state, "1.2.0");
    otaverify::mark_confirmed(state);

    // Десять перезагрузок исправной прошивки не должны ни откатывать её,
    // ни накапливать попытки.
    for (int i = 0; i < 10; ++i) {
        const otaverify::BootAction action = otaverify::on_boot(state, "1.2.0");
        TEST_ASSERT_EQUAL_INT(static_cast<int>(otaverify::BootAction::Normal), static_cast<int>(action));
    }
    TEST_ASSERT_FALSE(otaverify::should_rollback(state));
    TEST_ASSERT_EQUAL_UINT8(0, state.boots);
}

void test_version_change_resets_counter()
{
    // Владелец прошил новую версию по кабелю поверх «неудачной»: старые
    // попытки к ней не относятся, иначе исправная прошивка откатилась бы.
    otaverify::State state = otaverify::fresh();
    otaverify::on_boot(state, "1.2.0");
    otaverify::on_boot(state, "1.2.0");
    otaverify::on_boot(state, "1.2.0");
    TEST_ASSERT_TRUE(otaverify::should_rollback(state));

    const otaverify::BootAction action = otaverify::on_boot(state, "1.3.0");
    TEST_ASSERT_EQUAL_INT(static_cast<int>(otaverify::BootAction::PendingVerify), static_cast<int>(action));
    TEST_ASSERT_EQUAL_UINT8(1, state.boots);
    TEST_ASSERT_FALSE(otaverify::should_rollback(state));
}

void test_garbage_state_starts_as_first_boot()
{
    // Сняли питание — RTC обнулилась в мусор. Это не повод откатывать:
    // начинаем счёт заново.
    otaverify::State state = garbage();
    const otaverify::BootAction action = otaverify::on_boot(state, "1.2.0");

    TEST_ASSERT_EQUAL_INT(static_cast<int>(otaverify::BootAction::PendingVerify), static_cast<int>(action));
    TEST_ASSERT_TRUE(otaverify::valid(state));
    TEST_ASSERT_FALSE(otaverify::should_rollback(state));
}

void test_garbage_state_reports_no_rollback()
{
    const otaverify::State state = garbage();
    TEST_ASSERT_FALSE(otaverify::should_rollback(state));
}

void test_empty_version_is_normal()
{
    // Версия не известна — судить не о чем, откатывать нечего.
    otaverify::State state = otaverify::fresh();
    const otaverify::BootAction action = otaverify::on_boot(state, "");
    TEST_ASSERT_EQUAL_INT(static_cast<int>(otaverify::BootAction::Normal), static_cast<int>(action));

    const otaverify::BootAction null_action = otaverify::on_boot(state, nullptr);
    TEST_ASSERT_EQUAL_INT(static_cast<int>(otaverify::BootAction::Normal), static_cast<int>(null_action));
}

void test_boots_do_not_overflow()
{
    // После отката счётчик не должен расти бесконечно: uint8_t переполнился бы
    // и «много попыток» стало бы «ноль попыток».
    otaverify::State state = otaverify::fresh();
    for (int i = 0; i < 500; ++i) {
        otaverify::on_boot(state, "1.2.0");
    }
    TEST_ASSERT_EQUAL_UINT8(otaverify::kMaxUnconfirmedBoots + 1, state.boots);
    TEST_ASSERT_TRUE(otaverify::should_rollback(state));
}

void test_confirmed_resets_boots()
{
    otaverify::State state = otaverify::fresh();
    otaverify::on_boot(state, "1.2.0");
    otaverify::on_boot(state, "1.2.0");
    TEST_ASSERT_EQUAL_UINT8(2, state.boots);

    otaverify::mark_confirmed(state);
    TEST_ASSERT_EQUAL_UINT8(0, state.boots);
    TEST_ASSERT_TRUE(state.confirmed);
    TEST_ASSERT_FALSE(otaverify::should_rollback(state));
}

void test_rollback_reason_is_readable()
{
    const otaverify::State state = otaverify::fresh();
    char out[128];
    const size_t len = otaverify::rollback_reason(state, out, sizeof(out));

    TEST_ASSERT_TRUE(len > 0);
    TEST_ASSERT_EQUAL_INT(static_cast<int>(len), static_cast<int>(strlen(out)));
    TEST_ASSERT_TRUE(strstr(out, "прежнюю") != nullptr);
}

void test_rollback_reason_handles_small_buffer()
{
    const otaverify::State state = otaverify::fresh();
    char out[8];
    otaverify::rollback_reason(state, out, sizeof(out));

    // Строка обязана быть завершена нулём, даже если не влезла.
    TEST_ASSERT_EQUAL_INT(0, static_cast<int>(out[sizeof(out) - 1]));
}

void test_rollback_reason_handles_null_buffer()
{
    const otaverify::State state = otaverify::fresh();
    TEST_ASSERT_EQUAL_INT(0, static_cast<int>(otaverify::rollback_reason(state, nullptr, 0)));
    char out[4];
    TEST_ASSERT_EQUAL_INT(0, static_cast<int>(otaverify::rollback_reason(state, out, 0)));
}

void test_normal_boot_does_not_consume_attempts()
{
    // Найдено на живой плате 28.11.2026: счётчик рос на каждой обычной
    // загрузке, и третье включение исправной платы считалось «прошивка не
    // подтвердилась». Обычная загрузка не должна трогать счётчик вовсе.
    otaverify::State state = otaverify::fresh();
    for (int i = 0; i < 20; ++i) {
        const otaverify::BootAction action = otaverify::for_partition(false, state, "1.2.0");
        TEST_ASSERT_EQUAL_INT(static_cast<int>(otaverify::BootAction::Normal), static_cast<int>(action));
    }
    TEST_ASSERT_EQUAL_UINT8(0, state.boots);
    TEST_ASSERT_FALSE(otaverify::should_rollback(state));
}

void test_pending_partition_counts_attempts()
{
    // А вот образ, который загрузчик ждёт подтвердить, — считаем как раньше.
    otaverify::State state = otaverify::fresh();
    const otaverify::BootAction first = otaverify::for_partition(true, state, "1.2.0");
    TEST_ASSERT_EQUAL_INT(static_cast<int>(otaverify::BootAction::PendingVerify), static_cast<int>(first));
    TEST_ASSERT_EQUAL_UINT8(1, state.boots);

    const otaverify::BootAction second = otaverify::for_partition(true, state, "1.2.0");
    TEST_ASSERT_EQUAL_INT(static_cast<int>(otaverify::BootAction::LastChance), static_cast<int>(second));

    const otaverify::BootAction third = otaverify::for_partition(true, state, "1.2.0");
    TEST_ASSERT_EQUAL_INT(static_cast<int>(otaverify::BootAction::Rollback), static_cast<int>(third));
}

void test_normal_boot_clears_leftover_rollback_state()
{
    // Образ откатился, а счётчик в RTC остался исчерпанным. Текущая прошивка
    // работает — это видно по тому, что раздел не ждёт подтверждения. Старое
    // состояние не должно тянуться дальше и пугать следующим стартом.
    otaverify::State state = otaverify::fresh();
    otaverify::for_partition(true, state, "1.2.0");
    otaverify::for_partition(true, state, "1.2.0");
    otaverify::for_partition(true, state, "1.2.0");
    TEST_ASSERT_TRUE(otaverify::should_rollback(state));

    const otaverify::BootAction action = otaverify::for_partition(false, state, "1.1.0");
    TEST_ASSERT_EQUAL_INT(static_cast<int>(otaverify::BootAction::Normal), static_cast<int>(action));
    TEST_ASSERT_FALSE(otaverify::should_rollback(state));
    TEST_ASSERT_EQUAL_UINT8(0, state.boots);
}

void test_confirmed_then_normal_boots_stay_normal()
{
    // Полный путь: обновились, подтвердили, живём. Дальше — только обычные
    // старты, без откатов.
    otaverify::State state = otaverify::fresh();
    otaverify::for_partition(true, state, "1.2.0");
    otaverify::mark_confirmed(state);

    for (int i = 0; i < 10; ++i) {
        const otaverify::BootAction action = otaverify::for_partition(false, state, "1.2.0");
        TEST_ASSERT_EQUAL_INT(static_cast<int>(otaverify::BootAction::Normal), static_cast<int>(action));
    }
    TEST_ASSERT_FALSE(otaverify::should_rollback(state));
}

/// Новая версия после подтверждённой — не «уже подтверждена».
///
/// Найдено на плате 28.11.2026 при прогоне С11 части 2. Порядок проверок был
/// «сначала confirmed, потом версия», и после OTA плата видела подтверждение
/// ОТ ПРЕЖНЕЙ версии, считала старт обычным и не считала попыток вовсе. Откат
/// при этом вершил загрузчик по своим правилам — на втором старте вместо
/// третьего, — и наш счётчик в нём не участвовал. То есть Р-054 не работала.
void test_new_version_after_confirmed_is_pending()
{
    otaverify::State state = otaverify::fresh();
    otaverify::on_boot(state, "1.2.0");
    otaverify::mark_confirmed(state);
    TEST_ASSERT_TRUE(state.confirmed);

    // Пришла новая прошивка (OTA): она ждёт подтверждения, а не «уже годна».
    const otaverify::BootAction action = otaverify::on_boot(state, "1.2.1");
    TEST_ASSERT_EQUAL_INT(static_cast<int>(otaverify::BootAction::PendingVerify), static_cast<int>(action));
    TEST_ASSERT_FALSE(state.confirmed);
    TEST_ASSERT_EQUAL_UINT8(1, state.boots);
    TEST_ASSERT_EQUAL_STRING("1.2.1", state.version);
}

/// После смены версии счётчик идёт до конца и приводит к откату.
void test_new_version_reaches_rollback_on_third_boot()
{
    otaverify::State state = otaverify::fresh();
    otaverify::on_boot(state, "1.2.0");
    otaverify::mark_confirmed(state);

    // Первый старт новой версии — ждёт подтверждения.
    TEST_ASSERT_EQUAL_INT(
        static_cast<int>(otaverify::BootAction::PendingVerify), static_cast<int>(otaverify::on_boot(state, "1.2.2")));
    // Второй — последний шанс.
    TEST_ASSERT_EQUAL_INT(
        static_cast<int>(otaverify::BootAction::LastChance), static_cast<int>(otaverify::on_boot(state, "1.2.2")));
    // Третий — откат.
    TEST_ASSERT_EQUAL_INT(
        static_cast<int>(otaverify::BootAction::Rollback), static_cast<int>(otaverify::on_boot(state, "1.2.2")));
}

int main(int, char**)
{
    UNITY_BEGIN();

    RUN_TEST(test_fresh_state_is_valid_and_empty);
    RUN_TEST(test_garbage_rtс_is_not_valid);
    RUN_TEST(test_first_boot_after_ota_is_pending_verify);
    RUN_TEST(test_second_boot_is_last_chance);
    RUN_TEST(test_third_boot_rolls_back);
    RUN_TEST(test_confirmed_image_boots_normally_forever);
    RUN_TEST(test_version_change_resets_counter);
    RUN_TEST(test_new_version_after_confirmed_is_pending);
    RUN_TEST(test_new_version_reaches_rollback_on_third_boot);
    RUN_TEST(test_garbage_state_starts_as_first_boot);
    RUN_TEST(test_garbage_state_reports_no_rollback);
    RUN_TEST(test_empty_version_is_normal);
    RUN_TEST(test_boots_do_not_overflow);
    RUN_TEST(test_confirmed_resets_boots);
    RUN_TEST(test_rollback_reason_is_readable);
    RUN_TEST(test_rollback_reason_handles_small_buffer);
    RUN_TEST(test_rollback_reason_handles_null_buffer);
    RUN_TEST(test_normal_boot_does_not_consume_attempts);
    RUN_TEST(test_pending_partition_counts_attempts);
    RUN_TEST(test_normal_boot_clears_leftover_rollback_state);
    RUN_TEST(test_confirmed_then_normal_boots_stay_normal);

    return UNITY_END();
}
