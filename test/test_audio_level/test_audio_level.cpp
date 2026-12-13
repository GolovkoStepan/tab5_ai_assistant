// Громкость фраз синтеза: выравнивание пика и запас по шкале.
//
// Правило кажется арифметикой на один делитель, но все три ограничения
// появились из-за конкретных дефектов звука: «давится» громкая фраза,
// растягивается шум, щёлкает переполнение. И первая версия с целым
// коэффициентом не подтягивала ничего — округление съедало дробь. Проверяются
// они здесь, а не на слух у платы.

#include <unity.h>

#include "util/audio_level.h"

namespace {

constexpr int32_t kFull = 32767;
constexpr int32_t kTarget = kFull * audiolevel::kTargetPercent / 100;

/// Усилить один отсчёт при заданном пике и вернуть результат.
int16_t boosted(int16_t sample, int32_t peak)
{
    int16_t buf[1] = {sample};
    audiolevel::apply(buf, 1, audiolevel::gain_for(peak));
    return buf[0];
}

/// Шкала 16 бит: 0..100 %, процент переводится в отсчёты.
int32_t percent(int p)
{
    return kFull * p / 100;
}

}  // namespace

/// Звук уже на цели и громче — не трогаем. Резать вниз нельзя: «давится».
void test_loud_phrase_untouched()
{
    TEST_ASSERT_EQUAL_INT(audiolevel::kGainOne, audiolevel::gain_for(kTarget));
    TEST_ASSERT_EQUAL_INT(audiolevel::kGainOne, audiolevel::gain_for(kFull));
    TEST_ASSERT_EQUAL_INT(audiolevel::kGainOne, audiolevel::gain_for(kTarget + 1));
}

/// Живой замер 12.12.2026: пик 84 % — чуть ниже цели, усиливается слегка.
void test_real_measurement_mild_boost()
{
    const int gain = audiolevel::gain_for(percent(84));
    TEST_ASSERT_TRUE(gain > audiolevel::kGainOne);
    // 95/84 = 1.13 — это 289/256, не «в два раза».
    TEST_ASSERT_INT_WITHIN(10, static_cast<int>(audiolevel::kGainOne * 1.13), gain);
}

/// Тихая фраза подтягивается к цели: коэффициент 1.9, а не 1 и не 2.
void test_quiet_phrase_boosted()
{
    const int gain = audiolevel::gain_for(percent(50));
    TEST_ASSERT_INT_WITHIN(audiolevel::kGainOne / 20, static_cast<int>(audiolevel::kGainOne * 1.9), gain);
    TEST_ASSERT_TRUE(gain > audiolevel::kGainOne);
}

/// Потолок усиления: почти тишину не растягиваем в десятки раз.
void test_boost_capped()
{
    TEST_ASSERT_EQUAL_INT(audiolevel::kMaxBoost * audiolevel::kGainOne, audiolevel::gain_for(1));
    TEST_ASSERT_EQUAL_INT(audiolevel::kMaxBoost * audiolevel::kGainOne, audiolevel::gain_for(percent(5)));
}

/// Ноль и мусор за шкалой — не трогаем: усиливать нечего или нечего портить.
void test_invalid_peak_untouched()
{
    TEST_ASSERT_EQUAL_INT(audiolevel::kGainOne, audiolevel::gain_for(0));
    TEST_ASSERT_EQUAL_INT(audiolevel::kGainOne, audiolevel::gain_for(-5000));
    TEST_ASSERT_EQUAL_INT(audiolevel::kGainOne, audiolevel::gain_for(kFull + 1));
}

/// Усиление поднимает отсчёты и не выходит за 16-битную шкалу.
void test_apply_clamps()
{
    const int gain = 4 * audiolevel::kGainOne;
    int16_t buf[4] = {100, -100, 20000, -20000};
    audiolevel::apply(buf, 4, gain);
    TEST_ASSERT_EQUAL_INT16(400, buf[0]);
    TEST_ASSERT_EQUAL_INT16(-400, buf[1]);
    TEST_ASSERT_EQUAL_INT16(32767, buf[2]);   // 80000 → потолок
    TEST_ASSERT_EQUAL_INT16(-32768, buf[3]);  // −80000 → низ
}

/// Коэффициент «не менять» и nullptr ничего не портят.
void test_apply_noop()
{
    int16_t buf[2] = {1000, -1000};
    audiolevel::apply(buf, 2, audiolevel::kGainOne);
    TEST_ASSERT_EQUAL_INT16(1000, buf[0]);
    TEST_ASSERT_EQUAL_INT16(-1000, buf[1]);
    audiolevel::apply(nullptr, 2, 4 * audiolevel::kGainOne);  // не должно упасть
}

/// Пик фразы, подтянутый к цели, действительно упирается в неё.
///
/// Допуск — 1 % полной шкалы, а не отсчёт: коэффициент хранится в 1/256, и это
/// осознанная точность (0,4 %). Ужесточать дробь незачем — 300 отсчётов на слух
/// неотличимы, а 16-битное умножение в горячем цикле дешевле.
void test_boosted_peak_reaches_target()
{
    // С 7 % и выше: ниже упирается потолок ×16 (95/6 = 15.8), и это проверено
    // отдельно — растягивать почти тишину сильнее нам не нужно.
    for (int p = 7; p <= 94; p += 1) {
        const int16_t peak = static_cast<int16_t>(percent(p));
        TEST_ASSERT_INT_WITHIN(kFull / 100, kTarget, boosted(peak, peak));
    }
}

/// Цель ниже полной шкалы: запас под интерполяцию динамика.
void test_target_leaves_headroom()
{
    TEST_ASSERT_TRUE(audiolevel::kTargetPercent <= 97);
    TEST_ASSERT_TRUE(audiolevel::kTargetPercent >= 90);
}

int main(int, char**)
{
    UNITY_BEGIN();

    RUN_TEST(test_loud_phrase_untouched);
    RUN_TEST(test_real_measurement_mild_boost);
    RUN_TEST(test_quiet_phrase_boosted);
    RUN_TEST(test_boost_capped);
    RUN_TEST(test_invalid_peak_untouched);
    RUN_TEST(test_apply_clamps);
    RUN_TEST(test_apply_noop);
    RUN_TEST(test_boosted_peak_reaches_target);
    RUN_TEST(test_target_leaves_headroom);

    return UNITY_END();
}
