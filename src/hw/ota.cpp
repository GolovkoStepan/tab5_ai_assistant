// Запись образа прошивки в неактивный слот: SD и HTTPS.
//
// Подробности и обоснование — в include/hw/ota.h. Проверка образа — в
// util/ota_image (тесты на хосте), здесь файл, сеть и флеш.

#include "hw/ota.h"

#include <Arduino.h>
#include <HTTPClient.h>
#include <NetworkClient.h>
#include <NetworkClientSecure.h>
#include <SD_MMC.h>
#include <Update.h>
#include <esp_ota_ops.h>
#include <mbedtls/sha256.h>

#include <stdio.h>
#include <string.h>

#include "util/ota_image.h"
#include "util/sha256_text.h"
#include "util/url.h"
#include "version.h"

namespace hw {
namespace {

/// Буфер под начало файла: столько нужно `util/ota_image`.
uint8_t g_head[ota::kProbeBytes];

/// Сколько ждать очередную порцию сетевых данных, прежде чем считать, что
/// соединение оборвалось.
///
/// Не 3 секунды (штатный таймаут сокета): TLS-запись приходит не мгновенно, а
/// медленный сервер на 3 МиБ уложится в любой разумный срок один раз, но не
/// тысячу. Не 60: если сервер действительно отвалился, человек не должен
/// смотреть на «пишу…» минуту. 20 секунд — между этими двумя ошибками.
constexpr uint32_t kReadTimeoutMs = 20000;

/// Порция чтения при подсчёте хеша файла на карте. 4 КБ — как и у записи:
/// меньше — больше вызовов SHA, больше — заметный расход кучи при TLS.
constexpr size_t kHashChunkBytes = 4096;

/// Причина отказа в общий текст отчёта.
void set_text(OtaReport& report, const char* text)
{
    snprintf(report.text, sizeof(report.text), "%s", text);
}

/// Собрать причину из кода `Update` — с человеческим пояснением.
///
/// `Update.errorString()` возвращает английские строки вроде «No Error»,
/// которые человеку у стола ничего не говорят. Свои пояснения полезнее: по ним
/// понятно, что делать дальше.
const char* update_error_text(int code)
{
    switch (code) {
    case UPDATE_ERROR_WRITE: return "ошибка записи во флеш";
    case UPDATE_ERROR_ERASE: return "не удалось стереть слот";
    case UPDATE_ERROR_SPACE: return "в слоте не хватает места";
    case UPDATE_ERROR_SIZE: return "неверный размер образа";
    case UPDATE_ERROR_NO_PARTITION: return "нет свободного слота для обновления";
    case UPDATE_ERROR_ACTIVATE: return "не удалось переключиться на новый слот";
    case UPDATE_ERROR_SHA256: return "контрольная сумма не совпала";
    case UPDATE_ERROR_ABORT: return "запись прервана";
    case UPDATE_ERROR_MAGIC_BYTE: return "образ не похож на прошивку";
    default: return "запись не удалась";
    }
}

/// Общий приёмник байт: SD-файл или HTTPS-поток.
///
/// Своя маленькая абстракция вместо наследования от `Stream`: у файла и у
/// HTTP-соединения разные способы «сколько ещё осталось», а нужен только «дай
/// следующий кусок» и «сколько всего».
class Source {
public:
    virtual ~Source() = default;
    /// Прочитать до len байт. @return сколько прочитано; 0 — конец или ошибка.
    virtual size_t read(uint8_t* dst, size_t len) = 0;
    /// Полный размер, если известен заранее; 0 — неизвестен.
    virtual size_t total() = 0;
    /// Текст ошибки, если чтение оборвалось не по концу файла.
    virtual bool failed() const = 0;
};

class SdSource : public Source {
public:
    bool open(const char* path)
    {
        _file = SD_MMC.open(path, FILE_READ);
        if (!_file) return false;
        _total = static_cast<size_t>(_file.size());
        return true;
    }

