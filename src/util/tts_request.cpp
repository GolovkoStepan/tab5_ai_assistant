// Синтез речи: тело запроса. См. include/util/tts_request.h.

#include <stdio.h>
#include <string.h>

#include "util/tts_request.h"

namespace tts {
namespace {

/// Собрать `"…{{text}}…"` с экранированием прямо в приёмник.
///
/// Экранирование встроено в запись, а не идёт через промежуточный буфер:
/// ответ модели — до 12 КБ, и его экранированная копия заняла бы до 72 КБ.
/// Держать такую копию на стеке задачи интерфейса нельзя, а выделять её в
/// куче ради одной строки — лишняя зависимость от памяти.
///
/// Заодно это единственное место, где текст попадает в JSON: забыть здесь
/// экранирование кавычки — значит получить тело, которое сервер отвергнет.
class Writer {
public:
    Writer(char* out, size_t cap) : _out(out), _cap(cap) {}

    void raw(const char* s, size_t n)
    {
        if (_ok && _used + n < _cap) {
            memcpy(_out + _used, s, n);
            _used += n;
        } else {
            _ok = false;
        }
    }

    void raw(const char* s) { raw(s, strlen(s)); }

    void ch(char c)
    {
        if (_ok && _used + 1 < _cap) {
            _out[_used++] = c;
        } else {
            _ok = false;
        }
    }

    /// Строка JSON: кавычки по краям, спецсимволы экранированы.
    void quoted(const char* s)
    {
        ch('"');
        for (const char* p = s; *p != '\0'; ++p) {
            const unsigned char c = static_cast<unsigned char>(*p);
            switch (c) {
            case '"': raw("\\\"", 2); break;
            case '\\': raw("\\\\", 2); break;
            case '\n': raw("\\n", 2); break;
            case '\r': raw("\\r", 2); break;
            case '\t': raw("\\t", 2); break;
            default:
                if (c < 0x20) {
                    char buf[8];
                    const int n = snprintf(buf, sizeof(buf), "\\u%04x", c);
                    if (n > 0) raw(buf, static_cast<size_t>(n));
                } else {
                    ch(static_cast<char>(c));
                }
            }
        }
        ch('"');
    }

    bool ok() const { return _ok; }
    size_t used() const { return _used; }

private:
    char* _out;
    size_t _cap;
    size_t _used{0};
    bool _ok{true};
};

}  // namespace

const char* format_name(Format f)
{
    return f == Format::Wav ? "wav" : "pcm";
}

size_t request_bytes(size_t text_len)
{
    // 6 — худший случай экранирования одного байта (`\u00XX`). Плюс оболочка
    // с именами модели и голоса.
    return 160 + text_len * 6;
}

size_t build_request(const char* model, const char* voice, const char* text, Format format, char* out, size_t out_len)
{
    if (model == nullptr || model[0] == '\0') return 0;
    if (voice == nullptr || voice[0] == '\0') return 0;
    if (text == nullptr || text[0] == '\0') return 0;
    if (out == nullptr || out_len == 0) return 0;

    Writer w(out, out_len);
    w.raw("{\"model\":");
    w.quoted(model);
    w.raw(",\"input\":");
    w.quoted(text);
    w.raw(",\"voice\":");
    w.quoted(voice);
    w.raw(",\"response_format\":");
    w.quoted(format_name(format));
    w.ch('}');

    if (!w.ok()) return 0;
    return w.used();
}

}  // namespace tts
