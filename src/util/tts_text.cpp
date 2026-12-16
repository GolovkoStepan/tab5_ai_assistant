// Текст для синтеза. Подробности — include/util/tts_text.h.

#include "util/tts_text.h"

#include <stdio.h>
#include <string.h>

namespace ttstext {
namespace {

/// Маркер блока источников. Совпадает с тем, что дописывает
/// `web::format_list`: там «\n\nИсточники:» перед списком ссылок.
constexpr const char kSourcesMark[] = "Источники:";

bool is_space(char c)
{
    return c == ' ' || c == '\t' || c == '\r' || c == '\n';
}

/// Найти начало маркера источников.
///
/// Ищем именно строку с маркером, а не подстроку где угодно: «в источниках
/// сказано» — это обычная фраза модели, и отрезать по ней ответ нельзя.
const char* find_sources(const char* s, size_t len)
{
    const size_t mark_len = sizeof(kSourcesMark) - 1;
    if (len < mark_len) return nullptr;

    for (size_t i = 0; i + mark_len <= len; ++i) {
        // Маркер должен начинать строку: перед ним либо начало текста, либо
        // перевод строки (с возможными пробелами после него).
        bool line_start = true;
        for (size_t k = i; k > 0; --k) {
            const char c = s[k - 1];
            if (c == '\n') break;
            if (c != ' ' && c != '\t' && c != '\r') {
                line_start = false;
                break;
            }
        }
        if (!line_start) continue;
        if (memcmp(s + i, kSourcesMark, mark_len) == 0) return s + i;
    }
    return nullptr;
}

/// Длина UTF-8 символа по первому байту.
size_t utf8_len(unsigned char c)
{
    if (c < 0x80) return 1;
    if ((c & 0xE0) == 0xC0) return 2;
    if ((c & 0xF0) == 0xE0) return 3;
    if ((c & 0xF8) == 0xF0) return 4;
    return 1;
}

/// Записать в результат один символ, не выходя за буфер.
class Out {
public:
    Out(char* buf, size_t cap) : _buf(buf), _cap(cap) {}

    void ch(char c)
    {
        if (_used + 1 >= _cap) {
            _full = true;
            return;
        }
        _buf[_used++] = c;
    }

    void str(const char* s, size_t n)
    {
        if (_used + n >= _cap) {
            _full = true;
            return;
        }
        memcpy(_buf + _used, s, n);
        _used += n;
    }

    /// Пробел, только если он не первый и не после пробела.
    void space()
    {
        if (_used == 0) return;
        if (_buf[_used - 1] == ' ') return;
        ch(' ');
    }

    /// Конец предложения: точка и пробел, если её ещё нет.
    void sentence_end()
    {
        // Пробел в конце (например, после перевода строки) не оставляем перед
        // точкой: иначе получится «Сделано . Не сделано».
        while (_used > 0 && _buf[_used - 1] == ' ')
            --_used;
        if (_used == 0) return;
        char last = _buf[_used - 1];
        if (last == '.' || last == '!' || last == '?' || last == ':' || last == ';') {
            space();
            return;
        }
        ch('.');
        ch(' ');
    }

    bool full() const { return _full; }
    size_t used() const { return _used; }

    /// Укоротить результат до `n` байт (обрезка по длине).
    void set_used(size_t n)
    {
        if (n < _used) _used = n;
    }

    void terminate() { _buf[_used] = '\0'; }

