// WAV: заголовок и разбор. Подробности — в include/util/wav.h.

#include "util/wav.h"

#include <string.h>

namespace wav {
namespace {

/// Записать 32-битное число младшим байтом вперёд (little-endian).
void put_u32(uint8_t* p, uint32_t v)
{
    p[0] = static_cast<uint8_t>(v & 0xFF);
    p[1] = static_cast<uint8_t>((v >> 8) & 0xFF);
    p[2] = static_cast<uint8_t>((v >> 16) & 0xFF);
    p[3] = static_cast<uint8_t>((v >> 24) & 0xFF);
}

void put_u16(uint8_t* p, uint16_t v)
{
    p[0] = static_cast<uint8_t>(v & 0xFF);
    p[1] = static_cast<uint8_t>((v >> 8) & 0xFF);
}

uint32_t get_u32(const uint8_t* p)
{
    return static_cast<uint32_t>(p[0]) | (static_cast<uint32_t>(p[1]) << 8) | (static_cast<uint32_t>(p[2]) << 16) |
           (static_cast<uint32_t>(p[3]) << 24);
}

uint16_t get_u16(const uint8_t* p)
{
    return static_cast<uint16_t>(static_cast<uint16_t>(p[0]) | (static_cast<uint16_t>(p[1]) << 8));
}

/// Четыре байта идентификатора чанка совпадают с `"xxxx"`.
bool id_is(const uint8_t* p, const char* id)
{
    return memcmp(p, id, 4) == 0;
}

}  // namespace

bool build_header(uint32_t sample_rate, uint8_t channels, uint8_t bits, size_t pcm_bytes, uint8_t* out)
{
    if (out == nullptr) return false;
    if (sample_rate == 0) return false;
    if (channels != 1 && channels != 2) return false;
    if (bits == 0 || (bits % 8) != 0) return false;

    // Поля RIFF 32-битные. Поток длиннее 4 ГиБ в них не выразить, и молча
    // записать обрезанное число значило бы получить файл, который сервер
    // прочитает на 44 байта и бросит.
    if (pcm_bytes > 0xFFFFFFFFu - 36u) return false;

    const uint32_t byte_rate = sample_rate * channels * (bits / 8);
    const uint16_t block_align = static_cast<uint16_t>(channels * (bits / 8));

    uint8_t* p = out;

    memcpy(p, "RIFF", 4);
    put_u32(p + 4, static_cast<uint32_t>(pcm_bytes) + 36u);
    memcpy(p + 8, "WAVE", 4);

    memcpy(p + 12, "fmt ", 4);
    put_u32(p + 16, 16);  // размер fmt для PCM
    put_u16(p + 20, 1);   // формат 1 = PCM без сжатия
    put_u16(p + 22, channels);
    put_u32(p + 24, sample_rate);
    put_u32(p + 28, byte_rate);
    put_u16(p + 32, block_align);
    put_u16(p + 34, bits);

    memcpy(p + 36, "data", 4);
    put_u32(p + 40, static_cast<uint32_t>(pcm_bytes));
    return true;
}

bool parse(const uint8_t* data, size_t len, Info& out)
{
    out = Info{};
    if (data == nullptr || len < 12) return false;
    if (!id_is(data, "RIFF") || !id_is(data + 8, "WAVE")) return false;

    bool have_fmt = false;
    bool have_data = false;
    size_t pos = 12;

    // Перебираем чанки по их длинам. Предел итераций — страховка от чанка с
    // нулевой длиной: без него такой файл означал бы вечный цикл.
    for (int guard = 0; guard < 64 && pos + 8 <= len; ++guard) {
        const uint32_t chunk_len = get_u32(data + pos + 4);
        const size_t body = pos + 8;

        if (id_is(data + pos, "fmt ")) {
            if (chunk_len < 16 || body + 16 > len) return false;

            const uint16_t format = get_u16(data + body);
            // 1 — PCM, 0xFFFE — WAVE_FORMAT_EXTENSIBLE (в нём подформат PCM).
            // Остальное (ADPCM, плавающая точка) мы играть не умеем, и делать
            // вид, что умеем, значит выдать шум вместо речи.
            if (format != 1 && format != 0xFFFE) return false;

            out.channels = static_cast<uint8_t>(get_u16(data + body + 2));
            out.sample_rate = get_u32(data + body + 4);
            out.bits = static_cast<uint8_t>(get_u16(data + body + 14));
            if (out.channels != 1 && out.channels != 2) return false;
            if (out.sample_rate == 0) return false;
            have_fmt = true;
        } else if (id_is(data + pos, "data")) {
            out.data_offset = body;
            // Длину берём по факту. У RouterAI в этом поле `0x7FFFFFFF`
            // (проверено 12.12.2026): доверять ему — значит объявить звуком
            // весь остаток буфера и полтора часа тишины после фразы.
            const size_t avail = body < len ? len - body : 0;
            out.data_len = chunk_len < avail ? static_cast<size_t>(chunk_len) : avail;
            have_data = true;
            break;
        }

        // Чётность: каждый чанк выравнивается на границу слова, и после
        // нечётной длины идёт байт-заполнитель.
        const size_t advance = static_cast<size_t>(chunk_len) + (chunk_len & 1u);
        if (advance == 0) break;
        pos = body + advance;
    }

    return have_fmt && have_data && out.data_len > 0;
}

}  // namespace wav
