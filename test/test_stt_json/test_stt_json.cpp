// Тесты распознавания речи: тело запроса и разбор ответа.
//
// Живой ответ RouterAI (12.12.2026):
//   {"text":"...","usage":{"seconds":4.2,"cost":0.0015}}
// Главное, что проверяется: тело с большим base64 собирается целиком (не
// обрезается), а `cost`/`seconds` читаются — без них «сколько стоило» в
// статусе было бы выдумкой.

#include <stdlib.h>
#include <string.h>
#include <unity.h>

#include "util/stt_json.h"

void setUp(void) {}
void tearDown(void) {}

void test_request_shape()
{
    char out[512];
    const size_t n = stt::build_request("whisper-1", "ru", "AAAA", 4, out, sizeof(out));
    TEST_ASSERT_TRUE(n > 0);
    out[n] = '\0';
    TEST_ASSERT_EQUAL_STRING(
        "{\"model\":\"whisper-1\",\"input_audio\":{\"data\":\"AAAA\",\"format\":\"wav\"},\"language\":\"ru\"}", out);
}

void test_request_without_language()
{
    char out[512];
    const size_t n = stt::build_request("whisper-1", nullptr, "AAAA", 4, out, sizeof(out));
    TEST_ASSERT_TRUE(n > 0);
    out[n] = '\0';
    TEST_ASSERT_NULL(strstr(out, "language"));
    TEST_ASSERT_NULL(strstr(out, "null"));
}

void test_request_bytes_is_enough()
{
    // Формула должна покрывать реальную сборку с запасом, а не «примерно».
    const char* model = "openai/whisper-large-v3-turbo";
    const size_t b64 = 427000;
    const size_t need = stt::request_bytes(model, "ru", b64);
    TEST_ASSERT_TRUE(need > b64);

    char* out = static_cast<char*>(malloc(need));
    TEST_ASSERT_NOT_NULL(out);
    char* b = static_cast<char*>(malloc(b64 + 1));
    TEST_ASSERT_NOT_NULL(b);
    for (size_t i = 0; i < b64; ++i)
        b[i] = 'A';
    b[b64] = '\0';

    const size_t n = stt::build_request(model, "ru", b, b64, out, need);
    // Точное число: оболочка + всё до символа. crop недопустим.
    TEST_ASSERT_TRUE(n > b64);
    TEST_ASSERT_TRUE(n < need);

    free(b);
    free(out);
}

void test_request_rejects_bad_arguments()
{
    char out[64];
    TEST_ASSERT_EQUAL_size_t(0, stt::build_request(nullptr, "ru", "AA", 2, out, sizeof(out)));
    TEST_ASSERT_EQUAL_size_t(0, stt::build_request("m", "ru", nullptr, 0, out, sizeof(out)));
    TEST_ASSERT_EQUAL_size_t(0, stt::build_request("m", "ru", "", 0, out, sizeof(out)));

    char tiny[8];
    TEST_ASSERT_EQUAL_size_t(0, stt::build_request("model", "ru", "AAAA", 4, tiny, sizeof(tiny)));
}

void test_parse_live_response()
{
    const char* json = "{\"text\":\"включи свет\",\"usage\":{\"seconds\":4.2,\"cost\":0.0015,\"type\":\"duration\"}}";
    char text[128];
    stt::Result r;
    char err[128];
    TEST_ASSERT_TRUE(stt::parse_response(json, strlen(json), text, sizeof(text), r, err, sizeof(err)));
    TEST_ASSERT_EQUAL_STRING("включи свет", text);
    TEST_ASSERT_EQUAL_size_t(strlen("включи свет"), r.text_len);
    TEST_ASSERT_EQUAL_STRING("", err);
    TEST_ASSERT_FLOAT_WITHIN(0.0001f, 4.2f, r.seconds);
    TEST_ASSERT_FLOAT_WITHIN(0.00001f, 0.0015f, r.cost);
}

