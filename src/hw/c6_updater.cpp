// Прошивка C6 с платы: файл с SD-карты через SDIO.
//
// Подробности и обоснование — в include/hw/c6_updater.h. Здесь карта, сверка
// образа и вызовы `esp32-hal-hosted`.

#include "hw/c6_updater.h"

#include <Arduino.h>
#include <SD_MMC.h>
#include <mbedtls/sha256.h>

#include <stdio.h>
#include <string.h>

#include <esp32-hal-hosted.h>

#include "util/c6_image.h"

namespace hw {
namespace {

void set_text(C6Report& report, const char* text)
{
    snprintf(report.text, sizeof(report.text), "%s", text);
}

/// hex из 32 байт дайджеста: 64 символа и завершающий ноль.
void digest_to_hex(const uint8_t* digest, char* out)
{
    static const char kHex[] = "0123456789abcdef";
    for (size_t i = 0; i < 32; ++i) {
        out[i * 2] = kHex[digest[i] >> 4];
        out[i * 2 + 1] = kHex[digest[i] & 0x0F];
    }
    out[64] = '\0';
}

}  // namespace

const char* c6_error_text(C6Result r)
{
    switch (r) {
    case C6Result::Ok: return "готово";
    case C6Result::NotImage: return "это не образ ESP — отказ до записи";
    case C6Result::BadImage: return "образ не прошёл проверку — отказ до записи";
    case C6Result::Refused: return "C6 не принял обновление (старая прошивка не умеет OTA по SDIO)";
    case C6Result::WriteFailed: return "запись оборвалась";
    case C6Result::NotActivated: return "образ записан, но C6 его не подтвердил";
    }
    return "неизвестно";
}

void C6Updater::versions(Version& slave, Version& host) const
{
    uint32_t a = 0, b = 0, c = 0;
    hostedGetHostVersion(&a, &b, &c);
    host.major = a;
    host.minor = b;
    host.patch = c;

    a = b = c = 0;
    hostedGetSlaveVersion(&a, &b, &c);
    slave.major = a;
    slave.minor = b;
    slave.patch = c;
}

bool C6Updater::update_needed(const Version& slave, const Version& host) const
{
    // ESP-Hosted требует совпадения major.minor: протокол между сторонами
    // меняется в пределах мажорной ветки, и «2.13» против «1.4» — как раз тот
    // случай, который ломает приём буфера (Р-083). Patch не сверяем: 2.13.0
    // и 2.13.1 друг другу совместимы.
    if (!slave.known() || !host.known()) return true;
    return slave.major != host.major || slave.minor != host.minor;
}

bool C6Updater::write(const char* path, C6ProgressFn on_progress, void* user, C6Report& report)
{
    report = C6Report{};

    File f = SD_MMC.open(path, FILE_READ);
    if (!f) {
        set_text(report, "файл образа не открылся");
        report.result = C6Result::NotImage;
        return false;
    }

    const size_t total = f.size();
    report.total = total;
    // Меньше заголовка плюс хвост — заведомо не образ. Порог не «1 МБ»:
    // размер образа C6 меняется от версии к версии, и отсекать по нему
    // значило бы однажды отказать настоящему образу.
    if (total <= c6::kHeaderBytes + c6::kHashTailBytes) {
        f.close();
        set_text(report, "файл слишком мал для образа ESP");
        report.result = C6Result::NotImage;
        return false;
    }

    uint8_t head[c6::kHeaderBytes] = {};
    if (f.read(head, c6::kHeaderBytes) != c6::kHeaderBytes) {
        f.close();
        set_text(report, "не удалось прочитать заголовок образа");
        report.result = C6Result::NotImage;
        return false;
    }

    // Правила «что это за образ» — в чистом модуле `util/c6_image` с тестами
    // на хосте: здесь только файл и драйвер.
    c6::Info info;
    c6::inspect(head, c6::kHeaderBytes, info);
    if (!info.accepted) {
        f.close();
        set_text(report, info.reason);
        report.result = C6Result::NotImage;
        return false;
    }

    const bool hash_appended = info.hash_appended;

    // Один проход по файлу: считаем SHA-256 тела образа и держим кольцом
    // последние 32 байта. Второй проход ради хвоста стоил бы ещё 1.2 МБ
    // чтения с карты — а карта здесь медленнее, чем хочется.
    //
    // Заголовок выше уже прочитан, поэтому возвращаемся в начало: хеш
    // считается по ВСЕМУ образу, а не с 24-го байта. Без этого `read_total`
    // не сходился с размером файла, и запись отказывала на «прочитан не
    // полностью» ещё до первого байта в C6.
    f.seek(0);
    uint8_t* buf = static_cast<uint8_t*>(malloc(kChunkBytes));
    if (buf == nullptr) {
        f.close();
        set_text(report, "не хватило памяти на буфер");
        report.result = C6Result::WriteFailed;
        return false;
    }

    mbedtls_sha256_context ctx;
    mbedtls_sha256_init(&ctx);
    mbedtls_sha256_starts(&ctx, 0);

    const size_t body_len = hash_appended ? total - c6::kHashTailBytes : total;
    uint8_t tail[c6::kHashTailBytes] = {};
    size_t tail_fill = 0;
    size_t read_total = 0;
    bool ok = true;

    for (;;) {
        const size_t n = f.read(buf, kChunkBytes);
        if (n == 0) break;
        const size_t chunk_start = read_total;
        read_total += n;

        // Порция может лежать целиком в теле, целиком в хвосте или на их
        // границе — режется по ней. Хешируем порциями, а не побайтно:
        // на 1,2 МБ разница между 600 вызовами и миллионом заметна.
        size_t in_body = 0;
        if (chunk_start < body_len) {
            in_body = n;
            if (chunk_start + n > body_len) in_body = body_len - chunk_start;
        }
        if (in_body > 0 && mbedtls_sha256_update(&ctx, buf, in_body) != 0) {
            ok = false;
            break;
        }
        const size_t in_tail = n - in_body;
        if (in_tail > 0) {
            if (tail_fill + in_tail > c6::kHashTailBytes) {
                ok = false;
                break;
            }
            memcpy(tail + tail_fill, buf + in_body, in_tail);
            tail_fill += in_tail;
        }
    }
    f.close();
    free(buf);

    uint8_t digest[32];
    if (ok && mbedtls_sha256_finish(&ctx, digest) != 0) ok = false;
    mbedtls_sha256_free(&ctx);

    if (!ok) {
        set_text(report, "не удалось посчитать SHA-256 — запись не начата");
        report.result = C6Result::WriteFailed;
        return false;
    }
    if (read_total != total) {
        set_text(report, "файл прочитан не полностью — запись не начата");
        report.result = C6Result::WriteFailed;
        return false;
    }
    if (hash_appended && tail_fill != c6::kHashTailBytes) {
        set_text(report, "хвост образа не прочитан — запись не начата");
        report.result = C6Result::WriteFailed;
        return false;
    }

    digest_to_hex(digest, report.sha256);

    if (hash_appended && memcmp(digest, tail, c6::kHashTailBytes) != 0) {
        // Хеш внутри образа не сошёлся — файл битый. `begin()` у C6 стёр бы
        // раздел, поэтому отказываем ЗДЕСЬ, пока ничего не тронуто.
        set_text(report, "SHA-256 внутри образа не совпал — запись не начата");
        report.result = C6Result::BadImage;
        return false;
    }

    // Буфер выделяем ДО `begin()`: если памяти нет, лучше узнать об этом,
    // пока у C6 ничего не тронуто, чем оставить начатый и брошенный сеанс.
    uint8_t* wbuf = static_cast<uint8_t*>(malloc(kChunkBytes));
    if (wbuf == nullptr) {
        set_text(report, "не хватило памяти на буфер записи");
        report.result = C6Result::WriteFailed;
        return false;
    }

    // Всё проверено — дальше прошивка C6.
    if (!hostedBeginUpdate()) {
        free(wbuf);
        set_text(report, c6_error_text(C6Result::Refused));
        report.result = C6Result::Refused;
        return false;
    }

    f = SD_MMC.open(path, FILE_READ);
    if (!f) {
        free(wbuf);
        set_text(report, "файл образа не открылся для записи");
        report.result = C6Result::WriteFailed;
        return false;
    }

    size_t written = 0;
    bool write_ok = true;
    for (;;) {
        const size_t n = f.read(wbuf, kChunkBytes);
        if (n == 0) break;
        if (!hostedWriteUpdate(wbuf, static_cast<uint32_t>(n))) {
            write_ok = false;
            break;
        }
        written += n;
        report.written = written;
        if (on_progress != nullptr) on_progress(written, total, user);
    }
    f.close();
    free(wbuf);

    if (!write_ok) {
        set_text(report, "C6 не принял порцию образа — прежняя прошивка остаётся");
        report.result = C6Result::WriteFailed;
        return false;
    }

    if (written != total) {
        char text[96];
        snprintf(
            text, sizeof(text), "отдано %u из %u байт", static_cast<unsigned>(written), static_cast<unsigned>(total));
        set_text(report, text);
        report.result = C6Result::WriteFailed;
        return false;
    }

    if (!hostedEndUpdate()) {
        set_text(report, "C6 не принял конец образа — прежняя прошивка остаётся");
        report.result = C6Result::WriteFailed;
        return false;
    }

    // `activate` перезагружает C6. На прошивках младше 2.6 ответ может не
    // прийти вовсе, и Arduino core считает это нормальным: связь после
    // перезагрузки сопроцессора рвётся, и «нет ответа» здесь — не ошибка.
    // Поэтому итог решает версия, которую покажет следующая загрузка.
    if (!hostedActivateUpdate()) {
        set_text(report, "C6 не подтвердил активацию — проверьте версию после перезагрузки");
        report.result = C6Result::NotActivated;
        return false;
    }

    set_text(report, "образ отдан C6 и активирован — перезагрузка");
    report.result = C6Result::Ok;
    return true;
}

}  // namespace hw
