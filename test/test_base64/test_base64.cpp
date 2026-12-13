// Тесты base64: им декодируется образ, пришедший по Serial.
//
// Главное здесь — не «работает ли на нормальной строке», а что будет с битой:
// обрезанной, с лишним символом, с `=` не на месте. Такой файл попадёт на
// карту, и обнаружится это только при попытке запуска.

#include <unity.h>

#include <string.h>

#include "util/base64.h"

namespace {

/// Раскодировать в буфер и вернуть строкой (для коротких случаев).
bool decode_to_string(const char* in, char* out, size_t out_cap, size_t* out_len)
{
    return b64::decode(in, strlen(in), reinterpret_cast<uint8_t*>(out), out_cap, out_len);
}

}  // namespace

void test_known_vectors_decode()
{
    // RFC 4648: стандартные примеры.
    struct Case {
        const char* text;
        const char* bytes;
        size_t len;
    };
    const Case cases[] = {
        {"", "", 0},
        {"Zg==", "f", 1},
        {"Zm8=", "fo", 2},
        {"Zm9v", "foo", 3},
        {"Zm9vYg==", "foob", 4},
        {"Zm9vYmE=", "fooba", 5},
        {"Zm9vYmFy", "foobar", 6},
    };

    for (const Case& c : cases) {
        char out[16] = {};
        size_t len = 0;
        TEST_ASSERT_TRUE(decode_to_string(c.text, out, sizeof(out), &len));
        TEST_ASSERT_EQUAL_size_t(c.len, len);
        if (c.len > 0) TEST_ASSERT_EQUAL_MEMORY(c.bytes, out, c.len);
    }
}

void test_whitespace_is_ignored()
{
    // Передача длинного файла рвётся на строки — это норма, а не ошибка.
    char out[16] = {};
    size_t len = 0;
    TEST_ASSERT_TRUE(decode_to_string("Zm9v\r\nYmFy", out, sizeof(out), &len));
    TEST_ASSERT_EQUAL_size_t(6, len);
    TEST_ASSERT_EQUAL_MEMORY("foobar", out, 6);

    TEST_ASSERT_TRUE(decode_to_string(" Zm9v YmFy ", out, sizeof(out), &len));
    TEST_ASSERT_EQUAL_MEMORY("foobar", out, 6);
}

void test_bad_character_is_rejected()
{
    char out[16];
    size_t len = 0;
    // `-` и `_` — это URL-safe base64, у нас их нет.
    TEST_ASSERT_FALSE(decode_to_string("Zm9v-mFy", out, sizeof(out), &len));
    TEST_ASSERT_FALSE(decode_to_string("Zm9v_mFy", out, sizeof(out), &len));
    TEST_ASSERT_FALSE(decode_to_string("Zm9v!mFy", out, sizeof(out), &len));
}

void test_padding_in_the_middle_is_rejected()
{
    char out[16];
    size_t len = 0;
    TEST_ASSERT_FALSE(decode_to_string("Zg==Zg==", out, sizeof(out), &len));
}

void test_truncated_group_is_rejected()
{
    char out[16];
    size_t len = 0;
    // «QQ» без `==` формально декодируется, но это почти всегда обрыв.
    TEST_ASSERT_FALSE(decode_to_string("QQ", out, sizeof(out), &len));
    // Одинокий символ не кодирует ничего.
    TEST_ASSERT_FALSE(decode_to_string("Q", out, sizeof(out), &len));
}

void test_excess_padding_is_rejected()
{
    char out[16];
    size_t len = 0;
    TEST_ASSERT_FALSE(decode_to_string("Zg===", out, sizeof(out), &len));
    TEST_ASSERT_FALSE(decode_to_string("Zm9v==", out, sizeof(out), &len));
}

