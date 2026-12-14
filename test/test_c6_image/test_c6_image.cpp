// Тесты проверки заголовка образа C6: то, что решает «писать в сопроцессор
// или нет».
//
// Собираем образ в памяти по тем же смещениям, что у настоящего `.bin`, и
// проверяем каждый отказ по отдельности. Настоящий образ C6 — 1,2 МБ, в тест
// его не положить, а первые 24 байта — те же: они сверены с файлом
// `esp32c6-v2.13.1.bin`:
//
//   e9 05 02 20 | e0 03 80 40 | ee 00 00 00 | 0d 00 00 00 | 00 63 00 00
//    └ magic    └ ...          └ ...          └ chip id    └ ...
//                                              = 0x000D (C6)
//   байт 23 = 0x01 — «в конце дописан SHA-256».

#include <unity.h>

#include <stdio.h>
#include <string.h>

#include "util/c6_image.h"

namespace {

/// Собрать минимальный «образ C6»: магия, chip_id, признак хеша.
void make_image(uint8_t* buf, size_t len, uint16_t chip_id = c6::kChipIdEsp32C6, bool hash_appended = true)
{
    memset(buf, 0, len);
    buf[0] = 0xE9;  // магия образа
    buf[1] = 5;     // число сегментов (не проверяется, но как в жизни)

    buf[0x0C] = static_cast<uint8_t>(chip_id & 0xFF);
    buf[0x0D] = static_cast<uint8_t>((chip_id >> 8) & 0xFF);
    buf[23] = hash_appended ? 0x01 : 0x00;
}

/// Заголовок настоящего образа 2.13.1, байт в байт: проверка на нём ловит
/// ошибку в смещениях, которую выдуманный образ не поймает.
const uint8_t kRealHeader[c6::kHeaderBytes] = {
    0xE9,
    0x05,
    0x02,
    0x20,
    0xE0,
    0x03,
    0x80,
    0x40,
    0xEE,
    0x00,
    0x00,
    0x00,
    0x0D,
    0x00,
    0x00,
    0x00,
    0x00,
    0x63,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x01,
};

}  // namespace

/// Настоящий заголовок C6 принимается: смещения сверены с файлом.
void test_c6_accepts_real_header()
{
    c6::Info info;
    c6::inspect(kRealHeader, sizeof(kRealHeader), info);
    TEST_ASSERT_TRUE(info.accepted);
    TEST_ASSERT_EQUAL_UINT16(c6::kChipIdEsp32C6, info.chip_id);
    TEST_ASSERT_TRUE(info.hash_appended);
    TEST_ASSERT_EQUAL_STRING("", info.reason);
}

/// Собранный в тесте образ с теми же полями — тоже принимается.
void test_c6_accepts_constructed_image()
{
    uint8_t buf[c6::kHeaderBytes];
    make_image(buf, sizeof(buf));

    c6::Info info;
    c6::inspect(buf, sizeof(buf), info);
    TEST_ASSERT_TRUE(info.accepted);
}

/// Чужой чип отвергается с названным номером: это ловит образ от P4, который
/// записался бы в C6 и оставил плату без Wi-Fi.
void test_c6_rejects_other_chip()
{
    const uint16_t kChipIds[] = {0x0012, 0x0009, 0x0005, 0x0000};
    for (uint16_t chip : kChipIds) {
        uint8_t buf[c6::kHeaderBytes];
        make_image(buf, sizeof(buf), chip);

        c6::Info info;
        c6::inspect(buf, sizeof(buf), info);
        TEST_ASSERT_FALSE(info.accepted);
        TEST_ASSERT_EQUAL_UINT16(chip, info.chip_id);
        TEST_ASSERT_NOT_NULL(strstr(info.reason, "не для C6"));
    }
}

