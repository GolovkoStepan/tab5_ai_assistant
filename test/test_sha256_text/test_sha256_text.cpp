// Тесты разбора SHA-256 из текста.
//
// Цена ошибки здесь — запись во флеш без проверки целостности или отказ на
// правильном хеше. Поэтому проверяется не «разбирается ли нормальная строка»
// (это очевидно), а края: 63 и 65 символов, верхний регистр, хвост имени файла,
// мусор посреди хеша.

#include <unity.h>

#include <stdio.h>
#include <string.h>

#include "util/sha256_text.h"

namespace {

const char* kGood = "6c1b9bc78f9bce6fc206cca66e9feee783f9756636a008a0149bcfceb1ceffbf";

bool parse(const char* text, char* out)
{
    return sha256text::normalize(text, strlen(text), out);
}

}  // namespace

void test_plain_hash_accepted()
{
    char out[65] = {};
    TEST_ASSERT_TRUE(parse(kGood, out));
    TEST_ASSERT_EQUAL_STRING(kGood, out);
}

void test_sha256sum_line_accepted()
{
    // Так выглядит файл, который делает `sha256sum firmware.bin > …sha256`:
    // хеш, два пробела, имя файла.
    char out[65] = {};
    char line[200];
    snprintf(line, sizeof(line), "%s  firmware.bin\n", kGood);
    TEST_ASSERT_TRUE(parse(line, out));
    TEST_ASSERT_EQUAL_STRING(kGood, out);
}

void test_sha256sum_binary_marker_accepted()
{
    // `sha256sum -b` ставит звёздочку перед именем: `хеш *файл`.
    char out[65] = {};
    char line[200];
    snprintf(line, sizeof(line), "%s *firmware.bin", kGood);
    TEST_ASSERT_TRUE(parse(line, out));
    TEST_ASSERT_EQUAL_STRING(kGood, out);
}

void test_uppercase_lowered()
{
    // Верхний регистр — тот же хеш, и отказ на нём был бы необъяснимым.
    char out[65] = {};
    char upper[65];
    memcpy(upper, kGood, sizeof(upper));
    for (size_t i = 0; i < sha256text::kHexLen; ++i) {
        if (upper[i] >= 'a' && upper[i] <= 'f') upper[i] = static_cast<char>(upper[i] - 'a' + 'A');
    }
    TEST_ASSERT_TRUE(parse(upper, out));
    TEST_ASSERT_EQUAL_STRING(kGood, out);
}

void test_leading_and_trailing_space_ignored()
{
    char out[65] = {};
    char line[120];
    snprintf(line, sizeof(line), "\r\n  %s  \r\n", kGood);
    TEST_ASSERT_TRUE(parse(line, out));
    TEST_ASSERT_EQUAL_STRING(kGood, out);
}

void test_short_hash_rejected()
{
    char out[65] = {};
    char cut[64];
    memcpy(cut, kGood, 63);
    cut[63] = '\0';
    TEST_ASSERT_FALSE(parse(cut, out));
}

void test_long_hash_rejected()
{
    // 65 hex-символов — это уже не наш хеш, и «обрезать до 64» значило бы
    // принять чужое значение за своё.
    char out[65] = {};
    char extra[70];
    snprintf(extra, sizeof(extra), "%s0", kGood);
    TEST_ASSERT_FALSE(parse(extra, out));
}

void test_non_hex_inside_rejected()
{
    char out[65] = {};
    char broken[65];
    memcpy(broken, kGood, sizeof(broken));
    broken[10] = 'z';
    TEST_ASSERT_FALSE(parse(broken, out));
}

void test_empty_rejected()
{
    char out[65] = {'X', '\0'};
    TEST_ASSERT_FALSE(parse("", out));
    TEST_ASSERT_FALSE(parse("   \r\n", out));
    // Отказ не должен ничего записывать: вызывающий читает `out` только при
    // успехе, но оставленный мусор рано или поздно кто-нибудь прочитает.
    TEST_ASSERT_EQUAL_CHAR('X', out[0]);
}

void test_separator_required_after_hash()
{
    // «64 hex и сразу буква» — это испорченная строка, а не наш хеш с хвостом.
    char out[65] = {};
    char line[120];
    snprintf(line, sizeof(line), "%sG", kGood);
    TEST_ASSERT_FALSE(parse(line, out));
}

void test_exact_buffer_boundary()
{
    // Длина передана ровно как у хеша, без завершающего нуля в промежутке:
    // так приходит поле команды, вырезанное из строки.
    char out[65] = {};
    TEST_ASSERT_TRUE(sha256text::normalize(kGood, sha256text::kHexLen, out));
    TEST_ASSERT_EQUAL_STRING(kGood, out);
}

int main(int, char**)
{
    UNITY_BEGIN();
    RUN_TEST(test_plain_hash_accepted);
    RUN_TEST(test_sha256sum_line_accepted);
    RUN_TEST(test_sha256sum_binary_marker_accepted);
    RUN_TEST(test_uppercase_lowered);
    RUN_TEST(test_leading_and_trailing_space_ignored);
    RUN_TEST(test_short_hash_rejected);
    RUN_TEST(test_long_hash_rejected);
    RUN_TEST(test_non_hex_inside_rejected);
    RUN_TEST(test_empty_rejected);
    RUN_TEST(test_separator_required_after_hash);
    RUN_TEST(test_exact_buffer_boundary);
    return UNITY_END();
}