void test_small_buffer_is_rejected_not_truncated()
{
    // Молча обрезанный образ — это файл, который не запустится. Лучше отказ.
    char out[2];
    size_t len = 123;
    TEST_ASSERT_FALSE(b64::decode("Zm9vYmFy", 8, reinterpret_cast<uint8_t*>(out), sizeof(out), &len));
    TEST_ASSERT_EQUAL_size_t(123, len);  // при отказе out_len не меняется

    // А в достаточный — декодируется целиком. Раньше здесь стоял
    // `sizeof(out) + 4`: ёмкость заявлялась больше настоящего буфера, и
    // декодер честно писал 6 байт в массив из двух. На x86_64 это роняло
    // весь прогон SIGABRT (затирался канарейка стека), на arm64 — иногда
    // проходило молча. Буфер поэтому отдельный и ровно по размеру.
    char full[8];
    TEST_ASSERT_TRUE(b64::decode("Zm9vYmFy", 8, reinterpret_cast<uint8_t*>(full), sizeof(full), &len));
    TEST_ASSERT_EQUAL_size_t(6, len);
    TEST_ASSERT_EQUAL_STRING_LEN("foobar", full, 6);
}

void test_valid_does_not_need_a_buffer()
{
    TEST_ASSERT_TRUE(b64::valid("Zm9v", 4));
    TEST_ASSERT_FALSE(b64::valid("Zm9v!", 5));
    TEST_ASSERT_TRUE(b64::valid(nullptr, 0) == false);
}

void test_decoded_max_is_enough()
{
    for (size_t n = 0; n < 40; ++n) {
        TEST_ASSERT_TRUE(b64::decoded_max(n) >= (n / 4) * 3 + 3);
    }
}

void test_encoded_len()
{
    TEST_ASSERT_EQUAL_size_t(0, b64::encoded_len(0));
    TEST_ASSERT_EQUAL_size_t(4, b64::encoded_len(1));
    TEST_ASSERT_EQUAL_size_t(4, b64::encoded_len(3));
    TEST_ASSERT_EQUAL_size_t(8, b64::encoded_len(4));
    TEST_ASSERT_EQUAL_size_t(8, b64::encoded_len(6));
    TEST_ASSERT_EQUAL_size_t(3130864u, (b64::encoded_len(2348148)));
}

void test_null_input_is_rejected()
{
    char out[4];
    size_t len = 0;
    TEST_ASSERT_FALSE(b64::decode(nullptr, 4, reinterpret_cast<uint8_t*>(out), sizeof(out), &len));
}

// --- Кодирование (v2.0.0, запись голоса в JSON) -----------------------------

void test_encode_known_vectors()
{
    char out[32];
    size_t n = 0;

    TEST_ASSERT_TRUE(b64::encode(reinterpret_cast<const uint8_t*>(""), 0, out, sizeof(out), &n));
    TEST_ASSERT_EQUAL_size_t(0, n);

    TEST_ASSERT_TRUE(b64::encode(reinterpret_cast<const uint8_t*>("f"), 1, out, sizeof(out), &n));
    TEST_ASSERT_EQUAL_size_t(4, n);
    TEST_ASSERT_EQUAL_STRING_LEN("Zg==", out, n);

    TEST_ASSERT_TRUE(b64::encode(reinterpret_cast<const uint8_t*>("fo"), 2, out, sizeof(out), &n));
    TEST_ASSERT_EQUAL_STRING_LEN("Zm8=", out, n);

    TEST_ASSERT_TRUE(b64::encode(reinterpret_cast<const uint8_t*>("foo"), 3, out, sizeof(out), &n));
    TEST_ASSERT_EQUAL_STRING_LEN("Zm9v", out, n);

    TEST_ASSERT_TRUE(b64::encode(reinterpret_cast<const uint8_t*>("foob"), 4, out, sizeof(out), &n));
    TEST_ASSERT_EQUAL_STRING_LEN("Zm9vYg==", out, n);

    TEST_ASSERT_TRUE(b64::encode(reinterpret_cast<const uint8_t*>("fooba"), 5, out, sizeof(out), &n));
    TEST_ASSERT_EQUAL_STRING_LEN("Zm9vYmE=", out, n);

    TEST_ASSERT_TRUE(b64::encode(reinterpret_cast<const uint8_t*>("foobar"), 6, out, sizeof(out), &n));
    TEST_ASSERT_EQUAL_STRING_LEN("Zm9vYmFy", out, n);
}

