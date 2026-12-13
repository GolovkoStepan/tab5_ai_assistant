// Тесты синтеза речи: тело запроса.
//
// Главное — экранирование текста. Ответ модели содержит кавычки, переводы
// строк и обратные слэши, а тело — JSON. Ошибка здесь не видна на хосте, но на
// плате выглядит как «синтез не работает»: сервер отвечает 400 на битое тело.
//
// И второе: буфер не должен обрезаться молча. Обрезанное тело — это 400, а не
// «почти всё».

#include <stdlib.h>
#include <string.h>
#include <unity.h>

#include "util/tts_request.h"

void setUp(void) {}
void tearDown(void) {}

void test_request_shape()
{
    char out[512];
    const size_t n = tts::build_request("qwen/tts", "voice-ru", "привет", tts::Format::Pcm, out, sizeof(out));
    TEST_ASSERT_TRUE(n > 0);
    out[n] = '\0';
    TEST_ASSERT_EQUAL_STRING(
        "{\"model\":\"qwen/tts\",\"input\":\"привет\",\"voice\":\"voice-ru\",\"response_format\":\"pcm\"}", out);
}

void test_wav_format_name()
{
    TEST_ASSERT_EQUAL_STRING("pcm", tts::format_name(tts::Format::Pcm));
    TEST_ASSERT_EQUAL_STRING("wav", tts::format_name(tts::Format::Wav));
}

void test_quotes_and_newlines_are_escaped()
{
    char out[512];
    const char* text = "он сказал \"да\"\nи ушёл\\";
    const size_t n = tts::build_request("m", "v", text, tts::Format::Pcm, out, sizeof(out));
    TEST_ASSERT_TRUE(n > 0);
    out[n] = '\0';

    // В теле не должно остаться неэкранированной кавычки внутри строки:
    // проверяем точную последовательность байт.
    TEST_ASSERT_TRUE(strstr(out, "\\\"да\\\"") != nullptr);
    TEST_ASSERT_TRUE(strstr(out, "\\n") != nullptr);
    TEST_ASSERT_TRUE(strstr(out, "\\\\") != nullptr);
}

void test_control_characters_use_u_escape()
{
    char out[512];
    const char text[] = {'a', '\x01', 'b', '\0'};
    const size_t n = tts::build_request("m", "v", text, tts::Format::Pcm, out, sizeof(out));
    TEST_ASSERT_TRUE(n > 0);
    out[n] = '\0';
    TEST_ASSERT_TRUE(strstr(out, "\\u0001") != nullptr);
}

void test_rejects_bad_arguments()
{
    char out[256];
    TEST_ASSERT_EQUAL_size_t(0, tts::build_request(nullptr, "v", "t", tts::Format::Pcm, out, sizeof(out)));
    TEST_ASSERT_EQUAL_size_t(0, tts::build_request("m", nullptr, "t", tts::Format::Pcm, out, sizeof(out)));
    TEST_ASSERT_EQUAL_size_t(0, tts::build_request("m", "v", nullptr, tts::Format::Pcm, out, sizeof(out)));
    TEST_ASSERT_EQUAL_size_t(0, tts::build_request("m", "v", "", tts::Format::Pcm, out, sizeof(out)));
    TEST_ASSERT_EQUAL_size_t(0, tts::build_request("m", "v", "t", tts::Format::Pcm, nullptr, 0));
}

void test_small_buffer_is_refused_not_truncated()
{
    // Текст длиной чуть меньше буфера: оболочка не влезет, и сборка обязана
    // отказать, а не вернуть огрызок JSON.
    char out[64];
    const char* text = "длинный ответ модели, который заведомо не влезает";
    TEST_ASSERT_EQUAL_size_t(0, tts::build_request("model", "voice", text, tts::Format::Pcm, out, sizeof(out)));
}

void test_request_bytes_is_enough()
{
    const char* text = "короткая фраза";
    const size_t need = tts::request_bytes(strlen(text));

    char* out = static_cast<char*>(malloc(need));
    TEST_ASSERT_NOT_NULL(out);
    const size_t n = tts::build_request("m", "v", text, tts::Format::Pcm, out, need);
    TEST_ASSERT_TRUE(n > 0);
    TEST_ASSERT_TRUE(n < need);
    free(out);
}

void test_long_text_with_escaping_fits_formula()
{
    // 2000 символов, каждый — кавычка (двойное экранирование). Формула с
    // запасом ×6 обязана покрыть это, иначе на длинном ответе модели синтез
    // падал бы на ровном месте.
    const size_t len = 2000;
    char* text = static_cast<char*>(malloc(len + 1));
    TEST_ASSERT_NOT_NULL(text);
    for (size_t i = 0; i < len; ++i)
        text[i] = '"';
    text[len] = '\0';

    const size_t need = tts::request_bytes(len);
    char* out = static_cast<char*>(malloc(need));
    TEST_ASSERT_NOT_NULL(out);

    const size_t n = tts::build_request("m", "v", text, tts::Format::Pcm, out, need);
    TEST_ASSERT_TRUE(n > len);
    TEST_ASSERT_TRUE(n < need);

    free(out);
    free(text);
}

int main(int, char**)
{
    UNITY_BEGIN();

    RUN_TEST(test_request_shape);
    RUN_TEST(test_wav_format_name);
    RUN_TEST(test_quotes_and_newlines_are_escaped);
    RUN_TEST(test_control_characters_use_u_escape);
    RUN_TEST(test_rejects_bad_arguments);
    RUN_TEST(test_small_buffer_is_refused_not_truncated);
    RUN_TEST(test_request_bytes_is_enough);
    RUN_TEST(test_long_text_with_escaping_fits_formula);

    return UNITY_END();
}
