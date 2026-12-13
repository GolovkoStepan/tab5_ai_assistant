// Base64 — подробности в include/util/base64.h.

#include "util/base64.h"

namespace b64 {
namespace {

/// Значение символа или -1, если это не base64.
///
/// Пробелы сюда не входят: они обрабатываются отдельно, потому что означают
/// «пропустить», а не «битый символ».
int sextet(char c)
{
    if (c >= 'A' && c <= 'Z') return c - 'A';
    if (c >= 'a' && c <= 'z') return c - 'a' + 26;
    if (c >= '0' && c <= '9') return c - '0' + 52;
    if (c == '+') return 62;
    if (c == '/') return 63;
    return -1;
}

bool is_space(char c)
{
    return c == ' ' || c == '\t' || c == '\r' || c == '\n';
}

}  // namespace

size_t decoded_max(size_t in_len)
{
    // Каждые 4 символа дают 3 байта. Считаем сверху: неполная группа тоже
    // может дать 1–2 байта, и занижать приёмник нельзя.
    return (in_len / 4) * 3 + ((in_len % 4) * 3) / 4 + 3;
}

size_t encoded_len(size_t raw_len)
{
    return ((raw_len + 2) / 3) * 4;
}

bool valid(const char* in, size_t in_len)
{
    size_t ignored = 0;
    return decode(in, in_len, nullptr, 0, &ignored);
}

bool decode(const char* in, size_t in_len, uint8_t* out, size_t out_cap, size_t* out_len)
{
    if (in == nullptr) return false;

    // Один проход по строке: `=` допустим только в конце, остальные символы —
    // только из алфавита, пробелы пропускаются.
    size_t sextets = 0;
    int padding = 0;
    bool padding_seen = false;

    for (size_t i = 0; i < in_len && in[i] != '\0'; ++i) {
        const char c = in[i];
        if (is_space(c)) continue;

        if (c == '=') {
            padding_seen = true;
            if (++padding > 2) return false;
            continue;
        }

        // Данные после `=` — строка битая: либо это не base64, либо файл
        // обрезан и склеен с чем-то ещё.
        if (padding_seen) return false;
        if (sextet(c) < 0) return false;
        ++sextets;
    }

    // Один символ в неполной группе не кодирует ничего: 6 бит — это не байт.
    if (sextets % 4 == 1) return false;

    // Число `=` должно дополнять группу до четырёх. «QQ» без `==` формально
    // декодируется (6 бит отбрасываются), но такая строка почти всегда означает
    // обрезанную передачу — а обрезанный образ на карте не запустится, и искать
    // причину придётся уже на плате.
    const size_t tail = sextets % 4;
    const size_t expected_pad = tail == 0 ? 0 : 4 - tail;
    if (static_cast<size_t>(padding) != expected_pad) return false;

    const size_t bytes = (sextets / 4) * 3 + (tail == 2 ? 1 : (tail == 3 ? 2 : 0));

    // Приёмник не задан — это режим проверки: байты не нужны, важно «годна ли».
    if (out == nullptr) {
        if (out_len != nullptr) *out_len = bytes;
        return true;
    }
    if (bytes > out_cap) return false;

    uint32_t acc = 0;
    int bits = 0;
    size_t produced = 0;

    for (size_t i = 0; i < in_len && in[i] != '\0'; ++i) {
        const char c = in[i];
        if (is_space(c) || c == '=') continue;
        const int v = sextet(c);
        if (v < 0) return false;

        acc = (acc << 6) | static_cast<uint32_t>(v);
        bits += 6;
        if (bits >= 8) {
            bits -= 8;
            out[produced++] = static_cast<uint8_t>((acc >> bits) & 0xFF);
        }
    }

    if (out_len != nullptr) *out_len = produced;
    return true;
}

bool encode(const uint8_t* in, size_t in_len, char* out, size_t out_cap, size_t* out_len)
{
    static const char kAlphabet[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";

    const size_t need = encoded_len(in_len);
    if (need > out_cap) return false;
    if (in_len == 0) {
        if (out_len != nullptr) *out_len = 0;
        return true;
    }
    if (in == nullptr || out == nullptr) return false;

    size_t written = 0;
    size_t i = 0;

    // Полные тройки: 3 байта → 4 символа.
    for (; i + 3 <= in_len; i += 3) {
        const uint32_t v = (static_cast<uint32_t>(in[i]) << 16) | (static_cast<uint32_t>(in[i + 1]) << 8) |
                           static_cast<uint32_t>(in[i + 2]);
        out[written++] = kAlphabet[(v >> 18) & 0x3F];
        out[written++] = kAlphabet[(v >> 12) & 0x3F];
        out[written++] = kAlphabet[(v >> 6) & 0x3F];
        out[written++] = kAlphabet[v & 0x3F];
    }

    // Хвост: один или два байта, остаток добивается `=`.
    const size_t tail = in_len - i;
    if (tail == 1) {
        const uint32_t v = static_cast<uint32_t>(in[i]) << 16;
        out[written++] = kAlphabet[(v >> 18) & 0x3F];
        out[written++] = kAlphabet[(v >> 12) & 0x3F];
        out[written++] = '=';
        out[written++] = '=';
    } else if (tail == 2) {
        const uint32_t v = (static_cast<uint32_t>(in[i]) << 16) | (static_cast<uint32_t>(in[i + 1]) << 8);
        out[written++] = kAlphabet[(v >> 18) & 0x3F];
        out[written++] = kAlphabet[(v >> 12) & 0x3F];
        out[written++] = kAlphabet[(v >> 6) & 0x3F];
        out[written++] = '=';
    }

    if (out_len != nullptr) *out_len = written;
    return true;
}

}  // namespace b64
