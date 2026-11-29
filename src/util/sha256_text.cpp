// Разбор SHA-256 из текста — подробности в include/util/sha256_text.h.

#include "util/sha256_text.h"

#include <string.h>

namespace sha256text {
namespace {

bool is_space(char c)
{
    return c == ' ' || c == '\t' || c == '\r' || c == '\n';
}

/// Значение hex-символа или -1, если это не hex.
int hex_value(char c)
{
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

}  // namespace

bool normalize(const char* in, size_t in_len, char* out)
{
    if (in == nullptr || out == nullptr) return false;

    // Хеш — первый токен: `sha256sum` дописывает имя файла, а скрипт ничего
    // лишнего не пишет. Хвост не проверяем вовсе — важно лишь, что после хеша
    // идёт разделитель, а не продолжение строки.
    size_t i = 0;
    while (i < in_len && is_space(in[i]))
        ++i;

    size_t n = 0;
    while (i < in_len && n < kHexLen) {
        const int v = hex_value(in[i]);
        if (v < 0) break;  // Сразу в нижний регистр: `Update.setSHA256` и сверка у нас сравнивают
        // строки, и «ABC» против «abc» дало бы несовпадение хеша.
        out[n] = static_cast<char>(v < 10 ? '0' + v : 'a' + v - 10);
        ++i;
        ++n;
    }

    if (n != kHexLen) return false;

    // Сразу после 64 символов должен кончаться токен: 65-й hex-символ — это
    // уже другой хеш, а не тот же. А `64 hex и сразу буква` — испорченная
    // строка: `sha256sum` между хешем и именем файла ставит пробел, и слипшееся
    // «хешимя» не разбирается ни одним из инструментов.
    if (i < in_len && !is_space(in[i])) return false;

    out[kHexLen] = '\0';
    return true;
}

}  // namespace sha256text
