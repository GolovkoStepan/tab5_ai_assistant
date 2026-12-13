#pragma once

// Клиент распознавания и синтеза речи (v2.0.0).
//
// Зачем отдельный класс, а не `hw::ApiClient`. Тот умеет одно: потоковый SSE с
// текстом. Голос — это два совсем других обмена:
//
//   * распознавание: POST с JSON и base64 внутри, ответ — один JSON;
//   * синтез: POST с JSON, ответ — сырые байты звука, до нескольких мегабайт.
//
// Общего у них только адрес и ключ. Свести это в один класс значило бы
// добавить в `ApiClient` два режима, ничего не вынеся из его SSE-логики.
//
// Асинхронность устроена так же, как в `ApiClient`: start() только проверяет
// аргументы и собирает тело, а подключается и читает tick(). Экран не замирает,
// Esc работает. Одна оговорка: TLS-рукопожатие и отправка запроса выполняются
// внутри tick() и занимают секунды — так же, как в `ApiClient`.
//
// Где что лежит:
//   * тело запроса (base64 записи или текст для синтеза) — в PSRAM;
//   * ответ синтеза пишется сразу в буфер `hw::AudioOut`, а не в свой:
//     копия на 2.8 МБ рядом с самим звуком не нужна;
//   * ответ распознавания — в свой буфер в PSRAM: там JSON, а не звук.
//
// Разбор форматов — в util/stt_json, util/tts_request и util/wav. Здесь только
// сокет и HTTP.

#include <stddef.h>
#include <stdint.h>

#include "util/stt_json.h"
#include "util/tts_request.h"

// Сетевые типы Arduino скрыты за указателями: тот же приём, что в
// hw/api_client.h, — иначе каждый экран тянул бы заголовки Arduino.
class NetworkClient;
class NetworkClientSecure;
class HTTPClient;

namespace http {
class ChunkedDecoder;
}

namespace hw {

class SpeechClient {
public:
    /// Что делает клиент.
    enum class Task : uint8_t {
        None,
        Stt,  ///< распознавание
        Tts,  ///< синтез
    };

    enum class State : uint8_t {
        Idle,
        Connecting,  ///< TLS, отправка тела, ожидание ответа
        Receiving,   ///< читаем тело ответа порциями
        Done,
        Failed,
    };

    /// Сколько байт отводим под тело ответа распознавания.
    ///
    /// Ответ — один JSON на пару сотен байт. 16 КБ — предел с запасом на
    /// длинную фразу (текст до 2 КБ) и на служебные поля.
    static constexpr size_t kSttResponseCap = 16 * 1024;

    /// Буфер под распознанный текст. Фраза на 20 секунд — это около 2 КБ
    /// текста, а поле ввода всё равно короче.
    static constexpr size_t kSttTextCap = 2048;

    /// Начать распознавание.
    ///
    /// @param base_url адрес API из настроек (`https://routerai.ru/api/v1`)
    /// @param api_key  ключ из NVS
    /// @param model    модель распознавания
    /// @param language код языка или nullptr — автоопределение
    /// @param wav      готовый WAV (заголовок + PCM), util/wav
    /// @param wav_len  его длина
    /// @param err      буфер для причины отказа
    bool start_stt(const char* base_url, const char* api_key, const char* model, const char* language,
        const uint8_t* wav, size_t wav_len, char* err, size_t err_len);

    /// Начать синтез.
    ///
    /// @param out     приёмник звука (буфер hw::AudioOut)
    /// @param out_cap его размер в байтах
    bool start_tts(const char* base_url, const char* api_key, const char* model, const char* voice, const char* text,
        size_t text_len, tts::Format format, uint8_t* out, size_t out_cap, char* err, size_t err_len);

    /// Продвинуть обмен. Вызывать в цикле, пока state() не Idle/Done/Failed.
    void tick();

    /// Прервать обмен и освободить соединение. Записанное не играется:
    /// экран сбрасывает индикатор.
    void cancel();