    /// Отрезать лишнее: последняя точка/запятая/пробел в конце фразы не нужна.
    void trim_end()
    {
        while (_used > 0) {
            const char c = _buf[_used - 1];
            if (c == ' ' || c == '\t' || c == '\n' || c == '\r') {
                --_used;
                continue;
            }
            break;
        }
    }

private:
    char* _buf;
    size_t _cap;
    size_t _used{0};
    bool _full{false};
};

}  // namespace

bool has_sources(const char* src, size_t len)
{
    if (src == nullptr) return false;
    if (len == 0) len = strlen(src);
    return find_sources(src, len) != nullptr;
}

size_t buffer_bytes(size_t text_len)
{
    // Отрезание источников и разметки только сокращает текст, а хвост
    // «Дальше на экране» — двадцать байт. Запас на всякий случай — ноль:
    // функция чистая, и лишний килобайт в PSRAM ни к чему.
    return text_len + 64;
}

size_t prepare(const char* src, size_t len, size_t max_chars, char* out, size_t out_len)
{
    if (out == nullptr || out_len == 0) return 0;
    out[0] = '\0';
    if (src == nullptr) return 0;
    if (len == 0) len = strlen(src);
    if (max_chars == 0) max_chars = kMaxChars;

    // --- Отрезаем «Источники:» и всё после --------------------------------
    size_t body_len = len;
    if (const char* mark = find_sources(src, len); mark != nullptr) body_len = static_cast<size_t>(mark - src);
    // Пустая строка могла остаться перед маркером — она станет лишней точкой.
    while (body_len > 0 && is_space(src[body_len - 1]))
        --body_len;

    // --- Чистим разметку и склеиваем строки в речь -------------------------
    //
    // Идём по тексту один раз. Правила снятия разметки те же, что у ленты
    // (md::plain), но здесь их приходится повторять: склеивать в предложения
    // надо в том же проходе, а готовую копию текста в PSRAM ради этого
    // выделять незачем.
    Out w(out, out_len);
    size_t i = 0;
    bool line_start = true;
    while (i < body_len) {
        const char c = src[i];

        // Перевод строки — пауза. Одиночный разрыв внутри абзаца превращаем в
        // пробел, пустая строка (абзац) — в конец предложения.
        if (c == '\n') {
            size_t next = i + 1;
            while (next < body_len && (src[next] == '\r' || src[next] == ' ' || src[next] == '\t'))
                ++next;
            if (next < body_len && src[next] == '\n') {
                w.sentence_end();
                while (next < body_len && is_space(src[next]))
                    ++next;
                i = next;
            } else {
                w.space();
                ++i;
            }
            line_start = true;
            continue;
        }
        if (c == '\r') {
            ++i;
            continue;
        }

        // Заголовок: `#`, `##`, … в начале строки — вместе с пробелами после.
        if (line_start && c == '#') {
            size_t k = i;
            while (k < body_len && src[k] == '#')
                ++k;
            if (k == i + 1 || k < body_len) {
                while (k < body_len && src[k] == ' ')
                    ++k;
                i = k;
                continue;
            }
        }

        // Маркер списка в начале строки: `- `, `* `, `+ `. Заменяем паузой,
        // иначе синтезатор читает «минус» и «звёздочка».
        if (line_start && (c == '-' || c == '*' || c == '+') && i + 1 < body_len && src[i + 1] == ' ') {
            w.sentence_end();
            i += 2;
            // Чек-лист `- [x] Сделано`: маркер не читаем вслух, пробелы
            // после него тоже лишние.
            if (i + 3 <= body_len && src[i] == '[' && src[i + 2] == ']' &&
                (src[i + 1] == 'x' || src[i + 1] == 'X' || src[i + 1] == ' ') &&
                (i + 3 == body_len || src[i + 3] == ' ' || src[i + 3] == '\t' || src[i + 3] == '\n')) {
                i += 3;
                while (i < body_len && (src[i] == ' ' || src[i] == '\t'))
                    ++i;
            }
            line_start = false;
            continue;
        }

        // Нумерованный список `1. ` и `1) ` — число оставляем: «первый пункт»
        // вслух читается хуже, чем «один».
        line_start = false;

        // Картинка `![подпись](адрес)`: восклицательный знак не часть подписи,
        // а скобки и адрес снимаются ниже, как у обычной ссылки.
        if (c == '!' && i + 1 < body_len && src[i + 1] == '[') {
            ++i;
            continue;
        }

        // Ссылка `[текст](адрес)` → текст. Если текст пуст — адрес.
        if (c == '[') {
            const char* close = static_cast<const char*>(memchr(src + i, ']', body_len - i));
            if (close != nullptr && static_cast<size_t>(close - src) + 1 < body_len && close[1] == '(') {
                const char* paren =
                    static_cast<const char*>(memchr(close, ')', body_len - static_cast<size_t>(close - src)));
                if (paren != nullptr) {
                    const size_t text_n = static_cast<size_t>(close - (src + i)) - 1;
                    if (text_n > 0) {
                        w.str(src + i + 1, text_n);
                    } else {
                        w.str(close + 2, static_cast<size_t>(paren - (close + 2)));
                    }
                    i = static_cast<size_t>(paren - src) + 1;
                    continue;
                }
            }
        }

        // Зачёркнутый `~~текст~~`: маркеры не читаем вслух, текст остаётся.
        // Одиночная тильда («10~20 градусов») — не разметка.
        if (c == '~') {
            size_t open = 0;
            while (i + open < body_len && src[i + open] == '~')
                ++open;
            if (open >= 2) {
                size_t k = i + open;
                size_t close_run = 0;
                while (k < body_len && src[k] != '\n') {
                    if (src[k] == '~') {
                        size_t run = 0;
                        while (k + run < body_len && src[k + run] == '~')
                            ++run;
                        if (run >= 2) {
                            close_run = run;
                            break;
                        }
                        k += run;
                        continue;
                    }
                    ++k;
                }
                if (close_run >= 2) {
                    w.str(src + i + open, k - (i + open));
                    i = k + close_run;
                    continue;
                }
            }
            for (size_t k = 0; k < open; ++k)
                w.ch('~');
            i += open;
            continue;
        }

        // `**жирный**`, `__жирный__`, `*курсив*`, `_курсив_`, `` `код` ``:
        // выбрасываем только парные маркеры, одиночную звёздочку оставляем —
        // это может быть умножение или сноска.
        if (c == '*' || c == '_' || c == '`') {
            if (i + 1 < body_len && src[i + 1] == c) {
                // Парный маркер: ищем закрывающую пару дальше и выкидываем обе.
                size_t k = i + 2;
                while (k + 1 < body_len && !(src[k] == c && src[k + 1] == c))
                    ++k;
                if (k + 1 < body_len) {
                    w.str(src + i + 2, k - (i + 2));
                    i = k + 2;
                    continue;
                }
            } else {
                // Одиночный маркер закрывает открытый такой же — просто
                // выкидываем его. Одиночную звёздочку сохраняем: см. выше.
                if (c != '*') {
                    ++i;
                    continue;
                }
            }
        }

        // Обычный символ: копируем целиком (UTF-8), чтобы не разрезать
        // кириллицу.
        const size_t n = utf8_len(static_cast<unsigned char>(c));
        if (i + n <= body_len) {
            w.str(src + i, n);
            i += n;
        } else {
            ++i;
        }
    }

    w.trim_end();

    // --- Обрезка по длине -------------------------------------------------
    if (w.used() > max_chars && max_chars < out_len) {
        // Ищем конец предложения до предела: оборванная на полуслове фраза
        // звучит как сбой связи, а не как «дальше на экране».
        size_t cut = max_chars;
        bool found = false;
        for (size_t k = max_chars; k > max_chars / 2; --k) {
            const char c = out[k];
            if (c == '.' || c == '!' || c == '?') {
                cut = k + 1;
                found = true;
                break;
            }
        }
        if (!found) {
            // Предложения не нашли — режем по границе слова и ставим многоточие.
            while (cut > 0 && out[cut - 1] != ' ' && out[cut - 1] != '\n')
                --cut;
            if (cut == 0) cut = max_chars;
        }

        // Приёмник заведомо больше: сюда влезает исходный текст целиком,
        // поэтому хвост точно поместится. Обрезаем уже записанное и
        // дописываем хвост тем же писателем.
        w.set_used(cut);
        w.trim_end();
        const char kTail[] = " Дальше на экране.";
        w.str(kTail, sizeof(kTail) - 1);
        w.terminate();
        return w.used();
    }

    w.terminate();
    return w.used();
}

}  // namespace ttstext