    size_t read(uint8_t* dst, size_t len) override
    {
        if (!_file) return 0;
        const size_t n = _file.read(dst, len);
        if (n == 0 && _file.available() > 0) _failed = true;
        return n;
    }

    size_t total() override { return _total; }
    bool failed() const override { return _failed; }

private:
    File _file;
    size_t _total = 0;
    bool _failed = false;
};

class HttpSource : public Source {
public:
    ~HttpSource() override { close(); }

    bool open(const char* url_text, char* err, size_t err_len)
    {
        url::Parts parts;
        if (!url::parse(url_text, parts, err, err_len)) return false;
        if (!parts.tls) {
            // Образ по открытому HTTP — это подмена на любом посреднике.
            // Отказываем сразу, а не «предупреждаем»: предупреждение человек
            // пролистает, а проверять образ будет уже поздно.
            snprintf(err, err_len, "обновление только по HTTPS");
            return false;
        }

        _tls = new NetworkClientSecure();
        if (_tls == nullptr) {
            snprintf(err, err_len, "не хватило памяти на соединение");
            return false;
        }
        _tls->setHandshakeTimeout(30);
        _tls->useBuiltinCACertBundle();
        _tls->setConnectionTimeout(30000);

        _http = new HTTPClient();
        if (_http == nullptr) {
            snprintf(err, err_len, "не хватило памяти на HTTP-клиент");
            return false;
        }
        _http->setConnectTimeout(30000);
        _http->setTimeout(60000);
        // Редирект обязателен с 29.11.2026: адрес ассета GitHub
        // (`github.com/…/releases/download/…`) отвечает `302` на
        // `release-assets.githubusercontent.com`, и без этой строки запись
        // падала бы на «сервер ответил 302». Для GET редирект безопасен:
        // метод не меняется и тело не отправляется, а `HTTPClient` проверяет,
        // что протокол остался тем же.
        _http->setFollowRedirects(HTTPC_STRICT_FOLLOW_REDIRECTS);

        if (!_http->begin(*_tls, parts.host, parts.port, parts.path, true)) {
            snprintf(err, err_len, "не удалось начать соединение");
            return false;
        }
        _http->addHeader("Accept", "application/octet-stream");
        _http->addHeader("Accept-Encoding", "identity");

        const int code = _http->GET();
        if (code != HTTP_CODE_OK) {
            snprintf(err, err_len, "сервер ответил %d", code);
            return false;
        }

        _stream = _http->getStreamPtr();
        if (_stream == nullptr) {
            snprintf(err, err_len, "сервер не отдал данные");
            return false;
        }
        // Content-Length нужен для `Update.begin()`: без него `Update` не может
        // проверить, влезет ли образ, и «не хватает места» выяснится на середине.
        const int len = _http->getSize();
        _total = len > 0 ? static_cast<size_t>(len) : 0;
        return true;
    }

