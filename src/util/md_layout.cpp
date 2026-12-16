// Раскладка markdown-документа в визуальные строки экрана.
//
// Разбор намеренно простой и предсказуемый: заметки пишет агент, и важнее не
// потерять текст, чем повторить весь CommonMark. Всё, что не распознано как
// блок (заголовок, список, цитата, код, таблица, линия), выводится абзацем с
// сохранёнными переводами строк.

#include "util/md_layout.h"

#include <stdio.h>
#include <string.h>

#include "util/markdown.h"

namespace mdlayout {
namespace {

constexpr size_t kMaxTableCols = 8;
/// Минимальная ширина колонки таблицы при сжатии под экран.
constexpr size_t kMinCol = 3;
/// Сколько пробелов добавляется по краям каждой ячейки.
constexpr size_t kCellPad = 2;

// --- UTF-8 ------------------------------------------------------------------

size_t char_step(unsigned char lead)
{
    if (lead < 0x80) return 1;
    if ((lead & 0xE0) == 0xC0) return 2;
    if ((lead & 0xF0) == 0xE0) return 3;
    if ((lead & 0xF8) == 0xF0) return 4;
    return 1;
}

uint32_t decode(const char* s, size_t len, size_t pos, size_t* step)
{
    const unsigned char lead = static_cast<unsigned char>(s[pos]);
    size_t n = char_step(lead);
    if (pos + n > len) n = 1;
    *step = n;
    if (n == 1) return lead;
    uint32_t cp = lead & (n == 2 ? 0x1F : n == 3 ? 0x0F : 0x07);
    for (size_t i = 1; i < n; ++i) {
        const unsigned char cont = static_cast<unsigned char>(s[pos + i]);
        if ((cont & 0xC0) != 0x80) {
            *step = 1;
            return lead;
        }
        cp = (cp << 6) | (cont & 0x3F);
    }
    return cp;
}

/// Ширина символа в столбцах экрана: CJK — 2, всё остальное — 1.
/// Шрифт `efontJA_16` моноширинный (8 px) для всего, что ниже U+3000.
size_t cp_cols(uint32_t cp)
{
    return cp >= 0x3000 ? 2 : 1;
}

size_t text_cols(const char* s, size_t len)
{
    size_t cols = 0;
    size_t p = 0;
    while (p < len) {
        size_t step = 1;
        const uint32_t cp = decode(s, len, p, &step);
        cols += cp_cols(cp);
        p += step;
    }
    return cols;
}

// --- Строки исходника -------------------------------------------------------

struct LineSpan {
    size_t begin{0};
    size_t end{0};
    size_t next{0};
};

LineSpan line_at(const char* src, size_t len, size_t pos)
{
    LineSpan sp;
    sp.begin = pos;
    size_t p = pos;
    while (p < len && src[p] != '\n')
        ++p;
    sp.end = p;
    if (sp.end > sp.begin && src[sp.end - 1] == '\r') --sp.end;
    sp.next = p < len ? p + 1 : len;
    return sp;
}

bool is_blank(const char* src, size_t begin, size_t end)
{
    for (size_t i = begin; i < end; ++i) {
        if (src[i] != ' ' && src[i] != '\t') return false;
    }
    return true;
}

size_t trim_left(const char* src, size_t begin, size_t end)
{
    while (begin < end && (src[begin] == ' ' || src[begin] == '\t'))
        ++begin;
    return begin;
}

size_t trim_right(const char* src, size_t begin, size_t end)
{
    while (end > begin && (src[end - 1] == ' ' || src[end - 1] == '\t'))
        --end;
    return end;
}

// --- Накопитель визуальных строк -------------------------------------------

struct Sink {
    const Buffers* buf;
    size_t rows{0};
    size_t used{0};
    bool truncated{false};
    bool table_cut{false};
    bool overflow{false};
    bool open{false};
    uint32_t line_start{0};
    uint8_t line_style{0};

    bool begin(Style st)
    {
        if (overflow) return false;
        if (rows >= buf->line_cap || buf->lines == nullptr) {
            truncated = true;
            overflow = true;
            return false;
        }
        if (buf->text == nullptr || used + 1 > buf->text_cap) {
            truncated = true;
            overflow = true;
            return false;
        }
        open = true;
        line_start = static_cast<uint32_t>(used);
        line_style = static_cast<uint8_t>(st);
        return true;
    }

