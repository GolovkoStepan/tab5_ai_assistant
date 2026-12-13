// Тесты util/wav: заголовок для распознавания и разбор ответа синтеза.
//
// Главное здесь — не «собирается ли правильный WAV», а две вещи, проверенные
// на живом RouterAI 12.12.2026:
//
//  1. в ответе синтеза длины RIFF и data равны `0x7FFFFFFF`, и если им
//     доверять, на плате после каждой фразы было бы полтора часа тишины;
//  2. настоящий ответ содержит чанки не по фиксированным смещениям, поэтому
//     `data` надо искать перебором, а не брать за 44-м байтом.

#include <string.h>
#include <unity.h>

#include "util/wav.h"

namespace {

/// Собрать WAV через заголовок модуля и дописать звук.
size_t make_wav(uint8_t* buf, size_t cap, uint32_t rate, uint8_t ch, uint8_t bits, size_t pcm)
{
    if (cap < wav::kHeaderBytes + pcm) return 0;
    if (!wav::build_header(rate, ch, bits, pcm, buf)) return 0;
    for (size_t i = 0; i < pcm; ++i)
        buf[wav::kHeaderBytes + i] = static_cast<uint8_t>(i * 7 + 1);
    return wav::kHeaderBytes + pcm;
}

void put_u32(uint8_t* p, uint32_t v)
{
    p[0] = static_cast<uint8_t>(v);
    p[1] = static_cast<uint8_t>(v >> 8);
    p[2] = static_cast<uint8_t>(v >> 16);
    p[3] = static_cast<uint8_t>(v >> 24);
}

}  // namespace

void test_header_is_canonical()
{
    uint8_t buf[wav::kHeaderBytes];
    TEST_ASSERT_TRUE(wav::build_header(16000, 1, 16, 32000, buf));

    TEST_ASSERT_EQUAL_MEMORY("RIFF", buf, 4);
    TEST_ASSERT_EQUAL_UINT32(
        36 + 32000, static_cast<uint32_t>(buf[4]) | (buf[5] << 8) | (buf[6] << 16) | (buf[7] << 24));
    TEST_ASSERT_EQUAL_MEMORY("WAVE", buf + 8, 4);
    TEST_ASSERT_EQUAL_MEMORY("fmt ", buf + 12, 4);
    TEST_ASSERT_EQUAL_UINT32(16, static_cast<uint32_t>(buf[16]) | (buf[17] << 8) | (buf[18] << 16) | (buf[19] << 24));

    // PCM, моно, 16000 Гц, 32000 байт/с, выравнивание 2, 16 бит.
    TEST_ASSERT_EQUAL_UINT16(1, buf[20]);
    TEST_ASSERT_EQUAL_UINT16(1, buf[22]);
    TEST_ASSERT_EQUAL_UINT32(
        16000, static_cast<uint32_t>(buf[24]) | (buf[25] << 8) | (buf[26] << 16) | (buf[27] << 24));
    TEST_ASSERT_EQUAL_UINT32(
        32000, static_cast<uint32_t>(buf[28]) | (buf[29] << 8) | (buf[30] << 16) | (buf[31] << 24));
    TEST_ASSERT_EQUAL_UINT16(2, buf[32]);
    TEST_ASSERT_EQUAL_UINT16(16, buf[34]);
    TEST_ASSERT_EQUAL_MEMORY("data", buf + 36, 4);
    TEST_ASSERT_EQUAL_UINT32(
        32000, static_cast<uint32_t>(buf[40]) | (buf[41] << 8) | (buf[42] << 16) | (buf[43] << 24));
}

void test_stereo_byte_rate()
{
    uint8_t buf[wav::kHeaderBytes];
    // 24 кГц, стерео, 16 бит → 96000 байт/с, выравнивание 4.
    TEST_ASSERT_TRUE(wav::build_header(24000, 2, 16, 48000, buf));
    TEST_ASSERT_EQUAL_UINT32(
        96000, static_cast<uint32_t>(buf[28]) | (buf[29] << 8) | (buf[30] << 16) | (buf[31] << 24));
    TEST_ASSERT_EQUAL_UINT16(4, buf[32]);
}

void test_header_rejects_impossible_arguments()
{
    uint8_t buf[wav::kHeaderBytes];
    TEST_ASSERT_FALSE(wav::build_header(0, 1, 16, 100, buf));      // нулевая частота
    TEST_ASSERT_FALSE(wav::build_header(16000, 0, 16, 100, buf));  // ноль каналов
    TEST_ASSERT_FALSE(wav::build_header(16000, 3, 16, 100, buf));  // каналов не 1/2
    TEST_ASSERT_FALSE(wav::build_header(16000, 1, 12, 100, buf));  // не кратно байту
    TEST_ASSERT_FALSE(wav::build_header(16000, 1, 16, 100, nullptr));
    // Поток больше 4 ГиБ в 32-битное поле не влезает.
    TEST_ASSERT_FALSE(wav::build_header(16000, 1, 16, 0xFFFFFFF0u, buf));
}