void test_encode_small_buffer_is_rejected()
{
    char out[8];
    size_t n = 0;
    // Нужно 8 символов под "fooba", а буфер на 4: отказ, а не «почти всё».
    TEST_ASSERT_FALSE(b64::encode(reinterpret_cast<const uint8_t*>("fooba"), 5, out, 4, &n));
    TEST_ASSERT_EQUAL_size_t(0, n);
}

void test_encode_null_is_rejected()
{
    char out[8];
    size_t n = 0;
    TEST_ASSERT_FALSE(b64::encode(nullptr, 4, out, sizeof(out), &n));
    TEST_ASSERT_FALSE(b64::encode(reinterpret_cast<const uint8_t*>("foo"), 3, nullptr, 0, &n));
}

void test_encode_round_trip()
{
    // 300 байт «музыки»: PCM микрофона — не текст, и важно, что произвольные
    // байты переживают пару кодирование-декодирование без изменений.
    uint8_t raw[300];
    for (size_t i = 0; i < sizeof(raw); ++i)
        raw[i] = static_cast<uint8_t>((i * 37 + 11) & 0xFF);

    char encoded[512];
    size_t enc_len = 0;
    TEST_ASSERT_TRUE(b64::encode(raw, sizeof(raw), encoded, sizeof(encoded), &enc_len));
    TEST_ASSERT_EQUAL_size_t(b64::encoded_len(sizeof(raw)), enc_len);
    // Завершающего нуля нет — проверять строкой нельзя, только длиной.
    TEST_ASSERT_TRUE(b64::valid(encoded, enc_len));

    uint8_t decoded[300];
    size_t dec_len = 0;
    TEST_ASSERT_TRUE(b64::decode(encoded, enc_len, decoded, sizeof(decoded), &dec_len));
    TEST_ASSERT_EQUAL_size_t(sizeof(raw), dec_len);
    TEST_ASSERT_EQUAL_MEMORY(raw, decoded, sizeof(raw));
}

void test_encode_length_matches_formula()
{
    // Длина, которую вернула функция, обязана совпасть с encoded_len: по этой
    // формуле выделяется буфер в hw/audio_in.
    uint8_t raw[257];
    memset(raw, 0x5A, sizeof(raw));
    char encoded[400];
    for (size_t n = 0; n <= sizeof(raw); ++n) {
        size_t out_len = 0;
        TEST_ASSERT_TRUE(b64::encode(raw, n, encoded, sizeof(encoded), &out_len));
        TEST_ASSERT_EQUAL_size_t(b64::encoded_len(n), out_len);
    }
}

int main(int, char**)
{
    UNITY_BEGIN();

    RUN_TEST(test_known_vectors_decode);
    RUN_TEST(test_whitespace_is_ignored);
    RUN_TEST(test_bad_character_is_rejected);
    RUN_TEST(test_padding_in_the_middle_is_rejected);
    RUN_TEST(test_truncated_group_is_rejected);
    RUN_TEST(test_excess_padding_is_rejected);
    RUN_TEST(test_small_buffer_is_rejected_not_truncated);
    RUN_TEST(test_valid_does_not_need_a_buffer);
    RUN_TEST(test_decoded_max_is_enough);
    RUN_TEST(test_encoded_len);
    RUN_TEST(test_null_input_is_rejected);
    RUN_TEST(test_encode_known_vectors);
    RUN_TEST(test_encode_small_buffer_is_rejected);
    RUN_TEST(test_encode_null_is_rejected);
    RUN_TEST(test_encode_round_trip);
    RUN_TEST(test_encode_length_matches_formula);
    return UNITY_END();
}
