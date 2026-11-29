// Тесты разбора образа прошивки: то, что решает «писать во флеш или нет».
//
// Собираем образ в памяти по тем же смещениям, что у настоящего `.bin`, и
// проверяем каждый отказ по отдельности. Настоящий образ 3 МиБ в тест не
// положить, а первые 128 байт — те же.

#include <unity.h>

#include <stdio.h>
#include <string.h>

#include "util/ota_image.h"

namespace {

/// Собрать минимальный «образ»: магия, chip_id, описатель.
void make_image(uint8_t* buf, size_t len, uint16_t chip_id, const char* project, const char* version)
{
    memset(buf, 0, len);
    buf[0] = 0xE9;  // магия образа
    buf[1] = 9;     // число сегментов (не проверяется, но как в жизни)

    // chip_id по смещению 0x0C
    buf[0x0C] = static_cast<uint8_t>(chip_id & 0xFF);
    buf[0x0D] = static_cast<uint8_t>((chip_id >> 8) & 0xFF);

    // esp_app_desc_t по смещению 0x20: магия 0xABCD5432
    const uint32_t magic = 0xABCD5432u;
    buf[0x20] = static_cast<uint8_t>(magic & 0xFF);
    buf[0x21] = static_cast<uint8_t>((magic >> 8) & 0xFF);
    buf[0x22] = static_cast<uint8_t>((magic >> 16) & 0xFF);
    buf[0x23] = static_cast<uint8_t>((magic >> 24) & 0xFF);

    // version — смещение 16 внутри описателя, project_name — 48
    if (version != nullptr) snprintf(reinterpret_cast<char*>(buf + 0x20 + 16), 32, "%s", version);
    if (project != nullptr) snprintf(reinterpret_cast<char*>(buf + 0x20 + 48), 32, "%s", project);
}

constexpr size_t kSize = 4096;

uint8_t buf[kSize];

/// Строка — корректный UTF-8 (нет обрезанной последовательности на конце).
///
/// Инвариант всех причин отказа: они печатаются на экране, и обрезанная
/// кириллица выглядит как мусор, а не как «почему не стали обновлять».
bool valid_utf8(const char* text)
{
    const unsigned char* p = reinterpret_cast<const unsigned char*>(text);
    while (*p != 0) {
        size_t need = 0;
        unsigned char lead = *p;
        if ((lead & 0x80) == 0x00) {
            need = 1;
        } else if ((lead & 0xE0) == 0xC0) {
            need = 2;
        } else if ((lead & 0xF0) == 0xE0) {
            need = 3;
        } else if ((lead & 0xF8) == 0xF0) {
            need = 4;
        } else {
            return false;  // байт-продолжение или 0xFF на месте начала
        }
        for (size_t i = 1; i < need; ++i) {
            if ((p[i] & 0xC0) != 0x80) return false;  // строка кончилась раньше символа
        }
        p += need;
    }
    return true;
}

}  // namespace

void test_good_image_accepted()
{
    make_image(buf, sizeof(buf), ota::kChipIdEsp32P4, ota::kProjectName, "1.2.0");
    ota::Info info;
    ota::inspect(buf, sizeof(buf), 3000000, "1.1.0", info);

    TEST_ASSERT_TRUE(info.accepted);
    TEST_ASSERT_EQUAL_STRING("", info.reason);
    TEST_ASSERT_EQUAL_HEX16(ota::kChipIdEsp32P4, info.chip_id);
    TEST_ASSERT_EQUAL_STRING("1.2.0", info.version);
    TEST_ASSERT_EQUAL_STRING("TAB5 AI Assistant", info.project);
    TEST_ASSERT_TRUE(info.version_known);
    TEST_ASSERT_TRUE(info.newer_than_current);
}