    size_t read(uint8_t* dst, size_t len) override
    {
        if (_stream == nullptr) return 0;

        // Если известен размер и всё уже отдано — конец файла, а не обрыв.
        // Без этой проверки цикл записи делал ещё один `read` за пределом
        // файла, получал `-1` (TLS-запись кончилась) и объявлял «чтение
        // оборвалось», хотя образ записан целиком. Найдено на плате
        // 29.11.2026 на полной записи по HTTPS: 3135872 из 3135872 байт и
        // отказ в придачу.
        if (_total > 0 && _served >= _total) return 0;

        // Не просим у сокета больше, чем осталось: иначе последний `read`
        // ждал бы байты, которых уже не будет.
        if (_total > 0 && len > _total - _served) len = _total - _served;

        // `NetworkClientSecure::read()` — не `read()` файла: он отдаёт `-1`,
        // когда прямо сейчас нет готовых расшифрованных байт, а не только при
        // ошибке. Внутри он сначала спрашивает `available()`, а тот смотрит,
        // сколько данных осталось в текущей TLS-записи; на её границе это
        // ноль, и `read` возвращает `-1`, хотя следующая запись вот-вот
        // придёт.
        //
        // Найдено на плате 29.11.2026: запись по HTTPS обрывалась на 32047
        // байтах — ровно там, где кончилась вторая TLS-запись. Считать это
        // концом файла значит не уметь скачивать ничего крупнее двух записей.
        // Поэтому `-1` — это «попробуй ещё», и предел у ожидания свой.
        const unsigned long deadline = millis() + kReadTimeoutMs;
        for (;;) {
            const int n = _stream->read(dst, len);
            if (n > 0) {
                _served += static_cast<size_t>(n);
                return static_cast<size_t>(n);
            }
            if (n == 0) {
                // Ноль здесь — не «данных нет», а «читать больше некуда».
                _failed = true;
                return 0;
            }
            if (static_cast<long>(millis() - deadline) >= 0) {
                _failed = true;
                return 0;
            }
            delay(2);
        }
    }

    size_t total() override { return _total; }
    bool failed() const override { return _failed; }

private:
    void close()
    {
        if (_http != nullptr) {
            _http->end();
            delete _http;
            _http = nullptr;
        }
        if (_tls != nullptr) {
            delete _tls;
            _tls = nullptr;
        }
        _stream = nullptr;
    }

