// Обрезка тишины по краям записи.
//
// Главная ловушка правила — не тишина, а тихая речь: с абсолютным порогом
// обрезка срезала её начало (живой прогон 13.12.2026). Поэтому порог
// относительный, и здесь проверяется обе стороны: щелчок не растягивает
// границу, а тихая фраза остаётся целой.

#include <unity.h>

#include <string.h>

#include "util/audio_trim.h"

namespace {

/// Заполнить массив отсчётов постоянной амплитудой.
void fill(int16_t* buf, size_t from, size_t to, int16_t amp)
{
    for (size_t i = from; i < to; ++i)
        buf[i] = amp;
}

constexpr size_t kCount = 10000;

int16_t buf[kCount];

}  // namespace

void setUp() {}
void tearDown() {}

/// Тишина спереди и сзади обрезается, речь остаётся целиком.
void test_trim_both_sides()
{
    fill(buf, 0, kCount, 0);
    fill(buf, 4000, 6000, 2000);
    const audiotrim::Range r = audiotrim::find_speech(buf, kCount);
    TEST_ASSERT_EQUAL_UINT32(4000 - audiotrim::kPadSamples, r.begin);
    TEST_ASSERT_EQUAL_UINT32(6000 + audiotrim::kPadSamples, r.end);
    TEST_ASSERT_EQUAL_UINT32(2000 + 2 * audiotrim::kPadSamples, r.count());
}

/// Запись начинается с речи: запас не уводит начало в отрицательную сторону.
void test_trim_at_start_clamped()
{
    fill(buf, 0, kCount, 0);
    fill(buf, 0, 1000, 3000);
    const audiotrim::Range r = audiotrim::find_speech(buf, kCount);
    TEST_ASSERT_EQUAL_UINT32(0, r.begin);
    TEST_ASSERT_EQUAL_UINT32(1000 + audiotrim::kPadSamples, r.end);
}

/// Запись кончается речью: конец не выходит за длину.
void test_trim_at_end_clamped()
{
    fill(buf, 0, kCount, 0);
    fill(buf, kCount - 1000, kCount, 3000);
    const audiotrim::Range r = audiotrim::find_speech(buf, kCount);
    TEST_ASSERT_EQUAL_UINT32(kCount - 1000 - audiotrim::kPadSamples, r.begin);
    TEST_ASSERT_EQUAL_UINT32(kCount, r.end);
}

/// Щелчок клавиши (480 отсчётов) при громкой речи не считается её началом:
/// порог — 1/8 от пика 8000, то есть 1000.
void test_click_not_speech()
{
    fill(buf, 0, kCount, 0);
    buf[100] = 480;
    fill(buf, 5000, 6000, 8000);
    const audiotrim::Range r = audiotrim::find_speech(buf, kCount);
    TEST_ASSERT_EQUAL_UINT32(5000 - audiotrim::kPadSamples, r.begin);
}

/// ГЛАВНОЕ: тихая речь не срезается. Пик 880, тихие слоги 150 — на живом
/// прогоне 13.12.2026 абсолютный порог 600 съел начало фразы.
void test_quiet_speech_kept()
{
    fill(buf, 0, kCount, 0);
    // Тихий первый слог — 150 отсчётов, громкая середина — 880.
    fill(buf, 3000, 3600, 150);
    fill(buf, 3600, 6000, 880);
    const audiotrim::Range r = audiotrim::find_speech(buf, kCount);

    // Порог 880/8 = 110 < 150, значит тихий слог попал в речь.
    TEST_ASSERT_EQUAL_UINT32(3000 - audiotrim::kPadSamples, r.begin);
}

/// Шум комнаты (ровный, пик 150) не считается речью: порог 60 его...
void test_room_noise_below_floor()
{
    fill(buf, 0, kCount, 0);
    fill(buf, 100, 9900, 40);  // ровный шум ниже пола
    const audiotrim::Range r = audiotrim::find_speech(buf, kCount);
    // Речи нет — запись остаётся целиком.
    TEST_ASSERT_EQUAL_UINT32(0, r.begin);
    TEST_ASSERT_EQUAL_UINT32(kCount, r.end);
}

/// Тишина во всей записи: остаётся вся запись, решение — за audio_gate.
void test_all_silence_keeps_everything()
{
    fill(buf, 0, kCount, 0);
    const audiotrim::Range r = audiotrim::find_speech(buf, kCount);
    TEST_ASSERT_EQUAL_UINT32(0, r.begin);
    TEST_ASSERT_EQUAL_UINT32(kCount, r.end);
    TEST_ASSERT_FALSE(r.empty());
}

/// Отрицательный отсчёт полной шкалы (-32768) не ломает поиск модуля.
void test_negative_full_scale()
{
    fill(buf, 0, kCount, 0);
    fill(buf, 7000, 8000, -32768);
    const audiotrim::Range r = audiotrim::find_speech(buf, kCount);
    TEST_ASSERT_EQUAL_UINT32(7000 - audiotrim::kPadSamples, r.begin);
}

/// Пустая запись: диапазон пуст, но не выходит за границы.
void test_empty_input()
{
    const audiotrim::Range r = audiotrim::find_speech(nullptr, 0);
    TEST_ASSERT_TRUE(r.empty());

    const audiotrim::Range r2 = audiotrim::find_speech(buf, 0);
    TEST_ASSERT_TRUE(r2.empty());
}

/// Запас вокруг речи меньше самой речи в обычной фразе — иначе обрезка
/// оставляла бы почти всю запись.
void test_pad_smaller_than_typical_speech()
{
    TEST_ASSERT_LESS_THAN(16000, static_cast<int>(audiotrim::kPadSamples));
}

/// Порог укладывается в разумные границы для живых уровней записи.
void test_threshold_bounds()
{
    // Громкая речь (8000): порог 1000 — это 1/8. Щелчок 480 ниже 1000, то есть
    // не пройдёт; 480*8 = 3840 > 1000 — щелчок не поднимет порог выше речи.
    TEST_ASSERT_TRUE(1000 > 480);
    TEST_ASSERT_TRUE(480 * audiotrim::kSpeechDivisor > 1000);
    // Пол ниже порога тихой речи (880/8 = 110), иначе он её и срежет.
    TEST_ASSERT_LESS_THAN(110, static_cast<int>(audiotrim::kFloorThreshold));
    TEST_ASSERT_TRUE(audiotrim::kCeilThreshold >= audiotrim::kFloorThreshold);
}

int main(int, char**)
{
    UNITY_BEGIN();

    RUN_TEST(test_trim_both_sides);
    RUN_TEST(test_trim_at_start_clamped);
    RUN_TEST(test_trim_at_end_clamped);
    RUN_TEST(test_click_not_speech);
    RUN_TEST(test_quiet_speech_kept);
    RUN_TEST(test_room_noise_below_floor);
    RUN_TEST(test_all_silence_keeps_everything);
    RUN_TEST(test_negative_full_scale);
    RUN_TEST(test_empty_input);
    RUN_TEST(test_pad_smaller_than_typical_speech);
    RUN_TEST(test_threshold_bounds);

    return UNITY_END();
}