void test_older_version_is_not_newer()
{
    make_image(buf, sizeof(buf), ota::kChipIdEsp32P4, ota::kProjectName, "1.0.0");
    ota::Info info;
    ota::inspect(buf, sizeof(buf), 3000000, "1.1.0", info);

    TEST_ASSERT_TRUE(info.accepted);  // старее — не отказ, решает человек
    TEST_ASSERT_TRUE(info.version_known);
    TEST_ASSERT_FALSE(info.newer_than_current);
}

void test_same_version_is_not_newer()
{
    make_image(buf, sizeof(buf), ota::kChipIdEsp32P4, ota::kProjectName, "1.1.0");
    ota::Info info;
    ota::inspect(buf, sizeof(buf), 3000000, "1.1.0", info);

    TEST_ASSERT_TRUE(info.accepted);
    TEST_ASSERT_TRUE(info.version_known);
    TEST_ASSERT_FALSE(info.newer_than_current);
}

void test_wrong_chip_rejected()
{
    // ESP32-S3 — образ от другой платы. Именно этот случай раньше нечем было
    // поймать: project_name в образе чужой, а версия бесполезна.
    make_image(buf, sizeof(buf), 0x0009, "esp32-s3", "1.2.0");
    ota::Info info;
    ota::inspect(buf, sizeof(buf), 3000000, "1.1.0", info);

    TEST_ASSERT_FALSE(info.accepted);
    TEST_ASSERT_NOT_EQUAL('\0', info.reason[0]);
    TEST_ASSERT_TRUE(strstr(info.reason, "другого чипа") != nullptr);
}

void test_no_image_magic_rejected()
{
    make_image(buf, sizeof(buf), ota::kChipIdEsp32P4, ota::kProjectName, "1.2.0");
    buf[0] = 'P';  // например, zip или текстовый файл
    ota::Info info;
    ota::inspect(buf, sizeof(buf), 3000000, "1.1.0", info);

    TEST_ASSERT_FALSE(info.accepted);
    TEST_ASSERT_TRUE(strstr(info.reason, "0xE9") != nullptr);
}

void test_no_app_desc_rejected()
{
    make_image(buf, sizeof(buf), ota::kChipIdEsp32P4, ota::kProjectName, "1.2.0");
    buf[0x20] = 0;  // испорченная магия описателя
    ota::Info info;
    ota::inspect(buf, sizeof(buf), 3000000, "1.1.0", info);

    TEST_ASSERT_FALSE(info.accepted);
    TEST_ASSERT_TRUE(strstr(info.reason, "описателя") != nullptr);
}

void test_too_big_rejected()
{
    make_image(buf, sizeof(buf), ota::kChipIdEsp32P4, ota::kProjectName, "1.2.0");
    ota::Info info;
    ota::inspect(buf, sizeof(buf), ota::kSlotBytes + 1, "1.1.0", info);

    TEST_ASSERT_FALSE(info.accepted);
    TEST_ASSERT_TRUE(strstr(info.reason, "больше слота") != nullptr);
}

void test_exactly_slot_size_accepted()
{
    // Граница: ровно размер слота — можно. Больше — нельзя.
    make_image(buf, sizeof(buf), ota::kChipIdEsp32P4, ota::kProjectName, "1.2.0");
    ota::Info info;
    ota::inspect(buf, sizeof(buf), ota::kSlotBytes, "1.1.0", info);
    TEST_ASSERT_TRUE(info.accepted);
}

void test_empty_file_rejected()
{
    ota::Info info;
    ota::inspect(nullptr, 0, 0, "1.1.0", info);
    TEST_ASSERT_FALSE(info.accepted);
    TEST_ASSERT_TRUE(strstr(info.reason, "пустой") != nullptr);
}

void test_truncated_head_rejected()
{
    make_image(buf, sizeof(buf), ota::kChipIdEsp32P4, ota::kProjectName, "1.2.0");
    ota::Info info;
    ota::inspect(buf, 8, 3000000, "1.1.0", info);
    TEST_ASSERT_FALSE(info.accepted);
    TEST_ASSERT_TRUE(strstr(info.reason, "короткий") != nullptr);
}