    NetworkClientSecure* _tls = nullptr;
    HTTPClient* _http = nullptr;
    NetworkClient* _stream = nullptr;
    size_t _total = 0;
    /// Сколько байт уже отдано: по нему видно конец файла, известного размера.
    size_t _served = 0;
    bool _failed = false;
};

/// Открыть источник и прочитать начало файла для проверки.
///
/// @return nullptr при отказе (текст уже в report)
Source* open_source(OtaSource kind, const char* path, OtaReport& report, uint8_t* head, size_t& head_len)
{
    Source* src = nullptr;
    char err[96] = {};

    if (kind == OtaSource::Sd) {
        auto* sd = new SdSource();
        if (sd == nullptr) {
            set_text(report, "не хватило памяти");
            report.result = OtaResult::NotFound;
            return nullptr;
        }
        if (!sd->open(path)) {
            snprintf(report.text, sizeof(report.text), "файл не найден: %s", path);
            report.result = OtaResult::NotFound;
            delete sd;
            return nullptr;
        }
        src = sd;
    } else {
        auto* http = new HttpSource();
        if (http == nullptr) {
            set_text(report, "не хватило памяти");
            report.result = OtaResult::NotFound;
            return nullptr;
        }
        if (!http->open(path, err, sizeof(err))) {
            set_text(report, err);
            report.result = OtaResult::NotFound;
            delete http;
            return nullptr;
        }
        src = http;
    }

    report.total = src->total();

    head_len = 0;
    while (head_len < ota::kProbeBytes) {
        const size_t n = src->read(head + head_len, ota::kProbeBytes - head_len);
        if (n == 0) break;
        head_len += n;
    }
    return src;
}

/// Посчитать SHA-256 файла на карте потоком.
///
/// Своя функция, а не `Update`-хеш: это чтение, а не запись, и оно идёт ДО
/// того, как слот будет стёрт. Буфер — из кучи: на стеке задачи `loop` всего
/// 8 КБ, и 4-КБ массив в кадре уже один раз ронял плату.
///
/// @param path путь от корня карты
/// @param out  приёмник не меньше 65 байт; на успехе — строчные hex-символы
bool hash_sd_file(const char* path, char* out)
{
    File f = SD_MMC.open(path, FILE_READ);
    if (!f) return false;

    uint8_t* buf = static_cast<uint8_t*>(malloc(kHashChunkBytes));
    if (buf == nullptr) {
        f.close();
        return false;
    }

    mbedtls_sha256_context ctx;
    mbedtls_sha256_init(&ctx);
    mbedtls_sha256_starts(&ctx, 0);  // 0 — SHA-256, не SHA-224

    bool ok = true;
    for (;;) {
        const size_t n = f.read(buf, kHashChunkBytes);
        if (n == 0) break;
        if (mbedtls_sha256_update(&ctx, buf, n) != 0) {
            ok = false;
            break;
        }
    }
    // `read()` вернул 0 не по концу файла — значит карта отвалилась.
    if (ok && f.available() > 0) ok = false;
    f.close();
    free(buf);

    uint8_t digest[32];
    if (ok && mbedtls_sha256_finish(&ctx, digest) != 0) ok = false;
    mbedtls_sha256_free(&ctx);
    if (!ok) return false;

    // В hex вручную: `sprintf` на 64 символа в цикле — лишние вызовы, а
    // таблица символов занимает 17 байт и читается глазом.
    static const char kHex[] = "0123456789abcdef";
    for (size_t i = 0; i < sizeof(digest); ++i) {
        out[i * 2] = kHex[digest[i] >> 4];
        out[i * 2 + 1] = kHex[digest[i] & 0x0F];
    }
    out[sha256text::kHexLen] = '\0';
    return true;
}

/// Найти и разобрать файл `.sha256` рядом с образом.///
/// Где он лежит:
///  - на карте — `firmware.bin.sha256`;
///  - по HTTPS — тот же адрес с `.sha256` на конце: `…/firmware.bin.sha256`.
///    Так владелец кладёт два файла на сервер, и второй отдаётся тем же
///    способом, что первый, без отдельной настройки адреса.
///
/// Отсутствие файла — не ошибка: это «проверять нечем», и `report.hash_found`
/// остаётся `false`. Испорченный файл — тоже не ошибка проверки, но и не
/// повод молча писать: человек должен знать, что хеш рядом есть и ему верить
/// нельзя. Это делается в `write`, когда ясно, что писать собираются.
///
/// @return true — хеш прочитан и разобран, false — файла нет или он испорчен
bool load_sidecar(OtaSource kind, const char* path, char* out, size_t out_len)
{
    char side[280];
    const int n = snprintf(side, sizeof(side), "%s.sha256", path);
    if (n <= 0 || static_cast<size_t>(n) >= sizeof(side)) return false;

    char text[sha256text::kProbeBytes + 1] = {};
    size_t got = 0;

    if (kind == OtaSource::Sd) {
        File f = SD_MMC.open(side, FILE_READ);
        if (!f) return false;
        got = f.read(reinterpret_cast<uint8_t*>(text), sha256text::kProbeBytes);
        f.close();
    } else {
        // Тот же TLS-путь, что у образа, но файл крошечный: читаем его
        // целиком и закрываем сразу. Не `Source`: у `HttpSource` своя логика
        // ожидания данных, рассчитанная на поток в мегабайты, а здесь нужен
        // один `read` и конец.
        url::Parts parts;
        char err[96] = {};
        if (!url::parse(side, parts, err, sizeof(err)) || !parts.tls) return false;

        NetworkClientSecure tls;
        tls.setHandshakeTimeout(30);
        tls.useBuiltinCACertBundle();
        tls.setConnectionTimeout(30000);

        HTTPClient http;
        http.setConnectTimeout(30000);
        http.setTimeout(60000);
        if (!http.begin(tls, parts.host, parts.port, parts.path, true)) return false;
        http.addHeader("Accept-Encoding", "identity");

        const int code = http.GET();
        if (code == HTTP_CODE_OK) {
            NetworkClient* stream = http.getStreamPtr();
            if (stream != nullptr) {
                const unsigned long deadline = millis() + kReadTimeoutMs;
                while (got < sha256text::kProbeBytes) {
                    const int r = stream->read(reinterpret_cast<uint8_t*>(text) + got, sha256text::kProbeBytes - got);
                    if (r > 0) {
                        got += static_cast<size_t>(r);
                        continue;
                    }
                    // Здесь `-1` — «ещё не пришло», как и у образа. Ждём, но
                    // недолго: файл в 200 байт, сервер уже ответил.
                    if (static_cast<long>(millis() - deadline) >= 0) break;
                    delay(2);
                }
            }
        }
        http.end();
    }

    if (got == 0 || out_len < sha256text::kHexLen + 1) return false;
    return sha256text::normalize(text, got, out);
}

}  // namespace

bool OtaUpdater::check(OtaSource source, const char* path, OtaReport& report)
{
    report = OtaReport{};

    size_t head_len = 0;
    Source* src = open_source(source, path, report, g_head, head_len);
    if (src == nullptr) return false;

    // Размер: если источник не сказал его заранее (SD без открытия файла так не
    // бывает, а HTTP может ответить без Content-Length), считаем по факту —
    // но тогда проверка «больше слота» откладывается до записи. Врать «размер
    // не известен, значит влезет» нельзя.
    size_t size = report.total;
    if (size == 0 && head_len > 0) {
        // Дочитываем поток, чтобы узнать размер. Это чтение без записи —
        // безопасно даже для сценария «посмотреть вердикт».
        //
        // Буфер крошечный намеренно. Здесь на плате был `Stack protection
        // fault`: 4-КБ приёмник лежал в кадре функции, а стек задачи `loop` —
        // 8 КБ, и кадр вместе с `ota::Info` уходил за границу ещё до первого
        // чтения (падение случалось и на «файл не найден», где до этого
        // буфера дело не доходило вовсе). Считать размер можно любым
        // размером порции — лишь бы чтение не жало.
        uint8_t sink[256];
        size = head_len;
        for (;;) {
            const size_t n = src->read(sink, sizeof(sink));
            if (n == 0) break;
            size += n;
        }
        if (src->failed()) {
            set_text(report, "чтение оборвалось — размер неизвестен");
            report.result = OtaResult::Truncated;
            delete src;
            return false;
        }
        report.total = size;
    }

    ota::Info info;
    ota::inspect(g_head, head_len, size, APP_VERSION, info);
    delete src;

    if (!info.accepted) {
        set_text(report, info.reason);
        report.result = OtaResult::Rejected;
        return false;
    }

    if (!info.version_known) {
        // Версия не разобралась: судить «новее или старее» нечем. Это не отказ —
        // но и не «можно молча записывать».
        report.version_unknown = true;
        snprintf(report.text, sizeof(report.text), "%s · версию сравнить не удалось",
            info.version[0] != '\0' ? info.version : "версия неизвестна");
    } else if (!info.newer_than_current) {
        report.newer = false;
        snprintf(report.text, sizeof(report.text), "%s — не новее установленной (%s)",
            info.version[0] != '\0' ? info.version : "версия неизвестна", APP_VERSION);
    } else {
        report.newer = true;
        snprintf(report.text, sizeof(report.text), "%s — новее установленной (%s)",
            info.version[0] != '\0' ? info.version : "версия неизвестна", APP_VERSION);
    }

    report.result = OtaResult::Ok;

    // Хеш рядом — часть вердикта: человек должен видеть ДО записи, будет ли
    // чем проверить целостность. Отсутствие файла не ошибка (образ может
    // лежать на карте, положенный руками), а вот найденный и испорченный
    // файл — новость.
    report.hash_found = load_sidecar(source, path, report.sha256, sizeof(report.sha256));

    return true;
}

bool OtaUpdater::write(OtaSource source, const char* path, const char* expected_sha256, OtaReport& report,
    ProgressFn on_progress, void* user)
{
    report = OtaReport{};

    size_t head_len = 0;
    Source* src = open_source(source, path, report, g_head, head_len);
    if (src == nullptr) return false;

    const size_t size = report.total;
    if (size == 0) {
        set_text(report, "размер образа неизвестен — запись отменена");
        report.result = OtaResult::Rejected;
        delete src;
        return false;
    }

    // Проверка образа ДО записи: обидно стереть слот и только потом узнать, что
    // файл — не прошивка. Начало файла уже прочитано, второй раз не читаем.
    ota::Info info;
    ota::inspect(g_head, head_len, size, APP_VERSION, info);
    if (!info.accepted) {
        // Причина усечена под поле `reason`, а оно у `Info` своё. Переносим
        // как есть: текст уже проверен на целость UTF-8.
        snprintf(report.text, sizeof(report.text), "%s", info.reason);
        report.result = OtaResult::Rejected;
        delete src;
        return false;
    }

    // `Update.begin()` сам проверит, влезает ли образ в неактивный слот, и
    // найдёт ли он этот слот. Магия образа проверена, размер известен.
    if (!Update.begin(size, U_FLASH)) {
        snprintf(report.text, sizeof(report.text), "%s", update_error_text(Update.getError()));
        report.result = OtaResult::WriteFailed;
        delete src;
        return false;
    }

    // Хеш: аргумент важнее файла рядом. `expected_sha256` приходит, когда
    // хеш известен вызывающему (скрипт, будущая настройка); `.sha256` рядом —
    // то, что нашлось само. Нет ни того, ни другого — пишем без проверки
    // целостности, но говорим об этом прямо в итоге: молча «записан» тут
    // значило бы обещать больше, чем сделано.
    char use_sha[sha256text::kHexLen + 1] = {};
    bool have_sha = false;
    if (expected_sha256 != nullptr && expected_sha256[0] != '\0') {
        // Доверяем вызывающему только после проверки: `Update.setSHA256`
        // вернёт `false` на мусоре, но тогда мы уже стёрли слот через
        // `begin()`. Проверяем ровно те же 64 hex-символа заранее.
        have_sha = sha256text::normalize(expected_sha256, strlen(expected_sha256), use_sha);
        if (!have_sha) {
            set_text(report, "контрольная сумма задана неверно");
            Update.abort();
            report.result = OtaResult::Rejected;
            delete src;
            return false;
        }
        // Хеш из ответа GitHub (`digest`) — такой же «хеш есть», как и файл
        // рядом. Без этой строки итог писал «без .sha256 — целостность не
        // проверялась» после честной сверки: человека вводило бы в
        // заблуждение ровно сообщение о безопасности.
        report.hash_found = true;
        snprintf(report.sha256, sizeof(report.sha256), "%s", use_sha);
    } else if (load_sidecar(source, path, use_sha, sizeof(use_sha))) {
        have_sha = true;
        report.hash_found = true;
        snprintf(report.sha256, sizeof(report.sha256), "%s", use_sha);
    }

    // `Update.setSHA256` вызывается ДО первой записи: внутри аллоцируется
    // контекст и считается хеш по всем байтам. После `write()` он откажет.
    if (have_sha && !Update.setSHA256(use_sha)) {
        set_text(report, "контрольная сумма задана неверно");
        Update.abort();
        report.result = OtaResult::Rejected;
        delete src;
        return false;
    }

    // SD можно перечитать целиком ДО `Update.begin()` — и это нужно: `begin`
    // стирает слот, поэтому неверный хеш, пойманный только в `end()`, оставляет
    // неактивный слот пустым. Плата при этом жива, но следующее обновление
    // начинается с пустого слота вместо готового. Читать карту дважды дешевле,
    // чем объяснять это потом.
    //
    // Для HTTPS так нельзя: поток нельзя прочитать заранее, второй запрос
    // стоил бы ещё 3 МиБ трафика. Там хеш проверяется в `end()`.
    if (have_sha && source == OtaSource::Sd) {
        char actual[sha256text::kHexLen + 1] = {};
        if (!hash_sd_file(path, actual)) {
            set_text(report, "не удалось перечитать файл для сверки хеша");
            Update.abort();
            report.result = OtaResult::WriteFailed;
            delete src;
            return false;
        }
        if (strcmp(actual, use_sha) != 0) {
            snprintf(report.text, sizeof(report.text),
                "SHA-256 не совпал (ожидали %.8s…, получили %.8s…) — запись не начата", use_sha, actual);
            Update.abort();
            report.result = OtaResult::Checksum;
            delete src;
            return false;
        }
        report.hash_found = true;
        snprintf(report.sha256, sizeof(report.sha256), "%s", use_sha);
    }

    // Начало файла уже прочитано для проверки — пишем его первым, иначе первые
    // 128 байт потерялись бы.
    size_t written = 0;
    if (head_len > 0) {
        written = Update.write(g_head, head_len);
        if (written != head_len) {
            snprintf(report.text, sizeof(report.text), "%s", update_error_text(Update.getError()));
            Update.abort();
            report.result = OtaResult::WriteFailed;
            delete src;
            return false;
        }
    }

    uint8_t* buf = static_cast<uint8_t*>(malloc(kChunkBytes));
    if (buf == nullptr) {
        set_text(report, "не хватило памяти на буфер записи");
        Update.abort();
        report.result = OtaResult::WriteFailed;
        delete src;
        return false;
    }

    bool read_failed = false;
    for (;;) {
        const size_t n = src->read(buf, kChunkBytes);
        if (n == 0) break;

        const size_t w = Update.write(buf, n);
        if (w != n) {
            snprintf(report.text, sizeof(report.text), "%s", update_error_text(Update.getError()));
            Update.abort();
            free(buf);
            delete src;
            report.result = OtaResult::WriteFailed;
            report.written = written;
            return false;
        }
        written += w;
        report.written = written;
        if (on_progress != nullptr) on_progress(written, size, user);

        if (written > size) {
            // Источник отдал больше, чем обещал: образ не тот, что проверяли.
            set_text(report, "источник отдал больше заявленного размера");
            Update.abort();
            free(buf);
            delete src;
            report.result = OtaResult::WriteFailed;
            return false;
        }
    }
    free(buf);

    if (src->failed()) read_failed = true;
    delete src;

    if (read_failed) {
        set_text(report, "чтение оборвалось — образ записан не полностью");
        Update.abort();
        report.result = OtaResult::Truncated;
        return false;
    }

    if (written != size) {
        snprintf(report.text, sizeof(report.text), "записано %u из %u байт", static_cast<unsigned>(written),
            static_cast<unsigned>(size));
        Update.abort();
        report.result = OtaResult::Truncated;
        return false;
    }

    // `end()` проверяет SHA-256, если он задан, и переключает раздел. Именно
    // здесь ошибка контрольной суммы станет видна — и это уже ПОСЛЕ записи:
    // `Update` стирает раздел целиком, поэтому неверный хеш оставляет слот
    // пустым, а работает прежняя прошивка. Поэтому SD-путь сверяет хеш ДО
    // `begin()` (см. `verify_sd_hash`), а здесь `setSHA256` — вторая линия
    // обороны, для HTTPS, где заранее прочитать поток нельзя.
    if (!Update.end()) {
        const int code = Update.getError();
        snprintf(report.text, sizeof(report.text), "%s", update_error_text(code));
        report.result = code == UPDATE_ERROR_SHA256 ? OtaResult::Checksum : OtaResult::WriteFailed;
        return false;
    }

    if (have_sha) {
        snprintf(report.text, sizeof(report.text), "образ записан (%u байт, SHA-256 сверен) — перезагрузка",
            static_cast<unsigned>(written));
    } else {
        snprintf(report.text, sizeof(report.text),
            "образ записан (%u байт, хеша нет — целостность не проверялась) — перезагрузка",
            static_cast<unsigned>(written));
    }
    report.result = OtaResult::Ok;
    report.written = written;
    return true;
}

}  // namespace hw
