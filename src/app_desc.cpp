// Описатель приложения в образе: имя проекта и настоящая версия.
//
// Зачем это нужно. Библиотеки ядра Arduino несут **слабый** `esp_app_desc`, и он
// называет себя `arduino-lib-builder` с версией-хешем сборки ядра (`c26041d`).
// Проверено разбором собранного `firmware.bin` 27.11.2026: любой наш образ
// выглядел как «чужой проект неизвестной версии». Из-за этого OTA не мог
// сравнить версию («это старее текущей?») и не мог отличить свой образ от
// чужого — то есть проверка образа была бы невозможна вовсе.
//
// Решение — своё **сильное** определение `esp_app_desc` в секции `.rodata_desc`,
// как это сделано для варианта `kodedot` в самом ядре. Загрузчик читает эту
// структуру из образа; поля, которые он проверяет, берутся из `sdkconfig` —
// ровно так, как их заполняет IDF.
//
// Подробности — в docs/DECISIONS.md (Р-053) и docs/DEVELOPMENT_PLAN.md (работа 0).

#include <stdint.h>

#include "esp_app_desc.h"
#include "esp_arduino_version.h"
#include "sdkconfig.h"
#include "version.h"

namespace {

/// Смещение файла, в котором лежит описатель (нужно только для справки в
/// комментариях и для `util/ota_image`: 0x20).
constexpr size_t kDescFieldLen = 32;

/// Скопировать строку в поле фиксированной длины, оставив завершающий ноль.
///
/// `std::string_view::copy` в constexpr недоступен без `<string_view>` в
/// старых тулчейнах, а `strncpy` не constexpr. Свой цикл проще и проверяем.
constexpr void copy_field(char* dst, size_t dst_len, const char* src)
{
    if (dst == nullptr || dst_len == 0) return;
    size_t i = 0;
    if (src != nullptr) {
        while (i + 1 < dst_len && src[i] != '\0') {
            dst[i] = src[i];
            ++i;
        }
    }
    dst[i] = '\0';
}

/// Описатель, который поедет в образ.
///
/// Всё считается на этапе компиляции: описатель должен лежать в `.bin`, где его
/// читают загрузчик и экран обновления.
constexpr esp_app_desc_t make_app_desc()
{
    esp_app_desc_t d = {};

    d.magic_word = ESP_APP_DESC_MAGIC_WORD;

    // Имя проекта — по нему `util/ota_image` отличает наш образ от чужого.
    // Длина проверяется `static_assert` ниже: в поле 32 байта, и два проекта с
    // одинаковыми первыми 31 символами не различить.
    copy_field(d.project_name, sizeof(d.project_name), APP_NAME);

    // Версия — та же, что печатает заставка (`APP_VERSION` из `version.h`).
    // Раньше в образе её не было вовсе, только строкой в `.rodata`.
    copy_field(d.version, sizeof(d.version), APP_VERSION);

    copy_field(d.time, sizeof(d.time), __TIME__);
    copy_field(d.date, sizeof(d.date), __DATE__);
    copy_field(d.idf_ver, sizeof(d.idf_ver), IDF_VER);

    // Поля, которые проверяет загрузчик перед переходом. Размер страницы MMU
    // хранится логарифмом по основанию 2: 0x10000 → 16.
    d.min_efuse_blk_rev_full = CONFIG_ESP_EFUSE_BLOCK_REV_MIN_FULL;
    d.max_efuse_blk_rev_full = CONFIG_ESP_EFUSE_BLOCK_REV_MAX_FULL;
    d.mmu_page_size = static_cast<uint8_t>(31 - __builtin_clz(CONFIG_MMU_PAGE_SIZE));

    // app_elf_sha256 оставляем нулями: его заполняет утилита образа после линковки.
    return d;
}

/// Имя проекта должно влезть в поле целиком, иначе образ не отличить от чужого.
static_assert(sizeof(APP_NAME) <= kDescFieldLen, "APP_NAME не влезает в project_name (31 символ)");

}  // namespace

// Сильное определение перекрывает слабое из библиотек ядра.
// `constinit` не даёт перенести инициализацию в рантайм: описатель обязан быть
// уже в образе, а не заполняться при старте.
extern "C" constinit const __attribute__((section(".rodata_desc"), used)) esp_app_desc_t esp_app_desc = make_app_desc();
