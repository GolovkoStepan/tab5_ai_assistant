#include <stdlib.h>
#include <string.h>

#include <stdio.h>

#include <unity.h>

#include "util/tts_text.h"

namespace {

/// Подготовить в заведомо большом буфере и вернуть длину.
size_t prep(const char* src, size_t max_chars, char* out, size_t out_len)
{
    return ttstext::prepare(src, 0, max_chars, out, out_len);
}

}  // namespace

void test_prepare_strips_sources_block()
{
    const char* src =
        "Замените фильтр и сбросьте ошибку.\n\nИсточники:\n1. mi.com · https://mi.com/support\n2. habr.com";
    char out[512];
    const size_t n = prep(src, 0, out, sizeof(out));
    TEST_ASSERT_GREATER_THAN(0, n);
    TEST_ASSERT_EQUAL_STRING("Замените фильтр и сбросьте ошибку.", out);
    TEST_ASSERT_NULL(strstr(out, "Источники"));
    TEST_ASSERT_NULL(strstr(out, "mi.com"));
}

void test_prepare_keeps_word_sources_in_middle()
{
    // Маркер посреди фразы — это слова модели, а не блок ссылок.
    char out[512];
    const size_t n = prep("В источниках сказано, что фильтр меняют раз в год. Это важно.", 0, out, sizeof(out));
    TEST_ASSERT_GREATER_THAN(0, n);
    TEST_ASSERT_NOT_NULL(strstr(out, "В источниках сказано"));
}

void test_prepare_strips_markdown_link()
{
    char out[512];
    prep("Смотри [mi.com](https://mi.com/support) и всё.", 0, out, sizeof(out));
    TEST_ASSERT_EQUAL_STRING("Смотри mi.com и всё.", out);
}

void test_prepare_strips_bold_and_code()
{
    char out[512];
    prep("Это **важно** и `код` в тексте.", 0, out, sizeof(out));
    TEST_ASSERT_EQUAL_STRING("Это важно и код в тексте.", out);
}

void test_prepare_strips_strikethrough_and_checkbox()
{
    char out[512];
    prep("Тут ~~зачёркнуто~~ и 10~20 градусов.", 0, out, sizeof(out));
    TEST_ASSERT_EQUAL_STRING("Тут зачёркнуто и 10~20 градусов.", out);

    prep("- [x] Сделано\n- [ ] Не сделано", 0, out, sizeof(out));
    TEST_ASSERT_EQUAL_STRING("Сделано. Не сделано", out);

    prep("![картинка](https://x.ru/a.png)", 0, out, sizeof(out));
    TEST_ASSERT_EQUAL_STRING("картинка", out);
}

void test_prepare_keeps_lone_asterisk()
{
    // Одиночная звёздочка — умножение или сноска, не разметка.
    char out[512];
    prep("2 * 3 = 6", 0, out, sizeof(out));
    TEST_ASSERT_EQUAL_STRING("2 * 3 = 6", out);
}

void test_prepare_joins_lines_into_sentences()
{
    char out[512];
    const size_t n = prep("Первый шаг\nВторой шаг\n\nТретий абзац", 0, out, sizeof(out));
    TEST_ASSERT_GREATER_THAN(0, n);
    // Строки одного абзаца склеены пробелом, абзац — точкой.
    TEST_ASSERT_EQUAL_STRING("Первый шаг Второй шаг. Третий абзац", out);
}

void test_prepare_strips_list_marker()
{
    char out[512];
    const size_t n = prep("Шаги:\n- выключить\n- подождать\n- включить", 0, out, sizeof(out));
    TEST_ASSERT_GREATER_THAN(0, n);
    TEST_ASSERT_NULL(strchr(out, '-'));
    TEST_ASSERT_NOT_NULL(strstr(out, "выключить"));
    TEST_ASSERT_NOT_NULL(strstr(out, "включить"));
}

void test_prepare_strips_heading()
{
    char out[512];
    prep("## Замена фильтра\nОткройте крышку.", 0, out, sizeof(out));
    TEST_ASSERT_NULL(strchr(out, '#'));
    TEST_ASSERT_EQUAL_STRING("Замена фильтра Откройте крышку.", out);
}