    Task task() const { return _task; }
    State state() const { return _state; }
    bool busy() const { return _state == State::Connecting || _state == State::Receiving; }
    const char* error() const { return _error; }

    /// Результат распознавания (действителен после Done и task() == Stt).
    const stt::Result& stt_result() const { return _stt; }

    /// Результат синтеза: сколько байт звука пришло и с какими параметрами.
    size_t audio_bytes() const { return _audio_bytes; }
    uint32_t audio_rate() const { return _audio_rate; }
    uint8_t audio_channels() const { return _audio_channels; }

    /// Ответ синтеза не поместился в буфер целиком: играем то, что влезло.
    bool truncated() const { return _truncated; }

    /// Сколько байт тела ответа уже прочитано (для индикатора).
    size_t received() const { return _received; }

    /// Освободить буферы. Вызывается перед выключением.
    void release();

private:
    /// Освободить соединение, буфер запроса и декодер.
    void teardown();
    void fail(const char* message);
    void finish(State state);
    /// Разобрать адрес и скопировать ключ. Общая часть обеих задач.
    bool prepare(const char* base_url, const char* api_key, const char* endpoint, char* err, size_t err_len);
    /// Подключиться и отправить запрос.
    void begin_connect();
    /// Прочитать то, что уже пришло, и проверить, не кончился ли ответ.
    void read_some();
    /// Ответ получен целиком: разобрать его по задаче.
    void complete();
    /// Дописать раскодированные байты в приёмник.
    void append_body(const char* data, size_t len);
    /// Приёмник для декодера чанков: `http::Sink` без знания о классе.
    static void sink_adapter(const char* data, size_t len, void* ctx);

    Task _task{Task::None};
    State _state{State::Idle};
    char _error[176]{};

    NetworkClientSecure* _tls_client{nullptr};
    NetworkClient* _plain_client{nullptr};
    HTTPClient* _http{nullptr};
    /// Декодер чанков живёт весь обмен: он запоминает, на каком месте чанка
    /// остановился прошлый вызов read(). Пересозданный на каждый вызов, он
    // принял бы середину чанка за его длину.
    http::ChunkedDecoder* _decoder{nullptr};

    /// Тело запроса в PSRAM: base64 записи — сотни килобайт.
    char* _body{nullptr};
    size_t _body_len{0};

    /// Куда писать ответ: свой буфер распознавания или буфер звука.
    uint8_t* _target{nullptr};
    size_t _target_cap{0};
    size_t _received{0};
    /// Тело ответа не влезло в приёмник: обрыв, а не «и так сойдёт».
    bool _overflow{false};
    /// Звук синтеза не влез в буфер целиком: разговор длиннее минуты. Хвост
    /// отброшен, но пришедшее играем — потерять всю фразу из-за последних
    /// секунд хуже, чем оборвать её на полуслове.
    bool _truncated{false};

    /// Результат синтеза.
    size_t _audio_bytes{0};
    uint32_t _audio_rate{0};
    uint8_t _audio_channels{1};
    /// Ответ синтеза обещан как WAV — значит с него надо срезать заголовок.
    bool _has_wav_header{false};

    /// Буфер ответа распознавания. Свой, потому что там JSON, а не звук.
    char* _stt_buf{nullptr};
    char _stt_text[kSttTextCap]{};
    stt::Result _stt{};

    /// Копия адреса и ключа: должны жить, пока идёт запрос.
    char _host[128]{};
    char _path[224]{};
    uint16_t _port{443};
    bool _tls{true};
    char _api_key[208]{};

    /// Ответ приходит `chunked` без `Content-Length` — обычный случай.
    bool _chunked{false};

    /// Первая порция звука уже отмечена в журнале (см. read_some).
    bool _first_audio_logged{false};

    char _read_buf[1024]{};

    unsigned long _started_ms{0};
    unsigned long _deadline_ms{0};
    unsigned long _last_byte_ms{0};
};

}  // namespace hw
