// Проверка правила «стоит ли отправлять запись на распознавание».
//
// Правило платное и одностороннее: ошибка в одну сторону стоит денег за пустой
// ответ, ошибка в другую — теряет вопрос человека. Поэтому тесты проверяют не
// только крайние случаи, но и зазор между «тишина» и «тихая речь».

#include <unity.h>

#include <string.h>

#include "util/audio_gate.h"

using audiogate::Verdict;

namespace {

constexpr size_t kMin = 10000;  // минимум для тестов, не боевое значение

Verdict decide(size_t bytes, uint8_t peak)
{
    return audiogate::decide(bytes, kMin, peak);
}

}  // namespace

/// Нормальная запись: хватает длины и есть громкие отсчёты.
void test_normal_recording_passes()
{
    TEST_ASSERT_EQUAL(static_cast<int>(Verdict::Ok), static_cast<int>(decide(kMin, 30)));
    TEST_ASSERT_EQUAL(static_cast<int>(Verdict::Ok), static_cast<int>(decide(kMin * 3, 100)));
}

/// Короче минимума — щелчок клавиши, а не фраза.
void test_short_recording_rejected()
{
    TEST_ASSERT_EQUAL(static_cast<int>(Verdict::TooShort), static_cast<int>(decide(kMin - 1, 100)));
    TEST_ASSERT_EQUAL(static_cast<int>(Verdict::TooShort), static_cast<int>(decide(0, 0)));
}

/// Длина проверяется раньше тишины: на короткой записи сказать «в записи тихо»
/// значит объяснять не ту причину.
void test_short_checked_before_silence()
{
    TEST_ASSERT_EQUAL(static_cast<int>(Verdict::TooShort), static_cast<int>(decide(kMin - 1, 0)));
}

/// Шум комнаты и щелчок клавиши вместо голоса: пик ниже порога тишины.
void test_room_noise_rejected()
{
    TEST_ASSERT_EQUAL(static_cast<int>(Verdict::Silent), static_cast<int>(decide(kMin, 0)));
    TEST_ASSERT_EQUAL(static_cast<int>(Verdict::Silent), static_cast<int>(decide(kMin, 1)));
    // Щелчок Ctrl+E даёт пик 6 (живой замер) — это не вопрос.
    TEST_ASSERT_EQUAL(static_cast<int>(Verdict::Silent), static_cast<int>(decide(kMin, 6)));
    TEST_ASSERT_EQUAL(static_cast<int>(Verdict::Silent), static_cast<int>(decide(kMin, audiogate::kSilenceLevel - 1)));
}

/// На самом пороге — уже не тишина: граница включающая, иначе тихая речь ровно
/// у порога терялась бы.
void test_level_at_threshold_passes()
{
    TEST_ASSERT_EQUAL(static_cast<int>(Verdict::Ok), static_cast<int>(decide(kMin, audiogate::kSilenceLevel)));
}

/// Порог оставляет запас: шум комнаты (до 3) и начало речи (около 25) не
/// пересекаются, поэтому правило не режет тихую речь.
void test_gap_between_noise_and_speech()
{
    TEST_ASSERT_LESS_THAN(25, audiogate::kSilenceLevel);
    TEST_ASSERT_EQUAL(static_cast<int>(Verdict::Ok), static_cast<int>(decide(kMin, 25)));
    TEST_ASSERT_EQUAL(static_cast<int>(Verdict::Ok), static_cast<int>(decide(kMin, 60)));
}

int main(int, char**)
{
    UNITY_BEGIN();

    RUN_TEST(test_normal_recording_passes);
    RUN_TEST(test_short_recording_rejected);
    RUN_TEST(test_short_checked_before_silence);
    RUN_TEST(test_room_noise_rejected);
    RUN_TEST(test_level_at_threshold_passes);
    RUN_TEST(test_gap_between_noise_and_speech);

    return UNITY_END();
}
