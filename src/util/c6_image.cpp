// Проверка заголовка образа C6 — без Arduino.
//
// Подробности и обоснование — в include/util/c6_image.h.

#include "util/c6_image.h"

#include <stdio.h>
#include <string.h>

namespace c6 {
namespace {

constexpr uint8_t kImageMagic = 0xE9;
constexpr size_t kChipIdOffset = 0x0C;
constexpr size_t kHashAppendedOffset = 23;
constexpr uint8_t kHashAppendedBit = 0x01;

void set_reason(Info& out, const char* text)
{
    snprintf(out.reason, sizeof(out.reason), "%s", text);
}

}  // namespace

void inspect(const uint8_t* head, size_t head_len, Info& out)
{
    out = Info{};

    if (head == nullptr || head_len < kHeaderBytes) {
        set_reason(out, "файл короче заголовка образа ESP");
        return;
    }

    if (head[0] != kImageMagic) {
        // Самый частый случай на практике: вместо образа положили zip, HTML
        // или образ от другой платформы. Магия отвечает на это одним байтом.
        set_reason(out, "нет магии ESP (0xE9) — это не образ");
        return;
    }

    out.chip_id = static_cast<uint16_t>(head[kChipIdOffset] | (head[kChipIdOffset + 1] << 8));
    if (out.chip_id != kChipIdEsp32C6) {
        char text[96];
        snprintf(text, sizeof(text), "образ собран не для C6 (chip id 0x%04X, нужен 0x%04X)",
            static_cast<unsigned>(out.chip_id), static_cast<unsigned>(kChipIdEsp32C6));
        set_reason(out, text);
        return;
    }

    out.hash_appended = (head[kHashAppendedOffset] & kHashAppendedBit) != 0;
    if (!out.hash_appended) {
        // Без дописанного хеша сверить образ целиком нечем. Записать «как
        // есть» значило бы стереть C6 под образ, целость которого неизвестна,
        // а восстанавливать его можно только проводом.
        set_reason(out, "в образе нет SHA-256 (hash_appended = 0) — запись не начата");
        return;
    }

    out.accepted = true;
}

}  // namespace c6