void test_round_trip()
{
    uint8_t buf[64 + 100];
    const size_t n = make_wav(buf, sizeof(buf), 16000, 1, 16, 100);
    TEST_ASSERT_EQUAL_size_t(144, n);

    wav::Info info;
    TEST_ASSERT_TRUE(wav::parse(buf, n, info));
    TEST_ASSERT_EQUAL_UINT8(1, info.channels);
    TEST_ASSERT_EQUAL_UINT32(16000, info.sample_rate);
    TEST_ASSERT_EQUAL_UINT8(16, info.bits);
    TEST_ASSERT_EQUAL_size_t(wav::kHeaderBytes, info.data_offset);
    TEST_ASSERT_EQUAL_size_t(100, info.data_len);
}

void test_routerai_huge_lengths_do_not_extend_data()
{
    // Ровно тот случай, что пришёл от RouterAI: длины `0x7FFFFFFF`.
    uint8_t buf[64 + 200];
    const size_t pcm = 200;
    TEST_ASSERT_TRUE(wav::build_header(24000, 1, 16, pcm, buf));
    put_u32(buf + 4, 0x7FFFFFFFu);
    put_u32(buf + 40, 0x7FFFFFFFu);
    for (size_t i = 0; i < pcm; ++i)
        buf[wav::kHeaderBytes + i] = 0;

    wav::Info info;
    TEST_ASSERT_TRUE(wav::parse(buf, wav::kHeaderBytes + pcm, info));
    // Ключевое утверждение: звука ровно столько, сколько пришло.
    TEST_ASSERT_EQUAL_size_t(pcm, info.data_len);
    TEST_ASSERT_EQUAL_UINT32(24000, info.sample_rate);
}

void test_extra_chunk_before_data()
{
    // `LIST` между fmt и data — законный WAV. Смещение data 44 здесь неверно.
    uint8_t buf[128];
    TEST_ASSERT_TRUE(wav::build_header(16000, 1, 16, 16, buf));
    // Вставляем LIST (8 байт заголовка + 4 данных) после fmt, то есть по 36.
    memmove(buf + 36 + 12, buf + 36, wav::kHeaderBytes - 36);
    memcpy(buf + 36, "LIST", 4);
    put_u32(buf + 40, 4);
    memcpy(buf + 44, "INFO", 4);
    const size_t total = wav::kHeaderBytes + 12 + 16;

    wav::Info info;
    TEST_ASSERT_TRUE(wav::parse(buf, total, info));
    TEST_ASSERT_EQUAL_size_t(56, info.data_offset);
    TEST_ASSERT_EQUAL_size_t(16, info.data_len);
}

void test_data_shorter_than_header_claims()
{
    // Data-чанк обещает 1000, а пришло 40: доверять заголовку нельзя.
    uint8_t buf[64];
    TEST_ASSERT_TRUE(wav::build_header(16000, 1, 16, 40, buf));
    put_u32(buf + 40, 1000);
    wav::Info info;
    TEST_ASSERT_TRUE(wav::parse(buf, wav::kHeaderBytes + 40, info));
    TEST_ASSERT_EQUAL_size_t(40, info.data_len);
}

void test_not_a_wav_is_rejected()
{
    wav::Info info;
    const uint8_t junk[] = {'P', 'C', 'M', '!', 0, 0, 0, 0, 0, 0, 0, 0};
    TEST_ASSERT_FALSE(wav::parse(junk, sizeof(junk), info));

    uint8_t buf[64];
    TEST_ASSERT_TRUE(wav::build_header(16000, 1, 16, 0, buf));
    // Обрезанный до WAVE: дальше ни fmt, ни data.
    TEST_ASSERT_FALSE(wav::parse(buf, 12, info));
    TEST_ASSERT_FALSE(wav::parse(nullptr, 0, info));
}

void test_non_pcm_format_is_rejected()
{
    uint8_t buf[64];
    TEST_ASSERT_TRUE(wav::build_header(16000, 1, 16, 0, buf));
    // Формат 2 = ADPCM: играть его нечем, «почти WAV» в динамике — это шум.
    buf[20] = 2;
    wav::Info info;
    TEST_ASSERT_FALSE(wav::parse(buf, sizeof(buf), info));
}

void test_zero_length_chunk_does_not_hang()
{
    // Чанк с нулевой длиной. Без защиты от него цикл перебора не сдвинулся бы.
    uint8_t buf[64];
    TEST_ASSERT_TRUE(wav::build_header(16000, 1, 16, 0, buf));
    memcpy(buf + 12, "junk", 4);
    put_u32(buf + 16, 0);
    wav::Info info;
    TEST_ASSERT_FALSE(wav::parse(buf, sizeof(buf), info));
}

int main(int, char**)
{
    UNITY_BEGIN();

    RUN_TEST(test_header_is_canonical);
    RUN_TEST(test_stereo_byte_rate);
    RUN_TEST(test_header_rejects_impossible_arguments);
    RUN_TEST(test_round_trip);
    RUN_TEST(test_routerai_huge_lengths_do_not_extend_data);
    RUN_TEST(test_extra_chunk_before_data);
    RUN_TEST(test_data_shorter_than_header_claims);
    RUN_TEST(test_not_a_wav_is_rejected);
    RUN_TEST(test_non_pcm_format_is_rejected);
    RUN_TEST(test_zero_length_chunk_does_not_hang);

    return UNITY_END();
}