/// Файл короче описателя — отказ, а не чтение за концом буфера.
///
/// Найдено при приёмке: `inspect` проверял только 36 байт (одно чтение
/// `kDescOffset + 4`), а имя проекта лежит на 0x48 и занимает 32 байта — то
/// есть до 112-го. На файле в 64 байта `copy_field` читал уже не тот буфер.
void test_file_shorter_than_app_desc_rejected()
{
    const size_t lens[] = {36, 64, 100, 111};
    for (size_t i = 0; i < sizeof(lens) / sizeof(lens[0]); ++i) {
        make_image(buf, sizeof(buf), ota::kChipIdEsp32P4, ota::kProjectName, "1.2.0");
        ota::Info info;
        ota::inspect(buf, lens[i], 3000000, "1.1.0", info);
        TEST_ASSERT_FALSE_MESSAGE(info.accepted, "образ короче описателя не должен приниматься");
        TEST_ASSERT_TRUE(strstr(info.reason, "короткий") != nullptr);
    }

    // Ровно 112 — уже хватает на все прочитанные поля.
    make_image(buf, sizeof(buf), ota::kChipIdEsp32P4, ota::kProjectName, "1.2.0");
    ota::Info info;
    ota::inspect(buf, 112, 3000000, "1.1.0", info);
    TEST_ASSERT_TRUE(info.accepted);
}

void test_legacy_image_rejected_with_hint()
{
    // Образ, собранный до v1.2.0, несёт слабый описатель ядра. Отказ, но с
    // отдельной причиной: лечится пересборкой, а не повторной загрузкой.
    make_image(buf, sizeof(buf), ota::kChipIdEsp32P4, ota::kLegacyProjectName, "c26041d");
    ota::Info info;
    ota::inspect(buf, sizeof(buf), 3000000, "1.1.0", info);

    TEST_ASSERT_FALSE(info.accepted);
    TEST_ASSERT_TRUE(strstr(info.reason, "пересоберите") != nullptr);
}

void test_foreign_project_rejected()
{
    // Заводской образ M5Stack для Tab5 — тоже ESP32-P4, chip_id его не отсеет.
    // Различить можно только по имени проекта.
    make_image(buf, sizeof(buf), ota::kChipIdEsp32P4, "M5Tab5-UserDemo", "1.0.0");
    ota::Info info;
    ota::inspect(buf, sizeof(buf), 3000000, "1.1.0", info);

    TEST_ASSERT_FALSE(info.accepted);
    TEST_ASSERT_TRUE(strstr(info.reason, "другого проекта") != nullptr);
    TEST_ASSERT_TRUE(strstr(info.reason, "M5Tab5-UserDemo") != nullptr);
}

void test_empty_project_name_rejected()
{
    make_image(buf, sizeof(buf), ota::kChipIdEsp32P4, nullptr, "1.2.0");
    ota::Info info;
    ota::inspect(buf, sizeof(buf), 3000000, "1.1.0", info);

    TEST_ASSERT_FALSE(info.accepted);
    TEST_ASSERT_TRUE(strstr(info.reason, "нет имени проекта") != nullptr);
}

void test_unparsable_version_means_unknown()
{
    make_image(buf, sizeof(buf), ota::kChipIdEsp32P4, ota::kProjectName, "abc");
    ota::Info info;
    ota::inspect(buf, sizeof(buf), 3000000, "1.1.0", info);

    TEST_ASSERT_TRUE(info.accepted);
    TEST_ASSERT_FALSE(info.version_known);
}

void test_describe_good_image()
{
    make_image(buf, sizeof(buf), ota::kChipIdEsp32P4, ota::kProjectName, "1.2.0");
    ota::Info info;
    ota::inspect(buf, sizeof(buf), 3103920, "1.1.0", info);

    char out[96];
    ota::describe(info, 3103920, out, sizeof(out));
    TEST_ASSERT_EQUAL_STRING("1.2.0 · 2.96 МиБ · ESP32-P4", out);
}

