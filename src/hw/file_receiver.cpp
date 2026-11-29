// Приём файла на SD по Serial — подробности в include/hw/file_receiver.h.
//
// Пишем в `<путь>.part` и переименовываем только после совпадения размера и
// SHA-256: на карте либо целый файл, либо ничего.

#include "hw/file_receiver.h"

#include <Arduino.h>
#include <SD_MMC.h>
#include <mbedtls/sha256.h>

#include <stdio.h>
#include <string.h>

#include "util/base64.h"
#include "util/ota_image.h"
#include "util/serial_cmd.h"

namespace hw {
namespace {

/// Открытый файл кладём в кучу: `File` — это объект с буфером, и держать его в
/// классе значило бы тянуть <SD_MMC.h> в заголовок, который видят тесты.
File* as_file(void* p)
{
    return static_cast<File*>(p);
}

mbedtls_sha256_context* as_sha(void* p)
{
    return static_cast<mbedtls_sha256_context*>(p);
}

/// Перевести hash в нижний регистр и проверить, что это 64 hex-символа.
bool normalize_sha(const char* in, char* out, size_t out_len)
{
    if (in == nullptr || out_len < 65) return false;
    size_t n = 0;
    while (n < 64 && in[n] != '\0') {
        char c = in[n];
        if (c >= 'A' && c <= 'F') c = static_cast<char>(c - 'A' + 'a');
        const bool hex = (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f');
        if (!hex) return false;
        out[n] = c;
        ++n;
    }
    if (n != 64) return false;
    out[64] = '\0';
    return true;
}

}  // namespace

const char* put_error_text(PutResult r)
{
    switch (r) {
    case PutResult::Ok: return "готово";
    case PutResult::NotStarted: return "приём не начат — нужен put begin";
    case PutResult::AlreadyStarted: return "приём уже идёт — сначала put end или отмена";
    case PutResult::OpenFailed: return "не удалось открыть файл на карте";
    case PutResult::WriteFailed: return "ошибка записи на карту (место или карта?)";
    case PutResult::TooMuch: return "данных больше, чем обещано в put begin";
    case PutResult::BadData: return "данные не base64 — передача испорчена";
    case PutResult::Mismatch: return "размер или хеш не совпали с обещанными";
    }
    return "приём не удался";
}

PutResult FileReceiver::begin(const char* path, size_t total, const char* sha256, char* err, size_t err_len)
{
    if (_active) {
        if (err != nullptr) snprintf(err, err_len, "%s", put_error_text(PutResult::AlreadyStarted));
        return PutResult::AlreadyStarted;
    }
    if (path == nullptr || path[0] == '\0' || total == 0) {
        if (err != nullptr) snprintf(err, err_len, "%s", "нужны путь и размер файла");
        return PutResult::OpenFailed;
    }

    // Путь — от корня карты. Отказ на выход наружу: команду подаёт скрипт, но
    // ошибиться в ней легко, а `../../config.json` затёр бы настройки.
    if (path[0] != '/' || strstr(path, "..") != nullptr) {
        if (err != nullptr) snprintf(err, err_len, "%s", "путь должен начинаться с / и не содержать ..");
        return PutResult::OpenFailed;
    }
    if (strlen(path) >= sizeof(_path)) {
        if (err != nullptr) snprintf(err, err_len, "%s", "путь слишком длинный");
        return PutResult::OpenFailed;
    }
    if (total > ota::kSlotBytes) {
        // Не отказ по существу: файл может быть и не образом. Но образ больше
        // слота не запишется всё равно, и принимать его — минуты впустую.
        if (err != nullptr) snprintf(err, err_len, "%s", "размер больше слота прошивки");
        return PutResult::OpenFailed;
    }

    if (!normalize_sha(sha256, _expected_sha, sizeof(_expected_sha))) {
        if (err != nullptr) snprintf(err, err_len, "%s", "хеш должен быть 64 hex-символа");
        return PutResult::OpenFailed;
    }

    snprintf(_path, sizeof(_path), "%s", path);
    snprintf(_part_path, sizeof(_part_path), "%s.part", path);

    auto* file = new File();
    if (file == nullptr) {
        if (err != nullptr) snprintf(err, err_len, "%s", "не хватило памяти");
        return PutResult::OpenFailed;
    }
    *file = SD_MMC.open(_part_path, FILE_WRITE);
    if (!*file) {
        delete file;
        if (err != nullptr) snprintf(err, err_len, "%s", put_error_text(PutResult::OpenFailed));
        return PutResult::OpenFailed;
    }

    auto* sha = new mbedtls_sha256_context();
    if (sha == nullptr) {
        file->close();
        delete file;
        if (err != nullptr) snprintf(err, err_len, "%s", "не хватило памяти");
        return PutResult::OpenFailed;
    }
    mbedtls_sha256_init(sha);
    mbedtls_sha256_starts(sha, 0);  // 0 — SHA-256, не SHA-224

    _file = file;
    _sha = sha;
    _total = total;
    _received = 0;
    _active = true;

    if (err != nullptr && err_len > 0) err[0] = '\0';
    return PutResult::Ok;
}

PutResult FileReceiver::data(const char* text, size_t text_len, char* err, size_t err_len)
{
    if (!_active) {
        if (err != nullptr) snprintf(err, err_len, "%s", put_error_text(PutResult::NotStarted));
        return PutResult::NotStarted;
    }

    // 960 символов base64 — это не больше 720 байт (см. `kPutChunk`). Буфер на
    // стеке маленький намеренно: 4-КБ приёмник в `hw/ota` уже валил плату по
    // защите стека, и повторять ту же ошибку здесь незачем.
    uint8_t raw[serialcmd::kPutChunk + 16];

    // Порция больше буфера дала бы от `decode` тот же «не base64», и искать
    // причину пришлось бы в скрипте наугад. Считаем по значимым символам, а не
    // по длине строки: переносы и пробелы данных не добавляют, и учитывать их
    // значило бы отвергать нормальную порцию, разбитую на строки.
    size_t sextets = 0;
    for (size_t i = 0; i < text_len && text[i] != '\0'; ++i) {
        const char c = text[i];
        if (c != ' ' && c != '\t' && c != '\r' && c != '\n' && c != '=') ++sextets;
    }
    if (b64::decoded_max(sextets) > sizeof(raw)) {
        if (err != nullptr) snprintf(err, err_len, "порция больше %u байт", static_cast<unsigned>(sizeof(raw)));
        return PutResult::BadData;
    }

    size_t raw_len = 0;
    if (!b64::decode(text, text_len, raw, sizeof(raw), &raw_len)) {
        if (err != nullptr) snprintf(err, err_len, "%s", put_error_text(PutResult::BadData));
        return PutResult::BadData;
    }

    if (_received + raw_len > _total) {
        if (err != nullptr) snprintf(err, err_len, "%s", put_error_text(PutResult::TooMuch));
        return PutResult::TooMuch;
    }

    File* file = as_file(_file);
    const size_t w = file->write(raw, raw_len);
    if (w != raw_len) {
        if (err != nullptr) snprintf(err, err_len, "%s", put_error_text(PutResult::WriteFailed));
        return PutResult::WriteFailed;
    }

    mbedtls_sha256_update(as_sha(_sha), raw, raw_len);
    _received += raw_len;

    if (err != nullptr && err_len > 0) err[0] = '\0';
    return PutResult::Ok;
}

PutResult FileReceiver::end(char* err, size_t err_len)
{
    if (!_active) {
        if (err != nullptr) snprintf(err, err_len, "%s", put_error_text(PutResult::NotStarted));
        return PutResult::NotStarted;
    }

    File* file = as_file(_file);
    file->close();
    delete file;
    _file = nullptr;

    unsigned char digest[32];
    mbedtls_sha256_context* sha = as_sha(_sha);
    mbedtls_sha256_finish(sha, digest);
    mbedtls_sha256_free(sha);
    delete sha;
    _sha = nullptr;

    char got[65];
    for (int i = 0; i < 32; ++i) {
        snprintf(got + i * 2, 3, "%02x", digest[i]);
    }

    if (_received != _total) {
        // Огрызок на карте не нужен: следующий приём начнётся с чистого места,
        // а `ota check` не наткнётся на файл, который «почти образ».
        SD_MMC.remove(_part_path);
        _active = false;
        if (err != nullptr) {
            snprintf(err, err_len, "получено %u из %u байт", static_cast<unsigned>(_received),
                static_cast<unsigned>(_total));
        }
        return PutResult::Mismatch;
    }

    if (strcmp(got, _expected_sha) != 0) {
        SD_MMC.remove(_part_path);
        _active = false;
        if (err != nullptr) snprintf(err, err_len, "хеш не совпал: получен %s", got);
        return PutResult::Mismatch;
    }

    // Размер и хеш сошлись — теперь имя окончательное. Если старый файл был,
    // `rename` поверх него на FAT32 работает; если нет — просто создаётся.
    SD_MMC.remove(_path);
    if (!SD_MMC.rename(_part_path, _path)) {
        SD_MMC.remove(_part_path);
        _active = false;
        if (err != nullptr) snprintf(err, err_len, "%s", "не удалось переименовать файл");
        return PutResult::WriteFailed;
    }

    _active = false;
    if (err != nullptr && err_len > 0) {
        snprintf(err, err_len, "%s (%u байт, хеш совпал)", _path, static_cast<unsigned>(_received));
    }
    return PutResult::Ok;
}

void FileReceiver::abort()
{
    if (_file != nullptr) {
        File* file = as_file(_file);
        file->close();
        delete file;
        _file = nullptr;
    }
    if (_sha != nullptr) {
        mbedtls_sha256_context* sha = as_sha(_sha);
        mbedtls_sha256_free(sha);
        delete sha;
        _sha = nullptr;
    }
    if (_active && _part_path[0] != '\0') SD_MMC.remove(_part_path);
    _active = false;
    _received = 0;
    _total = 0;
}

}  // namespace hw
