#include "util/markdown.h"

#include <string.h>

namespace md {
namespace {

bool is_marker(char ch)
{
    return ch == '*' || ch == '_' || ch == '`';
}

/// Сколько одинаковых маркеров подряд начиная с i (в пределах end).
size_t run_len(const char* s, size_t end, size_t i)
{
    size_t k = 0;
    while (i + k < end && s[i + k] == s[i])
        ++k;
    return k;
}

/// Накопитель результата: при переполнении взводит флаг, а не рвёт текст.
struct Sink {
    char* out;
    size_t cap;
    size_t used{0};
    bool ok{true};

    void put(char ch)
    {
        if (!ok) return;
        if (used + 1 >= cap) {
            ok = false;
            return;
        }
        out[used++] = ch;
    }
};

void emit_inline(const char* src, size_t begin, size_t end, Sink& s, int depth = 0);

/// Глубина вложенности разметки. Больше — маркеры считаются обычным текстом:
/// «*a **b ***c …» не должно уводить рекурсию в переполнение стека задачи.
constexpr int kMaxInlineDepth = 8;

/// Ссылка `[текст](адрес)` или картинка `![подпись](адрес)`.
///
/// i указывает на «[». Скобки и адрес снимаются, подпись чистится тем же
/// разбором (вложенные `**` и `~` внутри подписи тоже). Пустая подпись —
/// остаётся адрес: терять ссылку целиком хуже, чем показать адрес.
/// Возвращает true и сдвигает next за «)», если ссылка есть.
bool emit_link(const char* src, size_t end, size_t i, Sink& s, size_t& next, int depth)
{
    size_t close = i + 1;
    while (close < end && src[close] != ']')
        ++close;
    if (close >= end || close + 1 >= end || src[close + 1] != '(') return false;

    size_t paren_end = close + 2;
    int level = 1;
    while (paren_end < end) {
        if (src[paren_end] == '(') ++level;
        if (src[paren_end] == ')') {
            --level;
            if (level == 0) break;
        }
        ++paren_end;
    }
    if (paren_end >= end || src[paren_end] != ')') return false;

    if (close > i + 1) {
        emit_inline(src, i + 1, close, s, depth + 1);
    } else {
        for (size_t k = close + 2; k < paren_end; ++k)
            s.put(src[k]);
    }
    next = paren_end + 1;
    return true;
}

/// Инлайн-разметка внутри одной строки [begin, end) (без перевода строки).
///
/// Разбор вложенный: `**жирный и *курсив* внутри**`, `~~a **b**~~`,
/// `` `**код**` `` — маркеры снимаются послойно, а внутри кода (`` ` ``)
/// ничего не трогается. Закрывающая пара ищется только в этой же строке.
void emit_inline(const char* src, size_t begin, size_t end, Sink& s, int depth)
{
    size_t i = begin;
    while (i < end && s.ok) {
        const char ch = src[i];

        // Код `...`: содержимое копируется как есть, маркеры внутри — текст.
        // Обратные кавычки ищутся той же длины (`` ` `` и ```` `` ````).
        if (ch == '`') {
            const size_t open = run_len(src, end, i);
            size_t j = i + open;
            size_t close_run = 0;
            while (j < end) {
                if (src[j] == '`') {
                    const size_t run = run_len(src, end, j);
                    if (run == open) {
                        close_run = run;
                        break;
                    }
                    j += run;
                    continue;
                }
                ++j;
            }
            if (close_run > 0) {
                for (size_t k = i + open; k < j; ++k)
                    s.put(src[k]);
                i = j + close_run;
                continue;
            }
            for (size_t k = 0; k < open; ++k)
                s.put('`');
            i += open;
            continue;
        }

        // Картинка `![подпись](адрес)`: восклицательный знак не часть текста.
        if (ch == '!' && i + 1 < end && src[i + 1] == '[') {
            size_t next = 0;
            if (depth < kMaxInlineDepth && emit_link(src, end, i + 1, s, next, depth)) {
                i = next;
                continue;
            }
            s.put('!');
            ++i;
            continue;
        }

        // Ссылка `[текст](адрес)` → текст.
        if (ch == '[') {
            size_t next = 0;
            if (depth < kMaxInlineDepth && emit_link(src, end, i, s, next, depth)) {
                i = next;
                continue;
            }
        }

        // Зачёркнутый `~~текст~~` (и `~~~текст~~~`): пара тильд — разметка,
        // одиночная тильда («10~20», «~5 минут») остаётся в тексте.
        // Закрывающая серия длиннее открывающей (`~~a~~~~b~~`) — снимаем
        // столько же, сколько открыли: остаток станет началом следующей пары.
        if (ch == '~') {
            const size_t open = run_len(src, end, i);
            if (open >= 2) {
                size_t j = i + open;
                size_t close_run = 0;
                while (j < end) {
                    if (src[j] == '~') {
                        const size_t run = run_len(src, end, j);
                        if (run >= 2) {
                            close_run = run;
                            break;
                        }
                        j += run;
                        continue;
                    }
                    ++j;
                }
                if (close_run >= 2 && j > i + open && depth < kMaxInlineDepth) {
                    emit_inline(src, i + open, j, s, depth + 1);
                    i = j + (close_run < open ? close_run : open);
                    continue;
                }
            }
            for (size_t k = 0; k < open; ++k)
                s.put('~');
            i += open;
            continue;
        }

        // `**жирный**`, `__жирный__`, `*курсив*`, `_курсив_`: снимаем только
        // парные маркеры одинаковой длины. Одиночная `*` (умножение) и `_`
        // внутри слова (`snake_case`) остаются.
        if (ch == '*' || ch == '_') {
            const size_t open = run_len(src, end, i);
            // `_` внутри слова — «snake_case», не курсив: снимать нельзя.
            // Смотрим на исходный символ до маркера, а не на предел строки:
            // иначе после заголовка или знака списка «_слово» выглядело бы
            // курсивом.
            const char prev = i > 0 ? src[i - 1] : ' ';
            const char next = i + open < end ? src[i + open] : ' ';
            const bool in_word = prev != ' ' && prev != '\n' && next != ' ' && next != '\n';
            if (!(ch == '_' && in_word)) {
                size_t j = i + open;
                size_t close_run = 0;
                while (j < end) {
                    if (src[j] == ch) {
                        const size_t run = run_len(src, end, j);
                        if (run == open) {
                            close_run = run;
                            break;
                        }
                        j += run;
                        continue;
                    }
                    ++j;
                }
                if (close_run == open && j > i + open && depth < kMaxInlineDepth) {
                    emit_inline(src, i + open, j, s, depth + 1);
                    i = j + open;
                    continue;
                }
            }
            for (size_t k = 0; k < open; ++k)
                s.put(ch);
            i += open;
            continue;
        }

        s.put(ch);
        ++i;
    }
}

}  // namespace

bool needed(const char* src, size_t len)
{
    if (src == nullptr) return false;
    if (len == 0) len = strlen(src);
    for (size_t i = 0; i < len; ++i) {
        const char ch = src[i];
        if (ch == '[' || is_marker(ch)) return true;
        // `~~зачёркнутый~~`: пара тильд — разметка, одиночная тильда
        // («10~20», «~5 минут») остаётся в тексте.
        if (ch == '~' && i + 1 < len && src[i + 1] == '~') return true;
        // Только заголовок: решётка в середине строки — «№5», «C#».
        if (ch == '#' && (i == 0 || src[i - 1] == '\n')) return true;
    }
    return false;
}

size_t plain(const char* src, size_t len, char* out, size_t out_len)
{
    if (out == nullptr || out_len == 0) return 0;
    out[0] = '\0';
    if (src == nullptr) return 0;
    if (len == 0) len = strlen(src);

    Sink s{out, out_len};
    size_t i = 0;
    while (i < len && s.ok) {
        size_t line_end = i;
        while (line_end < len && src[line_end] != '\n')
            ++line_end;
        size_t begin = i;

        // Заголовок «# …» / «## …»: решётки и пробел после них не нужны.
        if (begin < line_end && src[begin] == '#') {
            size_t j = begin;
            while (j < line_end && src[j] == '#')
                ++j;
            if (j < line_end && src[j] == ' ') ++j;
            begin = j;
        }

        // Знак списка в начале строки (с отступом вложенности) остаётся:
        // пункт иначе слипнется с абзацем. Чек-лист `- [x] Сделано` /
        // `- [ ] Не сделано` показывает вместо `[x]`/`[ ]` галочку или
        // квадрат. Оба глифа есть в `efontJA_16`.
        size_t p = begin;
        while (p < line_end && (src[p] == ' ' || src[p] == '\t'))
            ++p;
        if (p + 1 < line_end && (src[p] == '-' || src[p] == '*' || src[p] == '+') && src[p + 1] == ' ') {
            for (size_t k = begin; k < p; ++k)
                s.put(src[k]);
            s.put(src[p]);
            s.put(' ');
            size_t after = p + 2;
            size_t q = after;
            while (q < line_end && src[q] == ' ')
                ++q;
            if (q + 3 <= line_end && src[q] == '[' && src[q + 2] == ']' &&
                (src[q + 1] == 'x' || src[q + 1] == 'X' || src[q + 1] == ' ') &&
                (q + 3 == line_end || src[q + 3] == ' ' || src[q + 3] == '\t')) {
                // В UTF-8 ✓ = E2 9C 93, □ = E2 96 A1. Пишем байтами, чтобы
                // не зависеть от кодировки исходника.
                const char* mark = src[q + 1] == ' ' ? "\xe2\x96\xa1" : "\xe2\x9c\x93";
                for (const char* m = mark; *m != '\0'; ++m)
                    s.put(*m);
                begin = q + 3;
            } else {
                begin = after;
            }
        }

        emit_inline(src, begin, line_end, s);
        if (line_end < len) {
            s.put('\n');
            i = line_end + 1;
        } else {
            i = line_end;
        }
    }

    // Переполнение — честный ноль, а не обрывок: половина ссылки или половина
    // слова читались бы как законченный текст.
    if (!s.ok) {
        out[0] = '\0';
        return 0;
    }
    out[s.used] = '\0';
    return s.used;
}

}  // namespace md