/// Без магии ESP — не образ вовсе (zip, HTML вместо файла).
void test_c6_rejects_bad_magic()
{
    uint8_t buf[c6::kHeaderBytes];
    make_image(buf, sizeof(buf));

    const uint8_t kBad[] = {0x00, 0x50, 0xFF, 0x1F};
    for (uint8_t b : kBad) {
        buf[0] = b;
        c6::Info info;
        c6::inspect(buf, sizeof(buf), info);
        TEST_ASSERT_FALSE(info.accepted);
        TEST_ASSERT_NOT_NULL(strstr(info.reason, "магии"));
    }
}

/// Без дописанного хеша запись не начинается: сверить образ нечем, а C6 после
/// `begin()` уже стёрт.
void test_c6_rejects_missing_hash()
{
    uint8_t buf[c6::kHeaderBytes];
    make_image(buf, sizeof(buf), c6::kChipIdEsp32C6, false);

    c6::Info info;
    c6::inspect(buf, sizeof(buf), info);
    TEST_ASSERT_FALSE(info.accepted);
    TEST_ASSERT_FALSE(info.hash_appended);
    TEST_ASSERT_NOT_NULL(strstr(info.reason, "SHA-256"));
}

/// Признак хеша — бит 0 байта 23, а не «байт не ноль». Иначе байт с другим
/// установленным битом дал бы ложное «хеш есть».
void test_c6_hash_bit_is_low_bit()
{
    uint8_t buf[c6::kHeaderBytes];
    make_image(buf, sizeof(buf), c6::kChipIdEsp32C6, false);
    // Соседние биты того же байта в `esp_image_header_t` заняты другими полями.
    buf[23] = 0xFE;

    c6::Info info;
    c6::inspect(buf, sizeof(buf), info);
    TEST_ASSERT_FALSE(info.accepted);
    TEST_ASSERT_FALSE(info.hash_appended);
}

/// Короткий файл отвергается, а не читается за границей буфера.
void test_c6_rejects_short_header()
{
    uint8_t buf[c6::kHeaderBytes];
    make_image(buf, sizeof(buf));

    for (size_t len = 0; len < c6::kHeaderBytes; ++len) {
        c6::Info info;
        c6::inspect(buf, len, info);
        TEST_ASSERT_FALSE(info.accepted);
        TEST_ASSERT_NOT_NULL(strstr(info.reason, "короче"));
    }
}

/// Нулевой указатель — отказ, а не падение: функцию зовут из ветки, где файл
/// мог не прочитаться.
void test_c6_rejects_null()
{
    c6::Info info;
    c6::inspect(nullptr, c6::kHeaderBytes, info);
    TEST_ASSERT_FALSE(info.accepted);
}

/// Повторный вызов на том же объекте не оставляет следов прошлого результата.
void test_c6_resets_info()
{
    c6::Info info;
    info.accepted = true;
    info.chip_id = 0x1234;
    snprintf(info.reason, sizeof(info.reason), "старое");

    uint8_t buf[c6::kHeaderBytes];
    make_image(buf, sizeof(buf), 0x0012);
    c6::inspect(buf, sizeof(buf), info);

    TEST_ASSERT_FALSE(info.accepted);
    TEST_ASSERT_EQUAL_UINT16(0x0012, info.chip_id);
    TEST_ASSERT_NOT_NULL(strstr(info.reason, "не для C6"));
}

int main(int, char**)
{
    UNITY_BEGIN();
    RUN_TEST(test_c6_accepts_real_header);
    RUN_TEST(test_c6_accepts_constructed_image);
    RUN_TEST(test_c6_rejects_other_chip);
    RUN_TEST(test_c6_rejects_bad_magic);
    RUN_TEST(test_c6_rejects_missing_hash);
    RUN_TEST(test_c6_hash_bit_is_low_bit);
    RUN_TEST(test_c6_rejects_short_header);
    RUN_TEST(test_c6_rejects_null);
    RUN_TEST(test_c6_resets_info);
    return UNITY_END();
}