    void put(const char* data, size_t len)
    {
        if (!open || overflow || len == 0) return;
        if (used + len + 1 > buf->text_cap) {
            truncated = true;
            overflow = true;
            return;
        }
        memcpy(buf->text + used, data, len);
        used += len;
    }

    void put_literal(const char* s) { put(s, strlen(s)); }

    void put_spaces(size_t n)
    {
        for (size_t i = 0; i < n; ++i)
            put(" ", 1);
    }

    void end()
    {
        if (!open) return;
        if (!overflow) {
            Line& ln = buf->lines[rows++];
            ln.offset = line_start;
            ln.length = static_cast<uint32_t>(used - line_start);
            ln.style = line_style;
            ln.reserved[0] = ln.reserved[1] = ln.reserved[2] = 0;
            buf->text[used] = '\0';
            ++used;  // завершающий нуль принадлежит этой строке
        }
        open = false;
    }
};

// --- Нарезка строки по ширине ----------------------------------------------

/// Границы следующего куска текста при переносе по словам.
/// Если текст в pos кончился — false. Состояние pos обновляется на следующий.
bool take_word_chunk(const char* s, size_t len, size_t width, size_t& pos, size_t& begin, size_t& end)
{
    if (width == 0) width = 1;
    while (pos < len && (s[pos] == ' ' || s[pos] == '\t'))
        ++pos;
    if (pos >= len) return false;

    begin = pos;
    size_t cur = pos;
    size_t cols = 0;
    size_t last_space = static_cast<size_t>(-1);
    size_t cur_end = pos;

    while (cur < len) {
        size_t step = 1;
        const uint32_t cp = decode(s, len, cur, &step);
        const size_t w = cp_cols(cp);
        if (cols + w > width) {
            // Пробел на границе ширины — конец слова, а не перенос: текущее
            // слово поместилось целиком, дальше пойдёт следующее.
            if (s[cur] == ' ' || s[cur] == '\t') {
                end = trim_right(s, begin, cur_end);
                pos = cur + step;
                return true;
            }
            if (last_space != static_cast<size_t>(-1) && last_space > begin) {
                end = trim_right(s, begin, last_space);
                pos = last_space + 1;
                return true;
            }
            if (cur == begin) {
                // Один широкий символ шире колонки — всё равно берём его.
                cur += step;
                cur_end = cur;
            }
            end = trim_right(s, begin, cur_end);
            pos = cur_end;
            return true;
        }
        cols += w;
        if (s[cur] == ' ' || s[cur] == '\t') last_space = cur;
        cur += step;
        cur_end = cur;
    }
    end = trim_right(s, begin, cur_end);
    pos = len;
    return true;
}

/// Нарезать ячейку на куски по width столбцов и вернуть кусок номер k.
bool cell_chunk(const char* s, size_t len, size_t width, size_t k, size_t& begin, size_t& end)
{
    size_t pos = 0;
    for (size_t i = 0;; ++i) {
        size_t b = 0;
        size_t e = 0;
        const bool has = take_word_chunk(s, len, width, pos, b, e);
        if (!has) {
            if (i == 0) {
                begin = 0;
                end = 0;
                return true;
            }
            return false;
        }
        if (i == k) {
            begin = b;
            end = e;
            return true;
        }
    }
}

/// Сколько кусков займёт ячейка при ширине width (минимум 1).
size_t cell_line_count(const char* s, size_t len, size_t width)
{
    size_t pos = 0;
    size_t n = 0;
    size_t b = 0;
    size_t e = 0;
    while (take_word_chunk(s, len, width, pos, b, e))
        ++n;
    return n > 0 ? n : 1;
}

// --- Инлайн-разметка --------------------------------------------------------

/// Снять инлайн-разметку в scratch. При переполнении — обрезок по границе
/// UTF-8: показать начало строки лучше, чем потерять её целиком.
size_t clean_inline(const char* src, size_t len, const Buffers& buf)
{
    if (buf.scratch == nullptr || buf.scratch_cap < 2) return 0;
    if (len == 0) {
        buf.scratch[0] = '\0';
        return 0;
    }
    const size_t n = md::plain(src, len, buf.scratch, buf.scratch_cap);
    size_t used = n;
    // md::plain возвращает 0 и в двух разных случаях: пустой текст (n=0,
    // scratch уже пуст) и переполнение буфера. Во втором показываем начало
    // исходника, не разрезая UTF-8: потерять строку целиком хуже обрезка.
    if (n == 0 && len >= buf.scratch_cap) {
        // Результат не поместился в scratch (md::plain вернул честный нуль
        // и пустую строку). Показываем начало исходника без разметки, но не
        // разрезаем UTF-8: обрезок слова читается как законченный текст.
        used = buf.scratch_cap - 1;
        while (used > 0 && (static_cast<unsigned char>(src[used]) & 0xC0) == 0x80)
            --used;
        memcpy(buf.scratch, src, used);
        buf.scratch[used] = '\0';
    }
    for (size_t i = 0; i < used; ++i) {
        if (buf.scratch[i] == '\t') buf.scratch[i] = ' ';
    }
    return trim_right(buf.scratch, 0, used);
}

// --- Блоки ------------------------------------------------------------------

/// Дописать текст с префиксом на каждой строке, перенося по словам.
void emit_wrapped(Sink& sink, Style style, const char* text, size_t len, size_t width, const char* prefix,
    size_t prefix_cols, bool repeat_prefix)
{
    if (width == 0) width = 1;
    if (prefix_cols >= width) prefix_cols = width > 1 ? width - 1 : 0;
    const size_t room = width > prefix_cols ? width - prefix_cols : 1;
    const size_t plen = strlen(prefix);

    size_t pos = 0;
    bool first = true;
    size_t begin = 0;
    size_t end = 0;

    while (take_word_chunk(text, len, room, pos, begin, end)) {
        if (!sink.begin(style)) return;
        if (first || repeat_prefix) {
            sink.put(prefix, plen);
        } else {
            sink.put_spaces(prefix_cols);
        }
        sink.put(text + begin, end - begin);
        sink.end();
        first = false;
    }
    if (first) {
        if (!sink.begin(style)) return;
        if (plen > 0) sink.put(prefix, plen);
        sink.end();
    }
}

/// Строка блока кода: табуляция — четыре пробела, перенос жёсткий (без слов),
/// пробелы сохраняются.
void emit_code_line(Sink& sink, const Buffers& buf, const char* line, size_t len, size_t width)
{
    if (width < 1) width = 1;
    if (buf.scratch == nullptr || buf.scratch_cap < 2) return;
    size_t n = 0;
    for (size_t i = 0; i < len && n + 5 < buf.scratch_cap; ++i) {
        if (line[i] == '\t') {
            for (int k = 0; k < 4 && n + 1 < buf.scratch_cap; ++k)
                buf.scratch[n++] = ' ';
        } else if (line[i] != '\r') {
            buf.scratch[n++] = line[i];
        }
    }
    buf.scratch[n] = '\0';

    if (n == 0) {
        sink.begin(Style::Code);
        sink.end();
        return;
    }

    size_t p = 0;
    while (p < n) {
        if (!sink.begin(Style::Code)) return;
        size_t cols = 0;
        const size_t start = p;
        while (p < n) {
            size_t step = 1;
            const uint32_t cp = decode(buf.scratch, n, p, &step);
            const size_t w = cp_cols(cp);
            if (cols + w > width) break;
            cols += w;
            p += step;
        }
        if (p == start) {
            // Широкий символ в колонке шириной 1: берём один, чтобы не зависнуть.
            size_t step = 1;
            decode(buf.scratch, n, p, &step);
            p += step;
        }
        sink.put(buf.scratch + start, p - start);
        sink.end();
    }
}

/// Уровень заголовка и начало его текста. 0 — не заголовок.
int heading_prefix(const char* src, size_t begin, size_t end, size_t& body_begin, size_t& body_end)
{
    size_t p = begin;
    size_t spaces = 0;
    while (p < end && src[p] == ' ' && spaces < 4) {
        ++p;
        ++spaces;
    }
    if (spaces > 3) return 0;
    size_t h = 0;
    while (p + h < end && src[p + h] == '#') {
        ++h;
        if (h > 6) return 0;
    }
    if (h == 0) return 0;
    size_t q = p + h;
    if (q < end && src[q] != ' ' && src[q] != '\t') return 0;
    q = trim_left(src, q, end);
    if (q >= end) return 0;  // «#» без текста — не заголовок
    size_t e = trim_right(src, q, end);
    // Закрывающие решётки «## Заголовок ##» не нужны.
    if (e > q && src[e - 1] == '#') {
        size_t t = e;
        while (t > q && src[t - 1] == '#')
            --t;
        if (t == q || src[t - 1] == ' ') {
            e = trim_right(src, q, t);
            if (e == q) return 0;
        }
    }
    body_begin = q;
    body_end = e;
    return static_cast<int>(h);
}

/// Горизонтальная линия: только «-», «*» или «_» (и пробелы), не меньше трёх.
bool is_rule(const char* src, size_t begin, size_t end)
{
    char kind = '\0';
    size_t count = 0;
    for (size_t i = trim_left(src, begin, end); i < end; ++i) {
        const char c = src[i];
        if (c == ' ' || c == '\t') continue;
        if (c != '-' && c != '*' && c != '_') return false;
        if (kind == '\0') kind = c;
        if (c != kind) return false;
        ++count;
    }
    return count >= 3;
}

/// Ограда блока кода: «```» или «~~~» (не меньше трёх). info — текст после
/// ограды (у открывающей может быть язык). false — не ограда.
bool fence_at(const char* src, size_t begin, size_t end, char& ch, size_t& count, bool& has_info)
{
    size_t p = begin;
    size_t spaces = 0;
    while (p < end && src[p] == ' ' && spaces < 4) {
        ++p;
        ++spaces;
    }
    if (spaces > 3 || p >= end) return false;
    const char c = src[p];
    if (c != '`' && c != '~') return false;
    size_t n = 0;
    while (p + n < end && src[p + n] == c)
        ++n;
    if (n < 3) return false;
    // `~~~текст~~~` на одной строке — зачёркнутый текст, а не открывающая
    // ограда: иначе незакрытый блок кода съел бы её и весь остаток заметки.
    {
        const size_t rest = trim_right(src, p + n, end);
        const size_t rest_text = trim_left(src, p + n, rest);
        if (rest_text < rest && src[rest - 1] == c) {
            size_t tail = 0;
            while (rest - tail > rest_text && src[rest - 1 - tail] == c)
                ++tail;
            if (tail >= 3 && rest - tail > rest_text) return false;
        }
    }
    ch = c;
    count = n;
    has_info = trim_left(src, p + n, end) < end;
    return true;
}

/// Закрывающая ограда: та же буква, не меньше тиков, после — только пробелы.
bool is_close_fence(const char* src, size_t begin, size_t end, char ch, size_t count)
{
    char c = '\0';
    size_t n = 0;
    bool has_info = false;
    if (!fence_at(src, begin, end, c, n, has_info)) return false;
    return c == ch && n >= count && !has_info;
}

/// Маркер списка в начале строки: возвращает его длину (0 — не список) и
/// оформляет замену (для пунктов — «• », для нумерованных — исходный номер).
/// indent — отступ в столбцах (пробелы).
size_t list_marker(const char* src, size_t begin, size_t end, size_t& indent, char* out, size_t out_len)
{
    size_t p = begin;
    size_t spaces = 0;
    while (p < end && src[p] == ' ' && spaces < 24) {
        ++p;
        ++spaces;
    }
    indent = spaces;
    if (p >= end) return 0;

    const char c = src[p];
    if ((c == '-' || c == '*' || c == '+') && p + 1 < end && src[p + 1] == ' ') {
        // Чек-лист `- [x] Сделано` / `- [ ] Не сделано`: маркер `[x]`/`[ ]`
        // не показываем, вместо точки — галочка или пустой квадрат. Оба
        // глифа есть в `efontJA_16` (проверяет `check_font_glyphs.py`).
        size_t q = p + 1;
        while (q < end && src[q] == ' ')
            ++q;
        if (q + 3 <= end && src[q] == '[' && src[q + 2] == ']' &&
            (src[q + 1] == 'x' || src[q + 1] == 'X' || src[q + 1] == ' ') &&
            (q + 3 == end || src[q + 3] == ' ' || src[q + 3] == '\t')) {
            snprintf(out, out_len, "%s", src[q + 1] == ' ' ? "□ " : "✓ ");
            return q + 3 - begin;
        }
        snprintf(out, out_len, "• ");
        return p + 1 - begin;
    }
    // Нумерованный: цифры, затем «.» или «)», затем пробел.
    size_t d = p;
    while (d < end && src[d] >= '0' && src[d] <= '9' && d - p < 9)
        ++d;
    if (d > p && d + 1 < end && (src[d] == '.' || src[d] == ')') && src[d + 1] == ' ') {
        snprintf(out, out_len, "%.*s. ", static_cast<int>(d - p), src + p);
        return d + 1 - begin;
    }
    return 0;
}

// --- Таблицы ----------------------------------------------------------------

bool has_pipe(const char* src, size_t begin, size_t end)
{
    for (size_t i = begin; i < end; ++i) {
        if (src[i] == '|') return true;
    }
    return false;
}

bool is_table_sep_cell(const char* s, size_t len, int* align)
{
    size_t b = trim_left(s, 0, len);
    size_t e = trim_right(s, b, len);
    if (b >= e) return false;
    bool left = false;
    bool right = false;
    if (s[b] == ':') {
        left = true;
        ++b;
    }
    if (e > b && s[e - 1] == ':') {
        right = true;
        --e;
    }
    if (e <= b) return false;
    for (size_t i = b; i < e; ++i) {
        if (s[i] != '-') return false;
    }
    if (align != nullptr) {
        if (left && right)
            *align = 1;
        else if (right)
            *align = 2;
        else
            *align = 0;
    }
    return true;
}

/// Число колонок разделителя таблицы; 0 — не разделитель.
size_t parse_table_sep(const char* src, size_t begin, size_t end, int* align, size_t max_align)
{
    if (!has_pipe(src, begin, end)) return 0;
    size_t p = trim_left(src, begin, end);
    size_t e = trim_right(src, p, end);
    if (p < e && src[p] == '|') ++p;
    if (e > p && src[e - 1] == '|') --e;
    size_t n = 0;
    size_t start = p;
    for (size_t i = p; i <= e; ++i) {
        if (i == e || src[i] == '|') {
            int a = 0;
            if (!is_table_sep_cell(src + start, i - start, &a)) return 0;
            if (align != nullptr && n < max_align) align[n] = a;
            ++n;
            start = i + 1;
        }
    }
    return n;
}

/// Разбить очищенную строку таблицы на ячейки. Ячейки остаются внутри строки:
/// разделители заменяются нулями. Размеры — в байтах без нуля.
size_t split_cells(char* s, size_t len, char** cells, size_t* lens, size_t max_cells)
{
    size_t e = trim_right(s, 0, len);
    size_t b = trim_left(s, 0, e);
    if (b < e && s[b] == '|') ++b;
    if (e > b && s[e - 1] == '|') --e;
    size_t n = 0;
    size_t start = b;
    for (size_t i = b; i <= e; ++i) {
        if (i == e || s[i] == '|') {
            size_t cb = trim_left(s, start, i);
            size_t ce = trim_right(s, cb, i);
            if (n < max_cells) {
                if (ce < len) s[ce] = '\0';
                cells[n] = s + cb;
                lens[n] = ce - cb;
                ++n;
            }
            start = i + 1;
        }
    }
    if (n == 0) {
        cells[0] = s + b;
        lens[0] = 0;
        n = 1;
    }
    return n;
}

/// Сколько колонок у строки таблицы: считаем разделители «|» (крайние не
/// добавляют пустых ячеек). Нужно сверить шапку и разделитель.
size_t count_columns(const char* src, size_t begin, size_t end)
{
    size_t p = trim_left(src, begin, end);
    size_t e = trim_right(src, p, end);
    if (p < e && src[p] == '|') ++p;
    if (e > p && src[e - 1] == '|') --e;
    size_t n = 1;
    for (size_t i = p; i < e; ++i) {
        if (src[i] == '|') ++n;
    }
    return n;
}

/// Разобрать очищенную строку таблицы в ячейки (через scratch).
size_t table_row_cells(
    const char* src, size_t begin, size_t end, const Buffers& buf, char** cells, size_t* lens, size_t max_cells)
{
    const size_t n = clean_inline(src + begin, end - begin, buf);
    return split_cells(buf.scratch, n, cells, lens, max_cells);
}

void emit_border(Sink& sink, const size_t* colw, size_t n, const char* left, const char* mid, const char* right)
{
    if (!sink.begin(Style::TableBorder)) return;
    sink.put_literal(left);
    for (size_t c = 0; c < n; ++c) {
        // Горизонтальная черта: «─» — по вертикальной ширине колонки плюс
        // пробелы по краям, чтобы углы сошлись.
        const size_t w = colw[c] + kCellPad;
        for (size_t i = 0; i < w; ++i)
            sink.put_literal("─");
        if (c + 1 < n) {
            sink.put_literal(mid);
        }
    }
    sink.put_literal(right);
    sink.end();
}

/// Вывести одну логическую строку таблицы (шапку или тело) с переносами
/// внутри ячеек. row_cells — очищенные ячейки этой строки.
void emit_table_row(Sink& sink, const size_t* colw, const int* align, size_t n, const char* const* cells,
    const size_t* lens, Style style)
{
    size_t height = 1;
    size_t counts[kMaxTableCols]{};
    for (size_t c = 0; c < n; ++c) {
        counts[c] = cell_line_count(cells[c], lens[c], colw[c]);
        if (counts[c] > height) height = counts[c];
    }

    for (size_t ln = 0; ln < height; ++ln) {
        // Куски режутся прямо из cells[c]: общий scratch занят всей строкой,
        // а для выравнивания длина куска считается тем же проходом.
        if (!sink.begin(style)) return;
        sink.put_literal("│");
        for (size_t c = 0; c < n; ++c) {
            size_t b = 0;
            size_t e = 0;
            const bool has = cell_chunk(cells[c], lens[c], colw[c], ln, b, e);
            const size_t clen = has ? (e > b ? e - b : 0) : 0;
            // Пустая ячейка и отсутствие куска выравниваются одинаково.
            const size_t used = clen > 0 ? text_cols(cells[c] + b, clen) : 0;
            const size_t pad = colw[c] > used ? colw[c] - used : 0;
            size_t left_pad = 0;
            if (align != nullptr && align[c] == 2)
                left_pad = pad;
            else if (align != nullptr && align[c] == 1)
                left_pad = pad / 2;
            sink.put_literal(" ");
            sink.put_spaces(left_pad);
            if (clen > 0) sink.put(cells[c] + b, clen);
            sink.put_spaces(pad - left_pad);
            sink.put_literal(" │");
        }
        sink.end();
    }
}

/// Таблица начинается на строке i (шапка) и i+1 (разделитель). Возвращает
/// число строк, которое она заняла (включая разделитель), или 0.
size_t layout_table(const char* src, size_t len, size_t pos, size_t width, Sink& sink, const Buffers& buf)
{
    const LineSpan head = line_at(src, len, pos);
    if (!has_pipe(src, head.begin, head.end)) return 0;
    const LineSpan sep = line_at(src, len, head.next);
    if (sep.begin >= len) return 0;

    int align[kMaxTableCols]{};
    const size_t sep_cols = parse_table_sep(src, sep.begin, sep.end, align, kMaxTableCols);
    if (sep_cols == 0) return 0;
    const size_t head_cols = count_columns(src, head.begin, head.end);
    if (head_cols != sep_cols) return 0;

    size_t n = sep_cols;
    if (n > kMaxTableCols) {
        // Колонок больше восьми: лишние не покажем (дальше их не видно и в
        // данные не попадут) — об этом честно говорит флаг обрезки.
        n = kMaxTableCols;
        sink.truncated = true;
        sink.table_cut = true;
    }

    // Собираем границы строк тела: все подряд идущие непустые строки с «|».
    // Тело может быть длинным; запоминаем только его конец и число строк,
    // а перебираем заново на каждом проходе — таблиц в заметке немного.
    size_t body_end = sep.next;
    size_t body_lines = 0;
    while (body_end < len) {
        const LineSpan r = line_at(src, len, body_end);
        if (is_blank(src, r.begin, r.end)) break;
        if (!has_pipe(src, r.begin, r.end)) break;
        body_end = r.next;
        ++body_lines;
    }

    // Шаг 1: естественные ширины колонок (в столбцах).
    size_t natural[kMaxTableCols]{};
    char* cells[kMaxTableCols]{};
    size_t lens[kMaxTableCols]{};

    {
        const size_t got = table_row_cells(src, head.begin, head.end, buf, cells, lens, kMaxTableCols);
        for (size_t c = 0; c < n; ++c) {
            natural[c] = c < got ? text_cols(cells[c], lens[c]) : 0;
        }
    }
    size_t scan = sep.next;
    for (size_t r = 0; r < body_lines; ++r) {
        const LineSpan rs = line_at(src, len, scan);
        scan = rs.next;
        const size_t got = table_row_cells(src, rs.begin, rs.end, buf, cells, lens, kMaxTableCols);
        for (size_t c = 0; c < n; ++c) {
            if (c >= got) continue;
            const size_t w = text_cols(cells[c], lens[c]);
            if (w > natural[c]) natural[c] = w;
        }
    }

    // Шаг 2: сжать под ширину экрана. Полная ширина строки таблицы:
    // n колонок + n+1 вертикальных черт + по kCellPad пробелов на колонку.
    size_t colw[kMaxTableCols]{};
    size_t total = n * kCellPad + (n + 1);
    for (size_t c = 0; c < n; ++c) {
        colw[c] = natural[c] > kMinCol ? natural[c] : kMinCol;
        if (colw[c] > width) colw[c] = width;
        total += colw[c];
    }
    while (total > width) {
        // Уменьшаем самую широкую колонку, пока есть куда.
        size_t widest = 0;
        for (size_t c = 1; c < n; ++c) {
            if (colw[c] > colw[widest]) widest = c;
        }
        if (colw[widest] <= 1) break;
        const size_t floor = kMinCol > 1 && colw[widest] > kMinCol ? kMinCol : 1;
        if (colw[widest] <= floor) break;
        --colw[widest];
        --total;
    }
    if (total > width && n > 1) {
        // Колонок больше, чем влезает даже при минимальной ширине: показываем
        // сколько помещается и помечаем обрезку, чтобы экран сказал об этом.
        const size_t max_fit = (width - 1) / (kCellPad + 2);
        const size_t fit = max_fit >= 1 && max_fit < n ? max_fit : 1;
        n = fit;
        sink.truncated = true;
        sink.table_cut = true;
        total = n * kCellPad + (n + 1);
        for (size_t c = 0; c < n; ++c) {
            colw[c] = 1;
            total += 1;
        }
        while (total < width) {
            size_t widest = 0;
            for (size_t c = 1; c < n; ++c) {
                if (colw[c] < colw[widest]) widest = c;
            }
            const size_t limit = natural[widest] > kMinCol ? natural[widest] : kMinCol;
            if (colw[widest] >= limit) break;
            ++colw[widest];
            ++total;
        }
    }
    emit_border(sink, colw, n, "┌", "┬", "┐");
    {
        const size_t got = table_row_cells(src, head.begin, head.end, buf, cells, lens, kMaxTableCols);
        const char* ptrs[kMaxTableCols]{};
        size_t clens[kMaxTableCols]{};
        for (size_t c = 0; c < n; ++c) {
            ptrs[c] = c < got ? cells[c] : "";
            clens[c] = c < got ? lens[c] : 0;
        }
        emit_table_row(sink, colw, align, n, ptrs, clens, Style::TableHeader);
    }
    emit_border(sink, colw, n, "├", "┼", "┤");

    scan = sep.next;
    for (size_t r = 0; r < body_lines; ++r) {
        const LineSpan rs = line_at(src, len, scan);
        scan = rs.next;
        const size_t got = table_row_cells(src, rs.begin, rs.end, buf, cells, lens, kMaxTableCols);
        const char* ptrs[kMaxTableCols]{};
        size_t clens[kMaxTableCols]{};
        for (size_t c = 0; c < n; ++c) {
            ptrs[c] = c < got ? cells[c] : "";
            clens[c] = c < got ? lens[c] : 0;
        }
        emit_table_row(sink, colw, align, n, ptrs, clens, Style::TableCell);
    }
    emit_border(sink, colw, n, "└", "┴", "┘");

    return body_lines + 2;
}

}  // namespace

Result layout(const char* src, size_t len, size_t width, const Buffers& out)
{
    Result res;
    if (out.lines == nullptr || out.line_cap == 0 || out.text == nullptr || out.text_cap == 0) return res;
    if (src == nullptr) {
        len = 0;
    } else if (len == 0) {
        len = strlen(src);
    }
    if (width == 0) width = 1;

    Sink sink{&out};

    if (len == 0) {
        sink.begin(Style::Normal);
        sink.end();
        res.rows = sink.rows;
        return res;
    }

    bool in_code = false;
    char fence_ch = '\0';
    size_t fence_count = 0;

    size_t pos = 0;
    while (pos < len) {
        if (sink.overflow) break;
        const LineSpan sp = line_at(src, len, pos);
        pos = sp.next;

        if (in_code) {
            if (is_close_fence(src, sp.begin, sp.end, fence_ch, fence_count)) {
                in_code = false;
                continue;
            }
            emit_code_line(sink, out, src + sp.begin, sp.end - sp.begin, width);
            continue;
        }

        if (is_blank(src, sp.begin, sp.end)) {
            sink.begin(Style::Normal);
            sink.end();
            continue;
        }

        // Забор кода открывает блок до конца документа или закрывающей
        // ограды: незакрытый ``` — частая беда обрезанной заметки.
        {
            char c = '\0';
            size_t cnt = 0;
            bool has_info = false;
            if (fence_at(src, sp.begin, sp.end, c, cnt, has_info)) {
                in_code = true;
                fence_ch = c;
                fence_count = cnt;
                continue;
            }
        }

        // Таблица: шапка с «|», следующая строка — разделитель.
        {
            const size_t before = sink.rows;
            const size_t used = layout_table(src, len, sp.begin, width, sink, out);
            if (used > 0) {
                // Перенести pos за таблицу: перечитываем её строки.
                size_t p = sp.begin;
                for (size_t i = 0; i < used && p < len; ++i)
                    p = line_at(src, len, p).next;
                pos = p;
                (void)before;
                continue;
            }
        }

        // Заголовок.
        {
            size_t bb = 0;
            size_t be = 0;
            const int level = heading_prefix(src, sp.begin, sp.end, bb, be);
            if (level > 0) {
                const size_t n = clean_inline(src + bb, be - bb, out);
                const Style st = level == 1 ? Style::Heading1 : (level == 2 ? Style::Heading2 : Style::Heading3);
                emit_wrapped(sink, st, out.scratch, n, width, "", 0, false);
                continue;
            }
        }

        // Горизонтальная линия.
        if (is_rule(src, sp.begin, sp.end)) {
            sink.begin(Style::Rule);
            const size_t w = width;
            for (size_t i = 0; i < w; ++i)
                sink.put_literal("─");
            sink.end();
            continue;
        }

        // Цитата: «>» с необязательным пробелом, вложенность уровней.
        {
            size_t p = trim_left(src, sp.begin, sp.end);
            if (p < sp.end && src[p] == '>') {
                size_t level = 0;
                while (p < sp.end && src[p] == '>') {
                    ++level;
                    ++p;
                    if (p < sp.end && src[p] == ' ') ++p;
                }
                // Префикс: по «│ » на уровень вложенности.
                char prefix[32];
                size_t plen = 0;
                size_t bars = 0;
                for (size_t i = 0; i < level && plen + 4 < sizeof(prefix); ++i) {
                    memcpy(prefix + plen, "│ ", 4);
                    plen += 4;
                    ++bars;
                }
                prefix[plen] = '\0';
                const size_t n = clean_inline(src + p, sp.end - p, out);
                emit_wrapped(sink, Style::Quote, out.scratch, n, width, prefix, bars * 2, true);
                continue;
            }
        }

        // Список.
        {
            size_t indent = 0;
            char marker[24];
            const size_t mlen = list_marker(src, sp.begin, sp.end, indent, marker, sizeof(marker));
            if (mlen > 0) {
                size_t body = sp.begin + mlen;
                while (body < sp.end && src[body] == ' ')
                    ++body;
                char prefix[64];
                size_t plen = 0;
                const size_t ind = indent < 20 ? indent : 20;
                for (size_t i = 0; i < ind && plen + 2 < sizeof(prefix); ++i)
                    prefix[plen++] = ' ';
                const size_t ml = strlen(marker);
                if (plen + ml < sizeof(prefix)) {
                    memcpy(prefix + plen, marker, ml);
                    plen += ml;
                }
                prefix[plen] = '\0';
                const size_t prefix_cols = ind + text_cols(marker, ml);
                const size_t n = clean_inline(src + body, sp.end - body, out);
                emit_wrapped(sink, Style::ListItem, out.scratch, n, width, prefix, prefix_cols, false);
                continue;
            }
        }

        // Абзац: снять инлайн-разметку и перенести по словам.
        {
            const size_t n = clean_inline(src + sp.begin, sp.end - sp.begin, out);
            emit_wrapped(sink, Style::Normal, out.scratch, n, width, "", 0, false);
        }
    }

    if (sink.rows == 0 && !sink.overflow) {
        sink.begin(Style::Normal);
        sink.end();
    }

    res.rows = sink.rows;
    res.truncated = sink.truncated;
    res.table_cut = sink.table_cut;
    return res;
}

}  // namespace mdlayout
