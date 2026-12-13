// Клиент распознавания и синтеза речи. Подробности — include/hw/speech_client.h.

#include "hw/speech_client.h"

#include <Arduino.h>
#include <HTTPClient.h>
#include <NetworkClient.h>
#include <NetworkClientSecure.h>
#include <esp_heap_caps.h>

#include <stdio.h>
#include <string.h>

#include "util/api_json.h"
#include "util/base64.h"
#include "util/chunked.h"
#include "util/stt_hallucination.h"
#include "util/url.h"
#include "util/wav.h"

namespace hw {
namespace {

/// Таймаут на подключение и TLS-рукопожатие.
constexpr uint32_t kConnectTimeoutMs = 30000;

/// Сколько ждём «тишины» в потоке.
///
/// Распознавание отвечает за ~1.7 с (живой замер 12.12.2026), синтез начинает
/// отдавать байты через ~2 с. 30 секунд — предел, за которым считаем, что
/// сервер не отвечает.
constexpr uint32_t kIdleTimeoutMs = 30000;

/// Предельная длительность одного обмена целиком.
///
/// Синтез длинного ответа отдаёт до 2.8 МБ; на узком канале это десятки
/// секунд. 180 с — потолок, после которого обрываем: ждать дольше человек не
/// станет.
constexpr uint32_t kTotalTimeoutMs = 180000;

/// Буфер тела ошибки: сотни байт, а причина важна целиком.
constexpr size_t kMaxErrorBody = 384;

/// Разобрать `audio/pcm;rate=24000;channels=1`.
///
/// Ответ синтеза в `pcm` приходит с таким типом (живой замер 12.12.2026).
/// Частоту и число каналов надо взять здесь: без них «моно 24 кГц» — догадка,
/// а при другой модели и голосе она разваливается.
void parse_audio_type(const char* type, uint32_t* rate, uint8_t* channels)
{
    if (type == nullptr) return;
    if (const char* p = strstr(type, "rate="); p != nullptr) {
        const unsigned long v = strtoul(p + 5, nullptr, 10);
        if (v >= 8000 && v <= 192000) *rate = static_cast<uint32_t>(v);
    }
    if (const char* p = strstr(type, "channels="); p != nullptr) {
        const unsigned long v = strtoul(p + 9, nullptr, 10);
        if (v == 1 || v == 2) *channels = static_cast<uint8_t>(v);
    }
}

}  // namespace

void SpeechClient::release()
{
    teardown();
    if (_stt_buf != nullptr) {
        heap_caps_free(_stt_buf);
        _stt_buf = nullptr;
    }
    _task = Task::None;
    _state = State::Idle;
}

void SpeechClient::teardown()
{
    if (_http != nullptr) {
        _http->end();
        delete _http;
        _http = nullptr;
    }
    // Раздельные указатели: у NetworkClient деструктор не виртуальный, и
    // удаление TLS-объекта через базовый указатель утекло бы контекстом
    // (см. hw/api_client.cpp).
    if (_tls_client != nullptr) {
        _tls_client->stop();
        delete _tls_client;
        _tls_client = nullptr;
    }
    if (_plain_client != nullptr) {
        _plain_client->stop();
        delete _plain_client;
        _plain_client = nullptr;
    }
    if (_decoder != nullptr) {
        delete _decoder;
        _decoder = nullptr;
    }
    if (_body != nullptr) {
        heap_caps_free(_body);
        _body = nullptr;
    }
    _body_len = 0;
    _chunked = false;
}

void SpeechClient::fail(const char* message)
{
    teardown();
    snprintf(_error, sizeof(_error), "%s", message != nullptr ? message : "ошибка");
    _state = State::Failed;
    Serial.printf("Голос: ошибка — %s\n", _error);
}

void SpeechClient::finish(State state)
{
    teardown();
    _state = state;
}

bool SpeechClient::prepare(const char* base_url, const char* api_key, const char* endpoint, char* err, size_t err_len)
{
    url::Parts parts;
    if (!url::parse(base_url, parts, err, err_len)) {
        teardown();
        _state = State::Idle;
        _task = Task::None;
        return false;
    }
    if (!url::append_path(parts, endpoint)) {
        if (err != nullptr && err_len > 0) snprintf(err, err_len, "%s", "адрес API слишком длинный");
        teardown();
        _state = State::Idle;
        _task = Task::None;
        return false;
    }
    if (api_key == nullptr || api_key[0] == '\0') {
        if (err != nullptr && err_len > 0) snprintf(err, err_len, "%s", "не задан ключ API");
        teardown();
        _state = State::Idle;
        _task = Task::None;
        return false;
    }
    snprintf(_host, sizeof(_host), "%s", parts.host);
    snprintf(_path, sizeof(_path), "%s", parts.path);
    _port = parts.port;
    _tls = parts.tls;
    snprintf(_api_key, sizeof(_api_key), "%s", api_key);
    return true;
}

bool SpeechClient::start_stt(const char* base_url, const char* api_key, const char* model, const char* language,
    const uint8_t* wav_data, size_t wav_len, char* err, size_t err_len)
{
    if (err != nullptr && err_len > 0) err[0] = '\0';
    if (busy()) {
        if (err != nullptr && err_len > 0) snprintf(err, err_len, "%s", "предыдущий обмен ещё идёт");
        return false;
    }
    if (wav_data == nullptr || wav_len < wav::kHeaderBytes) {
        if (err != nullptr && err_len > 0) snprintf(err, err_len, "%s", "пустая запись");
        return false;
    }
    if (model == nullptr || model[0] == '\0') {
        if (err != nullptr && err_len > 0) snprintf(err, err_len, "%s", "не задана модель распознавания");
        return false;
    }

    // Ответ распознавания — свой буфер в PSRAM: туда пишется JSON.
    if (_stt_buf == nullptr) {
        _stt_buf = static_cast<char*>(heap_caps_malloc(kSttResponseCap, MALLOC_CAP_SPIRAM));
        if (_stt_buf == nullptr) _stt_buf = static_cast<char*>(malloc(kSttResponseCap));
        if (_stt_buf == nullptr) {
            if (err != nullptr && err_len > 0) snprintf(err, err_len, "%s", "не хватило памяти под ответ");
            return false;
        }
    }

    // --- base64 записи ----------------------------------------------------
    //
    // Отдельный буфер: строить JSON сразу вокруг base64 неудобно (нужна длина
    // заранее), а 853 КБ в PSRAM есть. Порядок — base64, потом тело, и
    // промежуточную копию освобождаем: тело почти такого же размера.
    const size_t b64_cap = b64::encoded_len(wav_len) + 1;
    char* b64_buf = static_cast<char*>(heap_caps_malloc(b64_cap, MALLOC_CAP_SPIRAM));
    if (b64_buf == nullptr) {
        if (err != nullptr && err_len > 0) snprintf(err, err_len, "%s", "не хватило PSRAM под base64 записи");
        return false;
    }
    size_t b64_len = 0;
    if (!b64::encode(wav_data, wav_len, b64_buf, b64_cap, &b64_len)) {
        heap_caps_free(b64_buf);
        if (err != nullptr && err_len > 0) snprintf(err, err_len, "%s", "запись не закодировалась");
        return false;
    }

    const size_t body_cap = stt::request_bytes(model, language, b64_len) + 1;
    char* body = static_cast<char*>(heap_caps_malloc(body_cap, MALLOC_CAP_SPIRAM));
    if (body == nullptr) {
        heap_caps_free(b64_buf);
        if (err != nullptr && err_len > 0) snprintf(err, err_len, "%s", "не хватило PSRAM под запрос");
        return false;
    }
    const size_t body_len = stt::build_request(model, language, b64_buf, b64_len, body, body_cap);
    heap_caps_free(b64_buf);
    if (body_len == 0) {
        heap_caps_free(body);
        if (err != nullptr && err_len > 0) snprintf(err, err_len, "%s", "запрос распознавания не собрался");
        return false;
    }

    _task = Task::Stt;
    _state = State::Connecting;
    _error[0] = '\0';
    _stt = stt::Result{};
    _stt_text[0] = '\0';
    _received = 0;
    _overflow = false;
    _truncated = false;
    _audio_bytes = 0;
    _has_wav_header = false;
    _target = reinterpret_cast<uint8_t*>(_stt_buf);
    _target_cap = kSttResponseCap - 1;  // под завершающий ноль
    _body = body;
    _body_len = body_len;

    return prepare(base_url, api_key, "/audio/transcriptions", err, err_len);
}

bool SpeechClient::start_tts(const char* base_url, const char* api_key, const char* model, const char* voice,
    const char* text, size_t text_len, tts::Format format, uint8_t* out, size_t out_cap, char* err, size_t err_len)
{
    if (err != nullptr && err_len > 0) err[0] = '\0';
    if (busy()) {
        if (err != nullptr && err_len > 0) snprintf(err, err_len, "%s", "предыдущий обмен ещё идёт");
        return false;
    }
    if (out == nullptr || out_cap < 1024) {
        if (err != nullptr && err_len > 0) snprintf(err, err_len, "%s", "нет буфера под звук");
        return false;
    }
    if (text == nullptr || text_len == 0) {
        if (err != nullptr && err_len > 0) snprintf(err, err_len, "%s", "нечего произносить");
        return false;
    }
    if (model == nullptr || model[0] == '\0') {
        if (err != nullptr && err_len > 0) snprintf(err, err_len, "%s", "не задана модель синтеза");
        return false;
    }

    const size_t body_cap = tts::request_bytes(text_len) + 1;
    char* body = static_cast<char*>(heap_caps_malloc(body_cap, MALLOC_CAP_SPIRAM));
    if (body == nullptr) {
        if (err != nullptr && err_len > 0) snprintf(err, err_len, "%s", "не хватило PSRAM под запрос синтеза");
        return false;
    }
    const size_t body_len = tts::build_request(model, voice, text, format, body, body_cap);
    if (body_len == 0) {
        heap_caps_free(body);
        if (err != nullptr && err_len > 0) snprintf(err, err_len, "%s", "запрос синтеза не собрался");
        return false;
    }

    _task = Task::Tts;
    _state = State::Connecting;
    _error[0] = '\0';
    _received = 0;
    _overflow = false;
    _truncated = false;
    _audio_bytes = 0;
    _audio_rate = 0;
    _audio_channels = 1;
    _has_wav_header = format == tts::Format::Wav;
    _target = out;
    _target_cap = out_cap;
    _body = body;
    _body_len = body_len;

    return prepare(base_url, api_key, "/audio/speech", err, err_len);
}

void SpeechClient::tick()
{
    switch (_state) {
    case State::Idle:
    case State::Done:
    case State::Failed: return;
    case State::Connecting: begin_connect(); return;
    case State::Receiving: read_some(); return;
    }
}

void SpeechClient::begin_connect()
{
    _started_ms = millis();
    _last_byte_ms = millis();
    _first_audio_logged = false;

    if (_tls) {
        _tls_client = new NetworkClientSecure();
        if (_tls_client == nullptr) {
            fail("не хватило памяти на соединение");
            return;
        }
        // Проверяем сертификат по встроенному набору корневых CA. Без проверки
        // посредник читал бы и ключ API, и запись голоса.
        _tls_client->setHandshakeTimeout(kConnectTimeoutMs / 1000);
        _tls_client->useBuiltinCACertBundle();
        _tls_client->setConnectionTimeout(kConnectTimeoutMs);
    } else {
        _plain_client = new NetworkClient();
        if (_plain_client == nullptr) {
            fail("не хватило памяти на соединение");
            return;
        }
        _plain_client->setConnectionTimeout(kConnectTimeoutMs);
    }

    _http = new HTTPClient();
    if (_http == nullptr) {
        fail("не хватило памяти на HTTP-клиент");
        return;
    }
    _http->setConnectTimeout(static_cast<int32_t>(kConnectTimeoutMs));
    // Миллисекунды, а не секунды (см. комментарий в hw/api_client.cpp): ошибка
    // в 1000 раз рвёт запрос на чтении статуса.
    _http->setTimeout(static_cast<uint16_t>(kIdleTimeoutMs));

    static const char* kCollected[] = {"Transfer-Encoding", "Content-Type", "Content-Length"};
    _http->collectHeaders(kCollected, 3);

    NetworkClient* client = _tls ? static_cast<NetworkClient*>(_tls_client) : _plain_client;
    if (!_http->begin(*client, _host, _port, _path, _tls)) {
        fail("не удалось начать соединение");
        return;
    }

    _http->addHeader("Content-Type", "application/json");
    _http->addHeader("Authorization", String("Bearer ") + _api_key);
    // `identity` обязателен: сжатый звук распаковывать нечем.
    _http->addHeader("Accept-Encoding", "identity");
    // Приём звука, а не JSON: без явного Accept сервер может ответить
    // JSON-ошибкой с кодом 200, и она попала бы в динамик.
    _http->addHeader("Accept", _task == Task::Tts ? "audio/pcm, audio/wav, */*" : "application/json");

    const int code = _http->POST(reinterpret_cast<uint8_t*>(_body), _body_len);
    if (code <= 0) {
        char text[160];
        snprintf(text, sizeof(text), "сеть: %s", _http->errorToString(code).c_str());
        fail(text);
        return;
    }

    if (code >= 400) {
        // Тело ошибки маленькое и приходит с Content-Length — getString()
        // разбирает и его, и chunked.
        const String error_body = _http->getString();
        char body[kMaxErrorBody + 1];
        size_t n = error_body.length();
        if (n > kMaxErrorBody) n = kMaxErrorBody;
        if (n > 0) memcpy(body, error_body.c_str(), n);
        body[n] = '\0';

        char text[176];
        api::parse_error(body, n, code, text, sizeof(text));
        fail(text);
        return;
    }

    const String transfer_encoding = _http->header("Transfer-Encoding");
    _chunked = transfer_encoding.indexOf("chunked") >= 0;
    if (_chunked) {
        _decoder = new http::ChunkedDecoder(&SpeechClient::sink_adapter, this);
        if (_decoder == nullptr) {
            fail("не хватило памяти на разбор ответа");
            return;
        }
    }

    if (_task == Task::Tts) {
        parse_audio_type(_http->header("Content-Type").c_str(), &_audio_rate, &_audio_channels);
    }

    _state = State::Receiving;
    _last_byte_ms = millis();
}

void SpeechClient::sink_adapter(const char* data, size_t len, void* ctx)
{
    static_cast<SpeechClient*>(ctx)->append_body(data, len);
}

void SpeechClient::append_body(const char* data, size_t len)
{
    if (_target == nullptr) return;
    const size_t room = _target_cap > _received ? _target_cap - _received : 0;
    if (len > room) {
        if (_task == Task::Tts) {
            // Звук длиннее буфера: минута при 24 кГц — это уже предел. Хвост
            // отбрасываем, но принятое играем: терять всю фразу из-за
            // последних секунд незачем, а оговорка попадёт в статус.
            _truncated = true;
            if (room > 0) {
                memcpy(_target + _received, data, room);
                _received += room;
            }
            return;
        }
        _overflow = true;
        // Сверх приёмника не пишем: обрезанный JSON разбирать нельзя.
        return;
    }
    memcpy(_target + _received, data, len);
    _received += len;
}

void SpeechClient::read_some()
{
    NetworkClient* stream = _http != nullptr ? _http->getStreamPtr() : nullptr;
    if (stream == nullptr) {
        fail("сервер не отдал данные");
        return;
    }

    const size_t known = _http->getSize() > 0 ? static_cast<size_t>(_http->getSize()) : 0;
    bool got_data = false;
    while (stream->available() > 0) {
        const int n = stream->read(reinterpret_cast<uint8_t*>(_read_buf), sizeof(_read_buf));
        if (n <= 0) break;
        // Первая порция звука — в журнал со временем от начала запроса. Ею
        // меряется, сколько ждёт человек до первых байт: если сервер отдаёт
        // звук потоком, это время много меньше полной длительности синтеза, и
        // значит можно начать игру раньше (Р-075). Без числа это гадание.
        if (_task == Task::Tts && !_first_audio_logged) {
            _first_audio_logged = true;
            Serial.printf(
                "Голос: первые %d байт звука через %lu мс\n", n, static_cast<unsigned long>(millis() - _started_ms));
        }
        got_data = true;
        _last_byte_ms = millis();
        if (_chunked && _decoder != nullptr) {
            _decoder->feed(_read_buf, static_cast<size_t>(n));
        } else {
            append_body(_read_buf, static_cast<size_t>(n));
        }
    }

    if (_overflow) {
        fail(_task == Task::Tts ? "ответ синтеза больше буфера" : "ответ распознавания больше буфера");
        return;
    }

    if (_truncated) {
        // Буфер звука заполнен: дальше читать нечего, хвост всё равно некуда
        // положить. Заканчиваем, не дожидаясь конца потока.
        complete();
        return;
    }

    // Признак конца: чанки завершились (терминальный чанк) или пришло
    // известное число байт. При `chunked` `known` обычно 0.
    bool complete_now = false;
    if (_chunked && _decoder != nullptr) {
        if (_decoder->done()) {
            complete_now = true;
        } else if (_decoder->broken()) {
            char text[128];
            snprintf(text, sizeof(text), "ответ оборвался: %u байт", static_cast<unsigned>(_received));
            fail(text);
            return;
        }
    } else if (known > 0 && _received >= known) {
        complete_now = true;
    }

    if (!complete_now && !got_data && !stream->connected() && !_chunked) {
        // Соединение закрылось без известной длины: ответ и есть всё, что
        // пришло. Для распознавания это нормально, для синтеза — тоже, если
        // байт достаточно.
        complete_now = known == 0;
    }

    if (complete_now) {
        complete();
        return;
    }

    const unsigned long now = millis();
    if (now - _last_byte_ms > kIdleTimeoutMs) {
        char text[128];
        snprintf(text, sizeof(text), "ответ оборвался: %u байт", static_cast<unsigned>(_received));
        fail(text);
        return;
    }
    if (now - _started_ms > kTotalTimeoutMs) {
        fail("ответ не уложился в три минуты");
    }
}

void SpeechClient::complete()
{
    if (_task == Task::Tts) {
        if (_received == 0) {
            fail("сервер не отдал звук");
            return;
        }
        size_t bytes = _received;

        if (_has_wav_header) {
            // Заголовок формально неверный (длины 0x7FFFFFFF), поэтому частоту и
            // каналы берём из `fmt`, а длину — по факту пришедших байт. Затем
            // сдвигаем звук в начало буфера: playRaw() играет сырой PCM без
            // разбора заголовка.
            wav::Info info;
            if (!wav::parse(_target, bytes, info)) {
                if (_truncated) {
                    // Буфер кончился раньше, чем пришёл весь заголовок: играем
                    // как сырой PCM — это лучше, чем молчание после платного
                    // синтеза.
                    _audio_rate = 0;
                    _has_wav_header = false;
                } else {
                    fail("ответ синтеза не разобрался как WAV");
                    return;
                }
            }
            if (_has_wav_header) {
                _audio_rate = info.sample_rate;
                _audio_channels = info.channels;
                if (info.data_offset >= bytes) {
                    fail("в ответе синтеза нет звука");
                    return;
                }
                const size_t data_len = bytes - info.data_offset;
                const size_t aligned = data_len & ~static_cast<size_t>(1);
                if (info.data_offset > 0 && aligned > 0) {
                    memmove(_target, _target + info.data_offset, aligned);
                }
                bytes = aligned;
            } else {
                bytes &= ~static_cast<size_t>(1);
            }
        } else {
            // Сырой PCM: нечётный хвост отбрасываем.
            bytes &= ~static_cast<size_t>(1);
        }

        if (bytes < sizeof(int16_t)) {
            fail("звук синтеза пуст");
            return;
        }
        if (_audio_rate == 0) _audio_rate = 24000;
        _audio_bytes = bytes;
        Serial.printf("Голос: синтез %u байт, %lu Гц, %s\n", static_cast<unsigned>(_audio_bytes),
            static_cast<unsigned long>(_audio_rate), _audio_channels == 2 ? "стерео" : "моно");
        finish(State::Done);
        return;
    }

    // --- Распознавание ---------------------------------------------------
    if (_received == 0) {
        fail("распознавание вернуло пустой ответ");
        return;
    }
    _stt_buf[_received] = '\0';

    char err[160];
    if (!stt::parse_response(_stt_buf, _received, _stt_text, sizeof(_stt_text), _stt, err, sizeof(err))) {
        fail(err);
        return;
    }

    // Галлюцинации на тишине: Whisper обучен на субтитрах к фильмам и на паузах
    // «вспоминает» титры — «Продолжение следует…», «Субтитры сделал DimaTorzok»
    // (живая жалоба владельца 13.12.2026). Тишину по краям записи снимает
    // `hw::AudioIn::trim_silence`, но запас вокруг речи остаётся, и модель
    // иногда дописывает пометку к настоящему тексту. Чистка здесь, а не в
    // экране: так она действует на всех путях — `Ctrl+E`, `stt` по Serial,
    // будущую автоотправку.
    if (_stt.text != nullptr && _stt.text_len > 0) {
        const size_t before = _stt.text_len;
        _stt.text_len = stthalluc::clean(_stt.text, _stt.text_len);
        if (_stt.text_len != before) {
            Serial.printf("Голос: убрал пометку из субтитров, было %u байт, стало %u\n", static_cast<unsigned>(before),
                static_cast<unsigned>(_stt.text_len));
        }
    }

    Serial.printf("Голос: распознано %u байт текста, %.1f с, %.4f руб.\n", static_cast<unsigned>(_stt.text_len),
        static_cast<double>(_stt.seconds), static_cast<double>(_stt.cost));
    finish(State::Done);
}

void SpeechClient::cancel()
{
    if (!busy()) return;
    teardown();
    _state = State::Idle;
    _task = Task::None;
}

}  // namespace hw
