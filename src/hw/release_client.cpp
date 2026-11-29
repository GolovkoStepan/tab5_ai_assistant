// Список релизов с GitHub: сеть. См. include/hw/release_client.h.
//
// Три места, где легко ошибиться, и все три уже случались в этом проекте:
//
//  1. `NetworkClientSecure::read()` возвращает `-1`, когда в текущей TLS-записи
//     нет данных — это не конец ответа (Р-058, обрыв на 32047 байтах).
//  2. `HTTPClient` по умолчанию НЕ идёт по редиректам, а API и ассеты GitHub
//     отвечают `302`. Здесь редиректы включены явно.
//  3. Ответ бывает и с `Content-Length`, и `chunked`. Первый случай простой:
//     читаем до известного размера. Второй — читаем, пока сервер отдаёт:
//     пустое чтение после паузы и означает конец. Декодировать чанки не надо:
//     нам не нужен поток по частям, нужен весь JSON целиком.

#include "hw/release_client.h"

#include <HTTPClient.h>
#include <NetworkClientSecure.h>
#include <esp_heap_caps.h>

#include <stdio.h>
#include <string.h>

#include "util/chunked.h"
#include "util/url.h"

namespace hw {
namespace {

/// Предел ожидания одной порции данных.
///
/// 20 с — как у записи образа по HTTPS и по той же причине: TLS-запись
/// приходит не мгновенно, а штатный таймаут сокета (3 с) слишком короткий и
/// выглядит как обрыв. Здесь ответ уже начался — ждать дольше незачем.
constexpr uint32_t kReadTimeoutMs = 20000;

/// Порция чтения. 4 КБ: одна TLS-запись обычно и есть 16 КБ, но `read`
/// отдаёт не больше, чем попросили, а буфер из кучи дешевле большого.
constexpr size_t kChunkBytes = 4096;

/// Приёмник раскодированных чанков: складывает полезные байты в общий буфер.
struct AppendCtx {
    char* buf;
    size_t cap;
    size_t used;
    /// Полезных байт больше, чем отведено: ответ длиннее предела.
    bool overflow;
};

void append_sink(const char* data, size_t len, void* ctx)
{
    auto* a = static_cast<AppendCtx*>(ctx);
    if (a == nullptr) return;
    if (a->used + len > a->cap) {
        a->overflow = true;
        return;
    }
    memcpy(a->buf + a->used, data, len);
    a->used += len;
}

}  // namespace

bool ReleaseClient::fetch(const char* api_url, const char* token, github::List& out, char* err, size_t err_len,
    ProgressFn on_progress, void* user)
{
    out = github::List{};
    _body_bytes = 0;
    if (err != nullptr && err_len > 0) err[0] = '\0';

    url::Parts parts;
    if (api_url == nullptr || !url::parse(api_url, parts, err, err_len)) return false;
    if (!parts.tls) {
        // Список релизов по открытому HTTP — это возможность подменить адрес
        // скачивания на любой. Отказ, а не предупреждение: образ пишется во
        // флеш, и «почти безопасно» здесь не бывает.
        if (err != nullptr && err_len > 0) snprintf(err, err_len, "список релизов только по HTTPS");
        return false;
    }

    // Буфер ответа — в PSRAM: 512 КБ внутренней RAM на плате не бывает, а
    // одновременно нужен TLS (~30 КБ). Если PSRAM не поднялась, ответ
    // всё равно нужен — тогда берём из кучи и молимся, что хватит.
    char* body = static_cast<char*>(heap_caps_malloc(kMaxBodyBytes, MALLOC_CAP_SPIRAM));
    if (body == nullptr) body = static_cast<char*>(heap_caps_malloc(kMaxBodyBytes, MALLOC_CAP_8BIT));
    if (body == nullptr) {
        if (err != nullptr && err_len > 0) snprintf(err, err_len, "не хватило памяти на список релизов");
        return false;
    }

    NetworkClientSecure tls;
    tls.setHandshakeTimeout(30);
    tls.useBuiltinCACertBundle();
    tls.setConnectionTimeout(30000);

    HTTPClient http;
    http.setConnectTimeout(30000);
    // Ответ на список релизов может идти дольше штатных 5 с: 167 КБ при
    // узком канале — это десятки секунд, и обрывать на середине незачем.
    http.setTimeout(60000);
    // GET по редиректу безопасен: метод не меняется, тело не отправляется.
    // Без этой строки `github.com/…/download/…` вернёт `302` как ошибку.
    http.setFollowRedirects(HTTPC_STRICT_FOLLOW_REDIRECTS);

    if (!http.begin(tls, parts.host, parts.port, parts.path, true)) {
        if (err != nullptr && err_len > 0) snprintf(err, err_len, "не удалось начать соединение");
        heap_caps_free(body);
        return false;
    }

    // `identity` обязателен: иначе GitHub отдаёт `gzip`, а распаковывать нечем
    // (miniz в сборке нет, и 167 КБ разжатого всё равно пришлось бы держать).
    http.addHeader("Accept-Encoding", "identity");
    http.addHeader("Accept", "application/vnd.github+json");
    http.addHeader("User-Agent", "tab5-ai-assistant");
    if (token != nullptr && token[0] != '\0') {
        char auth[128];
        snprintf(auth, sizeof(auth), "Bearer %s", token);
        http.addHeader("Authorization", auth);
    }

    const int code = http.GET();
    if (code != HTTP_CODE_OK) {
        // 403 без токена — чаще всего исчерпанный лимит (60 в час), 404 —
        // неверный адрес репозитория. Оба объясняем словами: «сервер ответил
        // 403» человеку с платой в руках ничего не говорит.
        if (code == HTTP_CODE_FORBIDDEN) {
            if (err != nullptr && err_len > 0)
                snprintf(err, err_len, "GitHub: 403 — вероятно, исчерпан лимит запросов (60 в час)");
        } else if (code == HTTP_CODE_NOT_FOUND) {
            if (err != nullptr && err_len > 0) snprintf(err, err_len, "GitHub: 404 — репозиторий не найден");
        } else if (err != nullptr && err_len > 0) {
            snprintf(err, err_len, "GitHub ответил %d", code);
        }
        http.end();
        heap_caps_free(body);
        return false;
    }

    const size_t known = http.getSize() > 0 ? static_cast<size_t>(http.getSize()) : 0;
    if (known > kMaxBodyBytes) {
        if (err != nullptr && err_len > 0)
            snprintf(
                err, err_len, "ответ больше %u КБ — поднимите предел", static_cast<unsigned>(kMaxBodyBytes / 1024));
        http.end();
        heap_caps_free(body);
        return false;
    }

    NetworkClient* stream = http.getStreamPtr();
    if (stream == nullptr) {
        if (err != nullptr && err_len > 0) snprintf(err, err_len, "GitHub не отдал данные");
        http.end();
        heap_caps_free(body);
        return false;
    }

    // GitHub отвечает `chunked` (проверено на живом API 29.11.2026: в потоке
    // лежат длины чанков, а первая попытка кончилась «ответ оборвался: 167169
    // из 0 байт» на верном ответе). Но бывает и ответ с `Content-Length` —
    // тогда в потоке чистый JSON, и декодер принял бы `[{` за длину чанка.
    // Поэтому декодируем только когда размер неизвестен.
    AppendCtx acc{body, kMaxBodyBytes, 0, false};
    http::ChunkedDecoder decoder(append_sink, &acc);
    const bool need_decode = known == 0;

    uint8_t* raw = static_cast<uint8_t*>(heap_caps_malloc(kChunkBytes, MALLOC_CAP_8BIT));
    if (raw == nullptr) {
        if (err != nullptr && err_len > 0) snprintf(err, err_len, "не хватило памяти на чтение");
        http.end();
        heap_caps_free(body);
        return false;
    }

    const unsigned long deadline = millis() + kReadTimeoutMs;
    bool failed = false;
    for (;;) {
        if (need_decode ? (decoder.done() || acc.overflow) : (known > 0 && acc.used >= known)) break;

        const int n = stream->read(raw, kChunkBytes);
        if (n > 0) {
            if (need_decode) {
                if (on_progress != nullptr) on_progress(acc.used, known, user);
                // `false` — «дальше читать незачем»: терминальный чанк либо
                // нарушенный формат; различить их можно по `done()`/`broken()`.
                if (!decoder.feed(reinterpret_cast<const char*>(raw), static_cast<size_t>(n))) break;
            } else {
                const size_t room = kMaxBodyBytes - acc.used;
                const size_t take = static_cast<size_t>(n) < room ? static_cast<size_t>(n) : room;
                memcpy(body + acc.used, raw, take);
                acc.used += take;
                if (take < static_cast<size_t>(n)) acc.overflow = true;
                if (on_progress != nullptr) on_progress(acc.used, known, user);
            }
            continue;
        }
        if (n == 0) break;
        // `-1` — «в этой TLS-записи данных нет»: ждём следующую.
        if (static_cast<long>(millis() - deadline) >= 0) {
            failed = true;
            break;
        }
        delay(2);
    }

    heap_caps_free(raw);
    http.end();

    const size_t got = acc.used;

    if (acc.overflow) {
        if (err != nullptr && err_len > 0)
            snprintf(
                err, err_len, "ответ больше %u КБ — поднимите предел", static_cast<unsigned>(kMaxBodyBytes / 1024));
        heap_caps_free(body);
        return false;
    }
    if (failed || (need_decode && decoder.broken())) {
        if (err != nullptr && err_len > 0)
            snprintf(err, err_len, "ответ оборвался: %u байт", static_cast<unsigned>(got));
        heap_caps_free(body);
        return false;
    }
    // Ответ с `Content-Length` короче заявленного — тоже обрыв, а не конец.
    if (!need_decode && known > 0 && got < known) {
        if (err != nullptr && err_len > 0)
            snprintf(err, err_len, "ответ оборвался: %u из %u байт", static_cast<unsigned>(got),
                static_cast<unsigned>(known));
        heap_caps_free(body);
        return false;
    }
    if (got == 0) {
        if (err != nullptr && err_len > 0) snprintf(err, err_len, "GitHub вернул пустой ответ");
        heap_caps_free(body);
        return false;
    }

    _body_bytes = got;
    const bool ok = github::parse(body, got, out, err, err_len);
    heap_caps_free(body);
    return ok;
}

}  // namespace hw