void test_describe_rejected_image()
{
    make_image(buf, sizeof(buf), 0x0009, "x", "1.2.0");
    ota::Info info;
    ota::inspect(buf, sizeof(buf), 3000000, "1.1.0", info);

    char out[96];
    ota::describe(info, 3000000, out, sizeof(out));
    TEST_ASSERT_TRUE(strstr(out, "другого чипа") != nullptr);
}

void test_describe_unknown_version()
{
    make_image(buf, sizeof(buf), ota::kChipIdEsp32P4, ota::kProjectName, nullptr);
    ota::Info info;
    ota::inspect(buf, sizeof(buf), 1048576, "1.1.0", info);

    char out[96];
    ota::describe(info, 1048576, out, sizeof(out));
    TEST_ASSERT_TRUE(strstr(out, "версия неизвестна") != nullptr);
    TEST_ASSERT_TRUE(strstr(out, "1.00 МиБ") != nullptr);
}

void test_compare_versions_numeric_not_lexicographic()
{
    // Строковое сравнение сказало бы, что «1.10.0» < «1.9.0».
    TEST_ASSERT_EQUAL_INT(1, ota::compare_versions("1.10.0", "1.9.0"));
    TEST_ASSERT_EQUAL_INT(-1, ota::compare_versions("1.9.0", "1.10.0"));
}

void test_compare_versions_equal()
{
    bool ok = false;
    TEST_ASSERT_EQUAL_INT(0, ota::compare_versions("1.1.0", "1.1.0", &ok));
    TEST_ASSERT_TRUE(ok);
}

void test_compare_versions_garbage_reports_failure()
{
    bool ok = true;
    ota::compare_versions("abc", "1.1.0", &ok);
    TEST_ASSERT_FALSE(ok);

    ok = true;
    ota::compare_versions("1.1", "1.1.0", &ok);
    TEST_ASSERT_FALSE(ok);

    ok = true;
    ota::compare_versions("", "1.1.0", &ok);
    TEST_ASSERT_FALSE(ok);

    ok = true;
    TEST_ASSERT_EQUAL_INT(0, ota::compare_versions(nullptr, "1.1.0", &ok));
    TEST_ASSERT_FALSE(ok);
}

void test_compare_versions_suffix_ignored()
{
    // Хвост после третьего числа не мешает: версия у нас числовая.
    bool ok = false;
    TEST_ASSERT_EQUAL_INT(0, ota::compare_versions("1.2.0-rc1", "1.2.0", &ok));
    TEST_ASSERT_TRUE(ok);
}

void test_all_reasons_are_valid_utf8()
{
    // Каждая причина отказа печатается на экране. Обрезанная посреди буквы
    // кириллица выглядела бы мусором вместо объяснения.
    auto check = [](ota::Info& info) { TEST_ASSERT_TRUE(valid_utf8(info.reason)); };

    ota::Info info;

    ota::inspect(nullptr, 0, 0, "1.1.0", info);
    check(info);

    make_image(buf, sizeof(buf), ota::kChipIdEsp32P4, ota::kProjectName, "1.2.0");
    ota::inspect(buf, sizeof(buf), ota::kSlotBytes + 1, "1.1.0", info);
    check(info);

    ota::inspect(buf, 8, 3000000, "1.1.0", info);
    check(info);

    buf[0] = 'P';
    ota::inspect(buf, sizeof(buf), 3000000, "1.1.0", info);
    check(info);

    make_image(buf, sizeof(buf), 0x0009, ota::kProjectName, "1.2.0");
    ota::inspect(buf, sizeof(buf), 3000000, "1.1.0", info);
    check(info);

    make_image(buf, sizeof(buf), ota::kChipIdEsp32P4, ota::kProjectName, "1.2.0");
    buf[0x20] = 0;
    ota::inspect(buf, sizeof(buf), 3000000, "1.1.0", info);
    check(info);

    make_image(buf, sizeof(buf), ota::kChipIdEsp32P4, ota::kLegacyProjectName, "c26041d");
    ota::inspect(buf, sizeof(buf), 3000000, "1.1.0", info);
    check(info);

    make_image(buf, sizeof(buf), ota::kChipIdEsp32P4, "M5Tab5-UserDemo", "1.0.0");
    ota::inspect(buf, sizeof(buf), 3000000, "1.1.0", info);
    check(info);

    make_image(buf, sizeof(buf), ota::kChipIdEsp32P4, nullptr, "1.2.0");
    ota::inspect(buf, sizeof(buf), 3000000, "1.1.0", info);
    check(info);
}

