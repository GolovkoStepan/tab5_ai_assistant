// Отсев галлюцинаций распознавания.
//
// Правило узкое намеренно: выкидывается пометка в КОНЦЕ текста, а живая речь с
// такими словами внутри остаётся. Эти две стороны и проверяются — иначе чистка
// превращается в цензуру сказанного.

#include <unity.h>

#include <string.h>

#include "util/stt_hallucination.h"

namespace {

/// Прогнать чистку и вернуть результат строкой (буфер статический: в тестах
/// так короче, чем освобождать память).
const char* cleaned(const char* in, size_t* out_len = nullptr)
{
    static char buf[512];
    const size_t len = strlen(in);
    TEST_ASSERT_LESS_THAN_UINT32(sizeof(buf), len + 1);
    memcpy(buf, in, len + 1);
    const size_t n = stthalluc::clean(buf, len);
    if (out_len != nullptr) *out_len = n;
    return buf;
}

}  // namespace

void setUp() {}
void tearDown() {}

/// Пометка одна и составляет весь текст: остаётся пусто.
void test_only_caption_removed()
{
    size_t n = 0;
    TEST_ASSERT_EQUAL_STRING("", cleaned("Продолжение следует…", &n));
    TEST_ASSERT_EQUAL_UINT32(0, n);
}

/// Живая речь + пометка: пометка срезается, речь остаётся целиком.
void test_caption_after_speech_removed()
{
    TEST_ASSERT_EQUAL_STRING("Какая погода в Москве", cleaned("Какая погода в Москве. Продолжение следует."));
}

/// Многоточие и пунктуация не мешают опознать пометку.
void test_punctuation_variants()
{
    TEST_ASSERT_EQUAL_STRING("", cleaned("ПРОДОЛЖЕНИЕ СЛЕДУЕТ!"));
    TEST_ASSERT_EQUAL_STRING("", cleaned("продолжение следует..."));
    TEST_ASSERT_EQUAL_STRING("", cleaned("  Продолжение   следует  "));
}

/// Известные пометки «про субтитры» тоже срезаются.
void test_subtitle_credits_removed()
{
    TEST_ASSERT_EQUAL_STRING("", cleaned("Субтитры сделал DimaTorzok"));
    TEST_ASSERT_EQUAL_STRING("", cleaned("Редактор субтитров А.Синецкая"));
    TEST_ASSERT_EQUAL_STRING("Включи свет", cleaned("Включи свет. Спасибо за просмотр."));
}

/// Две пометки подряд: снимаются обе, а не одна за проход.
void test_two_captions_in_a_row()
{
    TEST_ASSERT_EQUAL_STRING("", cleaned("Продолжение следует. Субтитры сделал DimaTorzok"));
    TEST_ASSERT_EQUAL_STRING("", cleaned("Продолжение следует. Продолжение следует."));
}

/// Живая речь, в которой эти слова — часть смысла, НЕ трогается: пометка не в
/// конце или вокруг неё другие слова.
void test_real_speech_kept()
{
    TEST_ASSERT_EQUAL_STRING(
        "Спасибо за просмотр фильма было интересно", cleaned("Спасибо за просмотр фильма было интересно"));
    TEST_ASSERT_EQUAL_STRING("Расскажи, почему продолжение следует из первой части",
        cleaned("Расскажи, почему продолжение следует из первой части"));
    // Пометка в начале, а не в конце: не наша галлюцинация, а сказанное.
    TEST_ASSERT_EQUAL_STRING("Продолжение следует завтра", cleaned("Продолжение следует завтра"));
}

/// Пометка в НАЧАЛЕ тоже снимается, если после неё конец предложения. Живой
/// прогон 13.12.2026 вернул «Продолжение следует...  Да.» на слово «да».
void test_caption_at_head_removed()
{
    TEST_ASSERT_EQUAL_STRING("Да.", cleaned("Продолжение следует...  Да."));
    TEST_ASSERT_EQUAL_STRING("Включи свет", cleaned("Спасибо за просмотр! Включи свет"));
    TEST_ASSERT_EQUAL_STRING("Какая погода", cleaned("Продолжение следует. Какая погода"));
    TEST_ASSERT_EQUAL_STRING("", cleaned("Продолжение следует."));
    TEST_ASSERT_EQUAL_STRING("", cleaned("Продолжение следует..."));
}

/// Пометка в начале БЕЗ конца предложения — живая речь, не трогаем.
void test_head_without_sentence_end_kept()
{
    TEST_ASSERT_EQUAL_STRING("Продолжение следует завтра", cleaned("Продолжение следует завтра"));
    TEST_ASSERT_EQUAL_STRING(
        "Спасибо за просмотр фильма было интересно", cleaned("Спасибо за просмотр фильма было интересно"));
}

/// Целиком текст из двух пометок, одна в начале, другая в конце.
void test_captions_both_ends()
{
    TEST_ASSERT_EQUAL_STRING("", cleaned("Продолжение следует. Спасибо за просмотр."));
    TEST_ASSERT_EQUAL_STRING("", cleaned("Субтитры сделал DimaTorzok. Продолжение следует."));
    TEST_ASSERT_EQUAL_STRING("Включи свет", cleaned("Продолжение следует. Включи свет. Спасибо за просмотр."));
}

