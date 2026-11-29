// Разбор образа прошивки до записи — без Arduino.
//
// Подробности и обоснование — в include/util/ota_image.h.

#include "util/ota_image.h"

#include <stdio.h>
#include <string.h>

namespace ota {
namespace {

/// Смещение заголовка образа в файле.
constexpr size_t kHeaderOffset = 0x00;
/// Смещение `chip_id` в `esp_image_header_t`.
constexpr size_t kChipIdOffset = 0x0C;
/// Смещение `esp_app_desc_t` в образе.
constexpr size_t kDescOffset = 0x20;
/// Магия `esp_app_desc_t`.
constexpr uint32_t kDescMagic = 0xABCD5432;
/// Смещение `version` внутри описателя.
constexpr size_t kDescVersionOffset = 16;
/// Смещение `project_name` внутри описателя.
constexpr size_t kDescProjectOffset = 48;

constexpr uint8_t kImageMagic = 0xE9;

/// Обрезать строку по границе символа UTF-8 (определение ниже).
void trim_utf8(char* text);

/// Скопировать поле фиксированной длины с завершением нулём.
///
/// Поле в образе может быть без нуля вовсе: обрезаем по размеру приёмника и
/// ставим ноль сами, иначе печать по указателю читала бы соседние байты.
///
/// Обрезка — по границе символа UTF-8: имя проекта теоретически может быть
/// кириллическим, и половина буквы в конце строки превратилась бы в мусор при
/// печати причины отказа.
void copy_field(const uint8_t* src, size_t len, char* out, size_t out_len)
{
    if (out == nullptr || out_len == 0) return;
    size_t n = 0;
    while (n < len && n + 1 < out_len && src[n] != 0) {
        out[n] = static_cast<char>(src[n]);
        ++n;
    }
    out[n] = '\0';
    trim_utf8(out);
}

uint16_t read_u16(const uint8_t* p)
{
    return static_cast<uint16_t>(p[0] | (p[1] << 8));
}

uint32_t read_u32(const uint8_t* p)
{
    return static_cast<uint32_t>(p[0]) | (static_cast<uint32_t>(p[1]) << 8) | (static_cast<uint32_t>(p[2]) << 16) |
           (static_cast<uint32_t>(p[3]) << 24);
}

/// Обрезать строку по границе символа UTF-8.
///
/// `snprintf` режет по байтам, а кириллица занимает два байта: обрезка посреди
/// символа даёт на экране «пересобери» с мусорным хвостом вместо причины отказа.
///
/// Проверять «последний байт — продолжение» недостаточно: у целой «й» последний
/// байт тоже `10xxxxxx`, и такой символ срезался бы зря. Поэтому ищем начало
/// последней последовательности и сверяем её длину с тем, сколько байт осталось.
void trim_utf8(char* text)
{
    size_t len = strlen(text);
    if (len == 0) return;

    // Начало последнего символа: отступаем по байтам-продолжениям, максимум три.
    size_t start = len - 1;
    size_t steps = 0;
    while (start > 0 && (static_cast<unsigned char>(text[start]) & 0xC0) == 0x80 && steps < 3) {
        --start;
        ++steps;
    }

    const unsigned char lead = static_cast<unsigned char>(text[start]);
    size_t need = 1;
    if ((lead & 0xE0) == 0xC0) {
        need = 2;
    } else if ((lead & 0xF0) == 0xE0) {
        need = 3;
    } else if ((lead & 0xF8) == 0xF0) {
        need = 4;
    }

    // Символ неполный — срезаем его целиком. Полный оставляем как есть.
    if (len - start < need) {
        text[start] = '\0';
    }
}

/// Отказ: заполнить причину и вернуть false.
bool fail(Info& out, const char* text)
{
    snprintf(out.reason, sizeof(out.reason), "%s", text);
    trim_utf8(out.reason);
    out.accepted = false;
    return false;
}

/// Разобрать `X.Y.Z` в три числа.
bool parse_version(const char* text, int out[3])
{
    out[0] = out[1] = out[2] = 0;
    if (text == nullptr || text[0] == '\0') return false;

    const char* cur = text;
    for (int i = 0; i < 3; ++i) {
        if (*cur < '0' || *cur > '9') return false;
        int value = 0;
        int digits = 0;
        while (*cur >= '0' && *cur <= '9') {
            value = value * 10 + (*cur - '0');
            if (value > 9999) return false;  // мусор, а не версия
            ++cur;
            ++digits;
        }
        if (digits == 0) return false;
        out[i] = value;
        if (i < 2) {
            if (*cur != '.') return false;
            ++cur;
        }
    }
    return true;
}

}  // namespace

int compare_versions(const char* a, const char* b, bool* ok)
{
    int pa[3];
    int pb[3];
    const bool parsed = parse_version(a, pa) && parse_version(b, pb);
    if (ok != nullptr) *ok = parsed;
    if (!parsed) return 0;

    for (int i = 0; i < 3; ++i) {
        if (pa[i] != pb[i]) return pa[i] < pb[i] ? -1 : 1;
    }
    return 0;
}

void inspect(const uint8_t* head, size_t head_len, size_t file_size, const char* current, Info& out)
{
    out = Info{};

    // 1. Размер. Проверяем первым: образ больше слота не запишется физически,
    // и узнать это надо до чтения всех остальных полей.
    if (file_size == 0) {
        fail(out, "файл пустой");
        return;
    }
    if (file_size > kSlotBytes) {
        snprintf(out.reason, sizeof(out.reason), "образ больше слота: %u из %u байт", static_cast<unsigned>(file_size),
            static_cast<unsigned>(kSlotBytes));
        trim_utf8(out.reason);
        return;
    }

    // Проверяем до последнего поля, которое читаем: описатель доходит до
    // `kDescOffset + kDescProjectOffset + 32` = 112. Порог в 36 байт (одно
    // чтение `kDescOffset + 4`) пропускал бы файл короче описателя, и
    // `copy_field` прочитал бы за концом прочитанного буфера — на плате это
    // мусор в имени проекта вместо внятного «файл слишком короткий».
    constexpr size_t kNeedBytes = kDescOffset + kDescProjectOffset + 32;
    if (head == nullptr || head_len < kNeedBytes) {
        fail(out, "файл слишком короткий для образа");
        return;
    }

    // 2. Магия образа.
    if (head[kHeaderOffset] != kImageMagic) {
        fail(out, "это не образ ESP32 (нет магии 0xE9)");
        return;
    }

    // 3. Чип.
    out.chip_id = read_u16(head + kChipIdOffset);
    if (out.chip_id != kChipIdEsp32P4) {
        snprintf(out.reason, sizeof(out.reason), "образ для другого чипа (0x%04X, нужен 0x%04X)",
            static_cast<unsigned>(out.chip_id), static_cast<unsigned>(kChipIdEsp32P4));
        trim_utf8(out.reason);
        return;
    }

    // 4. Описатель приложения.
    if (read_u32(head + kDescOffset) != kDescMagic) {
        fail(out, "в образе нет описателя приложения");
        return;
    }
    copy_field(head + kDescOffset + kDescProjectOffset, 32, out.project, sizeof(out.project));
    copy_field(head + kDescOffset + kDescVersionOffset, 32, out.version, sizeof(out.version));

    // Имя проекта — отказ, а не предупреждение. Заводской образ M5Stack для Tab5
    // тоже ESP32-P4 (chip_id совпадёт), а прошивка у него другая: чужие
    // настройки, чужие разделы, наш `config.json` не читается. Различить их
    // можно только по имени проекта — других различающих полей в образе нет.
    if (strcmp(out.project, kProjectName) != 0) {
        if (strcmp(out.project, kLegacyProjectName) == 0) {
            fail(out, "образ собран до 1.2.0 (без имени проекта) — пересоберите");
        } else if (out.project[0] == '\0') {
            fail(out, "в образе нет имени проекта");
        } else {
            snprintf(out.reason, sizeof(out.reason), "образ другого проекта: «%s»", out.project);
            trim_utf8(out.reason);
        }
        return;
    }

    out.accepted = true;

    // 5. Версия. Сравниваем, только если обе разбираются: иначе «новее» —
    // догадка, а догадка здесь решает, писать ли во флеш.
    if (out.version[0] != '\0' && current != nullptr && current[0] != '\0') {
        bool ok = false;
        const int cmp = compare_versions(out.version, current, &ok);
        if (ok) {
            out.version_known = true;
            out.newer_than_current = cmp > 0;
        }
    }
}

size_t describe(const Info& info, size_t file_size, char* out, size_t out_len)
{
    if (out == nullptr || out_len == 0) return 0;

    if (!info.accepted) {
        const int n = snprintf(out, out_len, "%s", info.reason);
        return (n > 0) ? static_cast<size_t>(n) : 0;
    }

    // Размер в МиБ с двумя знаками: в байтах он не читается, а мегабайты
    // человек сравнивает со слотом 6.25 без калькулятора.
    //
    // `%02lu` на дробной части даёт «1.010» при 1.10 МиБ: ведущий ноль к
    // двузначному остатку не прибавляется, а цифра дописывается. Считаем
    // дробную часть отдельно.
    const unsigned long mib_x100 =
        static_cast<unsigned long>((static_cast<unsigned long long>(file_size) * 100) / 1048576ULL);
    char size_text[24];
    snprintf(size_text, sizeof(size_text), "%lu.%02lu МиБ", mib_x100 / 100, mib_x100 % 100);
    const char* ver = info.version[0] != '\0' ? info.version : "версия неизвестна";

    int n;
    if (info.chip_id == kChipIdEsp32P4) {
        n = snprintf(out, out_len, "%s · %s · ESP32-P4", ver, size_text);
    } else {
        n = snprintf(out, out_len, "%s · %s", ver, size_text);
    }
    if (n <= 0) {
        out[0] = '\0';
        return 0;
    }
    if (static_cast<size_t>(n) >= out_len) return out_len - 1;
    return static_cast<size_t>(n);
}

}  // namespace ota