void test_prepare_truncates_at_sentence()
{
    char out[2048];
    char src[2048];
    // Три предложения по ~100 байт; предел — 150 байт, значит влезет одно.
    size_t used = 0;
    for (int i = 0; i < 3; ++i) {
        char part[128];
        const int n = snprintf(
            part, sizeof(part), "Это предложение номер %d, и в нём достаточно слов для проверки обрезки. ", i + 1);
        memcpy(src + used, part, static_cast<size_t>(n));
        used += static_cast<size_t>(n);
    }
    src[used] = '\0';

    const size_t n = prep(src, 150, out, sizeof(out));
    TEST_ASSERT_GREATER_THAN(0, n);
    TEST_ASSERT_LESS_OR_EQUAL_UINT32(150 + 32, static_cast<unsigned>(n));
    TEST_ASSERT_NOT_NULL(strstr(out, "Дальше на экране"));
    // Обрезано по концу предложения, а не посередине слова.
    TEST_ASSERT_EQUAL('.', out[n - sizeof(" Дальше на экране.")]);
}

void test_prepare_empty()
{
    char out[64];
    TEST_ASSERT_EQUAL_UINT32(0, prep("", 0, out, sizeof(out)));
    TEST_ASSERT_EQUAL_UINT32(0, prep(nullptr, 0, out, sizeof(out)));
}

void test_prepare_only_sources()
{
    char out[256];
    TEST_ASSERT_EQUAL_UINT32(0, prep("Источники:\n1. mi.com", 0, out, sizeof(out)));
}

void test_has_sources()
{
    TEST_ASSERT_TRUE(ttstext::has_sources("Ответ.\n\nИсточники:\n1. a.com", 0));
    TEST_ASSERT_FALSE(ttstext::has_sources("Ответ без ссылок.", 0));
    TEST_ASSERT_FALSE(ttstext::has_sources(nullptr, 0));
}

void test_buffer_bytes()
{
    TEST_ASSERT_GREATER_OR_EQUAL_UINT32(100, static_cast<unsigned>(ttstext::buffer_bytes(100)));
    TEST_ASSERT_TRUE(ttstext::buffer_bytes(0) > 0);
}

void test_prepare_utf8_not_broken()
{
    // Режем по пределу, кириллица двухбайтовая: обрубок символа недопустим.
    char out[512];
    char src[512];
    for (size_t i = 0; i + 2 < sizeof(src); i += 2) {
        src[i] = static_cast<char>(0xD0);
        src[i + 1] = static_cast<char>(0x96);  // Ж
    }
    src[200] = '\0';

    const size_t n = prep(src, 50, out, sizeof(out));
    TEST_ASSERT_GREATER_THAN(0, n);
    // Последний байт перед нулём не может быть началом двухбайтового символа
    // без второго байта.
    for (size_t i = 0; i < n; ++i) {
        const unsigned char c = static_cast<unsigned char>(out[i]);
        if ((c & 0xC0) == 0xC0) {
            TEST_ASSERT_TRUE(i + 1 < n);
        }
    }
}

int main(int, char**)
{
    UNITY_BEGIN();

    RUN_TEST(test_prepare_strips_sources_block);
    RUN_TEST(test_prepare_keeps_word_sources_in_middle);
    RUN_TEST(test_prepare_strips_markdown_link);
    RUN_TEST(test_prepare_strips_bold_and_code);
    RUN_TEST(test_prepare_strips_strikethrough_and_checkbox);
    RUN_TEST(test_prepare_keeps_lone_asterisk);
    RUN_TEST(test_prepare_joins_lines_into_sentences);
    RUN_TEST(test_prepare_strips_list_marker);
    RUN_TEST(test_prepare_strips_heading);
    RUN_TEST(test_prepare_truncates_at_sentence);
    RUN_TEST(test_prepare_empty);
    RUN_TEST(test_prepare_only_sources);
    RUN_TEST(test_has_sources);
    RUN_TEST(test_buffer_bytes);
    RUN_TEST(test_prepare_utf8_not_broken);

    return UNITY_END();
}