void test_reason_truncation_keeps_utf8()
{
    // Поле причины ограничено; проверяем, что обрезка не рвёт букву.
    // Длинное имя проекта заведомо длиннее буфера.
    const char* long_name = "очень-длинное-имя-проекта-которое-не-влезет-в-причину-отказа-никогда";
    make_image(buf, sizeof(buf), ota::kChipIdEsp32P4, long_name, "1.0.0");
    ota::Info info;
    ota::inspect(buf, sizeof(buf), 3000000, "1.1.0", info);

    TEST_ASSERT_FALSE(info.accepted);
    TEST_ASSERT_TRUE(valid_utf8(info.reason));
    TEST_ASSERT_TRUE(strstr(info.reason, "другого проекта") != nullptr);
}

/// Дробная часть размера не «склеивается» с целой.
///
/// `%02lu` на 10 даёт «10», и «%lu.%02lu» от 1.10 МиБ дало бы «1.010».
/// Форматирование вынесено в отдельный буфер, поэтому тест проверяет
/// результат целиком.
void test_describe_size_fraction_is_two_digits()
{
    make_image(buf, sizeof(buf), ota::kChipIdEsp32P4, ota::kProjectName, "1.2.0");
    ota::Info info;
    // 1.10 МиБ = 1 МиБ + 0.10 МиБ: 1048576 + 104858 = 1153434.
    ota::inspect(buf, sizeof(buf), 1153434, "1.1.0", info);
    TEST_ASSERT_TRUE(info.accepted);

    char text[160];
    ota::describe(info, 1153434, text, sizeof(text));
    TEST_ASSERT_TRUE_MESSAGE(strstr(text, "1.10 МиБ") != nullptr, text);
}

int main(int, char**)
{
    UNITY_BEGIN();

    RUN_TEST(test_good_image_accepted);
    RUN_TEST(test_older_version_is_not_newer);
    RUN_TEST(test_same_version_is_not_newer);
    RUN_TEST(test_wrong_chip_rejected);
    RUN_TEST(test_no_image_magic_rejected);
    RUN_TEST(test_no_app_desc_rejected);
    RUN_TEST(test_too_big_rejected);
    RUN_TEST(test_exactly_slot_size_accepted);
    RUN_TEST(test_empty_file_rejected);
    RUN_TEST(test_truncated_head_rejected);
    RUN_TEST(test_file_shorter_than_app_desc_rejected);
    RUN_TEST(test_legacy_image_rejected_with_hint);
    RUN_TEST(test_foreign_project_rejected);
    RUN_TEST(test_empty_project_name_rejected);
    RUN_TEST(test_unparsable_version_means_unknown);
    RUN_TEST(test_describe_good_image);
    RUN_TEST(test_describe_size_fraction_is_two_digits);
    RUN_TEST(test_describe_rejected_image);
    RUN_TEST(test_describe_unknown_version);
    RUN_TEST(test_compare_versions_numeric_not_lexicographic);
    RUN_TEST(test_compare_versions_equal);
    RUN_TEST(test_compare_versions_garbage_reports_failure);
    RUN_TEST(test_compare_versions_suffix_ignored);
    RUN_TEST(test_all_reasons_are_valid_utf8);
    RUN_TEST(test_reason_truncation_keeps_utf8);

    return UNITY_END();
}