void test_parse_empty_text_is_success()
{
    // Тишина: сервер вернул пустую строку. Это не ошибка сети и не повод
    // рисовать красный светодиод.
    const char* json = "{\"text\":\"\"}";
    char text[16];
    stt::Result r;
    char err[128];
    TEST_ASSERT_TRUE(stt::parse_response(json, strlen(json), text, sizeof(text), r, err, sizeof(err)));
    TEST_ASSERT_EQUAL_STRING("", text);
    TEST_ASSERT_EQUAL_size_t(0, r.text_len);
}

void test_parse_error_payload()
{
    const char* json = "{\"error\":{\"message\":\"неверная модель\"}}";
    char text[64];
    stt::Result r;
    char err[128];
    TEST_ASSERT_FALSE(stt::parse_response(json, strlen(json), text, sizeof(text), r, err, sizeof(err)));
    TEST_ASSERT_EQUAL_STRING("неверная модель", err);
}

void test_parse_missing_text_field()
{
    const char* json = "{\"result\":\"ok\"}";
    char text[64];
    stt::Result r;
    char err[128];
    TEST_ASSERT_FALSE(stt::parse_response(json, strlen(json), text, sizeof(text), r, err, sizeof(err)));
    TEST_ASSERT_TRUE(strstr(err, "text") != nullptr);
}

void test_parse_broken_json()
{
    char text[64];
    stt::Result r;
    char err[128];
    TEST_ASSERT_FALSE(stt::parse_response("{\"text\":", 8, text, sizeof(text), r, err, sizeof(err)));
    TEST_ASSERT_TRUE(err[0] != '\0');
    TEST_ASSERT_FALSE(stt::parse_response(nullptr, 0, text, sizeof(text), r, err, sizeof(err)));
}

void test_long_text_is_cut_on_utf8_boundary()
{
    // Буфер на 5 байт, а кириллица — по два байта на букву: обрезать надо по
    // границе, а не посреди символа.
    const char* json = "{\"text\":\"привет\"}";
    char text[5];
    stt::Result r;
    char err[128];
    TEST_ASSERT_TRUE(stt::parse_response(json, strlen(json), text, sizeof(text), r, err, sizeof(err)));
    TEST_ASSERT_EQUAL_size_t(4, r.text_len);
    TEST_ASSERT_EQUAL_STRING("пр", text);
    TEST_ASSERT_EQUAL_UINT8(0, static_cast<uint8_t>(text[2 + 2]));  // ноль на месте
}

/// Модель часто начинает ответ с пробела и заканчивает переводом строки: в
/// поле ввода это видно (« включи свет»). Пробелы по краям срезаются.
void test_trim_surrounding_spaces()
{
    const char* json = "{\"text\":\"  включи свет \\n\"}";
    char text[64];
    stt::Result r;
    char err[128];
    TEST_ASSERT_TRUE(stt::parse_response(json, strlen(json), text, sizeof(text), r, err, sizeof(err)));
    TEST_ASSERT_EQUAL_STRING("включи свет", text);
    TEST_ASSERT_EQUAL_size_t(21, r.text_len);  // «включи свет» — 21 байт
}

/// Текст из одних пробелов становится пустым — это «ничего не расслышал».
void test_spaces_only_becomes_empty()
{
    const char* json = "{\"text\":\"   \"}";
    char text[8];
    stt::Result r;
    char err[128];
    TEST_ASSERT_TRUE(stt::parse_response(json, strlen(json), text, sizeof(text), r, err, sizeof(err)));
    TEST_ASSERT_EQUAL_size_t(0, r.text_len);
}

int main(int, char**)
{
    UNITY_BEGIN();

    RUN_TEST(test_request_shape);
    RUN_TEST(test_request_without_language);
    RUN_TEST(test_request_bytes_is_enough);
    RUN_TEST(test_request_rejects_bad_arguments);
    RUN_TEST(test_parse_live_response);
    RUN_TEST(test_parse_empty_text_is_success);
    RUN_TEST(test_parse_error_payload);
    RUN_TEST(test_parse_missing_text_field);
    RUN_TEST(test_parse_broken_json);
    RUN_TEST(test_long_text_is_cut_on_utf8_boundary);
    RUN_TEST(test_trim_surrounding_spaces);
    RUN_TEST(test_spaces_only_becomes_empty);

    return UNITY_END();
}
