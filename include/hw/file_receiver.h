#pragma once

// Приём файла на SD-карту по Serial: образ прошивки, когда карта недоступна.
//
// Зачем. `Ctrl+U` требует, чтобы `firmware.bin` уже лежал на карте, а карта —
// внутри устройства. Вынимать её ради каждого прогона приёмки значит зависеть
// от рук у платы; между тем канал Serial есть всегда. `put` заливает файл
// порциями base64 (см. `util/base64`, `util/serial_cmd`), и дальше работает
// обычный путь обновления.
//
// **Пишем в отдельный файл, а не поверх цели.** Обрыв передачи на середине
// оставил бы на карте огрызок, и следующий `ota check` сказал бы «это не
// образ» — верно, но непонятно почему. Поэтому данные идут в `<путь>.part`, а
// переименование в окончательное имя делается только после совпадения размера
// и SHA-256. На карте либо целый файл, либо ничего.
//
// **Хеш обязателен.** Без него «принял всё» означало бы только «принял столько
// байт»: одиночный сбой на длинной линии даёт файл, который не запустится, и
// искать причину придётся уже на плате, где нет ни консоли, ни отладчика.
//
// Тестами покрыт разбор и base64; здесь — файл и SHA-256, проверяется на плате.

#include <stddef.h>
#include <stdint.h>

namespace hw {

/// Итог шага приёма.
enum class PutResult : uint8_t {
    Ok,
    /// Приём не начат (нет `put begin`).
    NotStarted,
    /// Приём уже идёт — второй `begin` без `end` означал бы потерю данных.
    AlreadyStarted,
    /// Не удалось открыть файл на карте.
    OpenFailed,
    /// Запись не удалась (место кончилось, карта выпала).
    WriteFailed,
    /// Порция больше обещанного размера файла.
    TooMuch,
    /// Данные не base64.
    BadData,
    /// Размер или хеш не совпали с обещанными в `begin`.
    Mismatch,
};

/// Человеческая причина для экрана и журнала.
const char* put_error_text(PutResult r);

class FileReceiver {
public:
    /// Начать приём.
    ///
    /// @param path     путь на карте, например `/firmware.bin`
    /// @param total    ожидаемый размер в байтах (0 — недопустимо)
    /// @param sha256   ожидаемый SHA-256, 64 hex-символа
    /// @param err      буфер для причины отказа
    PutResult begin(const char* path, size_t total, const char* sha256, char* err, size_t err_len);

    /// Принять порцию base64.
    ///
    /// @param text     строка base64 (пробелы внутри допускаются)
    /// @param text_len её длина
    PutResult data(const char* text, size_t text_len, char* err, size_t err_len);

    /// Закончить: сверить размер и хеш, переименовать `.part` в окончательное
    /// имя. Только после успеха файл готов к использованию.
    PutResult end(char* err, size_t err_len);

    /// Прервать и убрать `.part`. Вызывается при смене экрана и при `begin`
    /// поверх незаконченного приёма.
    void abort();

    /// Что происходит сейчас — для журнала и подсказки при ошибке.
    bool active() const { return _active; }
    size_t received() const { return _received; }
    size_t total() const { return _total; }
    const char* path() const { return _path; }

private:
    bool _active = false;
    char _path[160] = {};
    char _part_path[176] = {};
    size_t _total = 0;
    size_t _received = 0;
    char _expected_sha[65] = {};
    void* _file = nullptr;
    void* _sha = nullptr;
};

}  // namespace hw
