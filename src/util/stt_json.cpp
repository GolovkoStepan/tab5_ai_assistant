// Распознавание речи: тело запроса и разбор ответа. См. include/util/stt_json.h.

#include "util/stt_json.h"

#include <stdio.h>
#include <string.h>

#include <ArduinoJson.h>

namespace stt {
namespace {

/// Сколько байт занимает неизменная часть тела вокруг base64 и строк.
constexpr size_t kScaffoldBytes = 96;

}  // namespace

size_t request_bytes(const char* model, const char* language, size_t b64_len)
{
    const size_t m = model != nullptr ? strlen(model) : 0;
    const size_t l = language != nullptr ? strlen(language) : 0;
    // Оболочка + модель + язык + base64 (он не экранируется: алфавит base64
    // не содержит ни кавычек, ни обратных слэшей).
    return kScaffoldBytes + m + l + b64_len;
}

size_t build_request(
    const char* model, const char* language, const char* b64, size_t b64_len, char* out, size_t out_len)
{
    if (model == nullptr || model[0] == '\0') return 0;
    if (b64 == nullptr || b64_len == 0) return 0;
    if (out == nullptr || out_len == 0) return 0;

    int n;
    if (language != nullptr && language[0] != '\0') {
        n = snprintf(out, out_len,
            "{\"model\":\"%s\",\"input_audio\":{\"data\":\"%.*s\",\"format\":\"wav\"},\"language\":\"%s\"}", model,
            static_cast<int>(b64_len), b64, language);
    } else {
        n = snprintf(out, out_len, "{\"model\":\"%s\",\"input_audio\":{\"data\":\"%.*s\",\"format\":\"wav\"}}", model,
            static_cast<int>(b64_len), b64);
    }

    if (n < 0 || static_cast<size_t>(n) >= out_len) return 0;
    return static_cast<size_t>(n);
}

bool parse_response(
    const char* json, size_t len, char* text_out, size_t text_cap, Result& out, char* err, size_t err_len)
{
    out = Result{};
    if (err != nullptr && err_len > 0) err[0] = '\0';

    if (json == nullptr || len == 0) {
        if (err != nullptr && err_len > 0) snprintf(err, err_len, "пустой ответ распознавания");
        return false;
    }

    JsonDocument doc;
    const DeserializationError e = deserializeJson(doc, json, len);
    if (e) {
        if (err != nullptr && err_len > 0) snprintf(err, err_len, "ответ не JSON: %s", e.c_str());
        return false;
    }

    // Сервер может ответить ошибкой и HTTP 200 (так бывает у прокси перед
    // настоящим шлюзом), поэтому поле проверяем явно.
    if (!doc["error"].isNull()) {
        const char* msg = doc["error"]["message"] | static_cast<const char*>(nullptr);
        if (msg == nullptr) msg = doc["error"] | static_cast<const char*>(nullptr);
        if (err != nullptr && err_len > 0) snprintf(err, err_len, "%s", msg != nullptr ? msg : "ошибка распознавания");
        return false;
    }

    if (!doc["text"].is<const char*>()) {
        if (err != nullptr && err_len > 0) snprintf(err, err_len, "в ответе нет поля text");
        return false;
    }

    const char* text = doc["text"] | "";
    size_t text_len = strlen(text);

    // Ведущие и хвостовые пробелы — от модели, не от человека: она часто
    // начинает ответ с пробела, и в поле ввода это видно (« включи свет»).
    // Чистим здесь, а не в экране: так действует на всех путях.
    while (text_len > 0 && (text[0] == ' ' || text[0] == '\t' || text[0] == '\n' || text[0] == '\r')) {
        ++text;
        --text_len;
    }
    while (text_len > 0) {
        const char c = text[text_len - 1];
        if (c == ' ' || c == '\t' || c == '\n' || c == '\r') {
            --text_len;
        } else {
            break;
        }
    }

    if (text_out != nullptr && text_cap > 0) {
        size_t n = text_len < text_cap - 1 ? text_len : text_cap - 1;
        // Отступаем к началу символа: см. copy_str в util/settings.
        while (n > 0 && (static_cast<unsigned char>(text[n]) & 0xC0) == 0x80)
            --n;
        memcpy(text_out, text, n);
        text_out[n] = '\0';
        out.text = text_out;
        out.text_len = n;
    } else {
        out.text = nullptr;
        out.text_len = 0;
    }

    out.seconds = doc["usage"]["seconds"] | 0.0f;
    out.cost = doc["usage"]["cost"] | 0.0f;
    return true;
}

}  // namespace stt