/// Ремарка в звёздочках — другой класс галлюцинации, чем титры: Whisper на
/// неразборчивой тишине выдаёт сценические пометки. Живой прогон 13.12.2026:
/// «*выграет музыка*» на тихую фразу при пике 14.
void test_stage_direction_removed()
{
    TEST_ASSERT_EQUAL_STRING("", cleaned("*выграет музыка*"));
    TEST_ASSERT_EQUAL_STRING("", cleaned("*аплодисменты*"));
    TEST_ASSERT_EQUAL_STRING("Какая погода в Москве", cleaned("Какая погода в Москве. *смех*"));
    TEST_ASSERT_EQUAL_STRING("Какая погода в Москве", cleaned("*смех* Какая погода в Москве"));
    TEST_ASSERT_EQUAL_STRING("", cleaned("*выграет музыка*. Продолжение следует."));
}

/// Звёздочки вокруг одного слова ВНУТРИ живой фразы — не ремарка: человек такое
/// мог сказать, и текст резать нельзя.
void test_stage_direction_inside_speech_kept()
{
    TEST_ASSERT_EQUAL_STRING("Включи свет *пауза* потом выключи", cleaned("Включи свет *пауза* потом выключи"));
}

/// Дописанное прощание в хвосте после речи снимается. Живой прогон
/// 15.12.2026: на записи с громким щелчком в хвосте Whisper вернул
/// «ДИНАМИЧНАЯ МУЗЫКА  Пока!» — вторым сегментом «Пока!».
void test_farewell_tail_removed()
{
    TEST_ASSERT_EQUAL_STRING("ДИНАМИЧНАЯ МУЗЫКА", cleaned("ДИНАМИЧНАЯ МУЗЫКА  Пока!"));
    TEST_ASSERT_EQUAL_STRING("Какая погода в Москве", cleaned("Какая погода в Москве? Пока!"));
    TEST_ASSERT_EQUAL_STRING("Включи свет", cleaned("Включи свет. Пока"));
    TEST_ASSERT_EQUAL_STRING("Включи свет", cleaned("Включи свет… До встречи!"));
    TEST_ASSERT_EQUAL_STRING("Включи свет", cleaned("Включи свет. Пока пока."));
    TEST_ASSERT_EQUAL_STRING("Включи свет", cleaned("Включи свет! Спасибо за просмотр. Пока!"));
}

/// Живое «пока» не трогаем: отдельной фразой, внутри предложения и в начале.
void test_farewell_real_speech_kept()
{
    TEST_ASSERT_EQUAL_STRING("Пока", cleaned("Пока"));
    TEST_ASSERT_EQUAL_STRING("Пока!", cleaned("Пока!"));
    TEST_ASSERT_EQUAL_STRING("Подожди пока", cleaned("Подожди пока"));
    TEST_ASSERT_EQUAL_STRING("Пока, я перезвоню", cleaned("Пока, я перезвоню"));
    TEST_ASSERT_EQUAL_STRING("До свидания, скажи пока погода", cleaned("До свидания, скажи пока погода"));
    TEST_ASSERT_EQUAL_STRING("Включи свет пока", cleaned("Включи свет пока"));
    TEST_ASSERT_EQUAL_STRING("Какая погода в Москве пока", cleaned("Какая погода в Москве пока"));
}

/// Обычный текст без пометок не меняется вообще.
void test_clean_text_untouched()
{
    const char* in = "Напомни купить фильтр для очистителя воздуха завтра утром";
    TEST_ASSERT_EQUAL_STRING(in, cleaned(in));
}

/// Возвращается новая длина, и она честная.
void test_returns_new_length()
{
    size_t n = 0;
    const char* out = cleaned("Включи свет. Продолжение следует", &n);
    TEST_ASSERT_EQUAL_UINT32(strlen(out), n);
}

/// Пустая строка и nullptr не роняют.
void test_empty_input()
{
    char buf[1] = {'\0'};
    TEST_ASSERT_EQUAL_UINT32(0, stthalluc::clean(buf, 0));
    TEST_ASSERT_EQUAL_UINT32(0, stthalluc::clean(nullptr, 0));
    TEST_ASSERT_EQUAL_UINT32(0, stthalluc::clean(nullptr, 10));
}

/// Половина кириллического символа на конце не появляется: разрез идёт по
/// границе UTF-8. Проверяем, что результат — валидная строка: число байт-начал
/// символов совпадает с числом символов.
void test_cut_on_utf8_boundary()
{
    size_t n = 0;
    const char* out = cleaned("Привет. Продолжение следует", &n);
    TEST_ASSERT_EQUAL_STRING("Привет", out);
    // «Привет» — шесть символов по два байта.
    TEST_ASSERT_EQUAL_UINT32(12, n);
    size_t heads = 0;
    for (size_t i = 0; i < n; ++i) {
        if ((static_cast<unsigned char>(out[i]) & 0xC0) != 0x80) ++heads;
    }
    TEST_ASSERT_EQUAL_UINT32(6, heads);
}

int main(int, char**)
{
    UNITY_BEGIN();

    RUN_TEST(test_only_caption_removed);
    RUN_TEST(test_caption_after_speech_removed);
    RUN_TEST(test_punctuation_variants);
    RUN_TEST(test_subtitle_credits_removed);
    RUN_TEST(test_two_captions_in_a_row);
    RUN_TEST(test_real_speech_kept);
    RUN_TEST(test_farewell_tail_removed);
    RUN_TEST(test_farewell_real_speech_kept);
    RUN_TEST(test_clean_text_untouched);
    RUN_TEST(test_caption_at_head_removed);
    RUN_TEST(test_head_without_sentence_end_kept);
    RUN_TEST(test_captions_both_ends);
    RUN_TEST(test_stage_direction_removed);
    RUN_TEST(test_stage_direction_inside_speech_kept);
    RUN_TEST(test_returns_new_length);
    RUN_TEST(test_empty_input);
    RUN_TEST(test_cut_on_utf8_boundary);

    return UNITY_END();
}
