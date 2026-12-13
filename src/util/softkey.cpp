// Данные экранной клавиатуры. Подробности — include/util/softkey.h.

#include "util/softkey.h"

namespace softkey {
namespace {

// Обозначения клавиш, которых нет в таблице букв.
constexpr keymap::Special kNone = keymap::Special::None;

/// Печатная клавиша шириной в одну единицу.
constexpr Key ch(const char* label, char32_t code)
{
    return Key{label, code, keymap::Special::None, Cmd::Char, 1};
}

/// Печатная клавиша нестандартной ширины (пробел).
constexpr Key chw(const char* label, char32_t code, uint8_t w)
{
    return Key{label, code, keymap::Special::None, Cmd::Char, w};
}

/// Служебная клавиша.
constexpr Key sp(const char* label, keymap::Special s, uint8_t w = 1)
{
    return Key{label, 0, s, Cmd::Special, w};
}

/// Служебная клавиша-команда слоя или защёлки.
constexpr Key cmd(const char* label, Cmd c, uint8_t w = 1)
{
    return Key{label, 0, keymap::Special::None, c, w};
}

// --- Буквы ----------------------------------------------------------------
//
// Порядок повторяет A164 построчно, чтобы пальцы, знающие клавиатуру, не
// переучивались. Подписи — заглавными: Aa меняет регистр ввода, а не надписи
// (как на экранных клавиатурах телефонов).

constexpr Key kLatin0[] = {
    ch("q", U'q'),
    ch("w", U'w'),
    ch("e", U'e'),
    ch("r", U'r'),
    ch("t", U't'),
    ch("y", U'y'),
    ch("u", U'u'),
    ch("i", U'i'),
    ch("o", U'o'),
    ch("p", U'p'),
};
constexpr Key kLatin1[] = {
    ch("a", U'a'),
    ch("s", U's'),
    ch("d", U'd'),
    ch("f", U'f'),
    ch("g", U'g'),
    ch("h", U'h'),
    ch("j", U'j'),
    ch("k", U'k'),
    ch("l", U'l'),
};
constexpr Key kLatin2[] = {
    ch("z", U'z'),
    ch("x", U'x'),
    ch("c", U'c'),
    ch("v", U'v'),
    ch("b", U'b'),
    ch("n", U'n'),
    ch("m", U'm'),
};

constexpr Key kRu0[] = {
    ch("й", U'й'),
    ch("ц", U'ц'),
    ch("у", U'у'),
    ch("к", U'к'),
    ch("е", U'е'),
    ch("н", U'н'),
    ch("г", U'г'),
    ch("ш", U'ш'),
    ch("щ", U'щ'),
    ch("з", U'з'),
    ch("х", U'х'),
    ch("ъ", U'ъ'),
};
constexpr Key kRu1[] = {
    ch("ф", U'ф'),
    ch("ы", U'ы'),
    ch("в", U'в'),
    ch("а", U'а'),
    ch("п", U'п'),
    ch("р", U'р'),
    ch("о", U'о'),
    ch("л", U'л'),
    ch("д", U'д'),
    ch("ж", U'ж'),
    ch("э", U'э'),
};
constexpr Key kRu2[] = {
    ch("я", U'я'),
    ch("ч", U'ч'),
    ch("с", U'с'),
    ch("м", U'м'),
    ch("и", U'и'),
    ch("т", U'т'),
    ch("ь", U'ь'),
    ch("б", U'б'),
    ch("ю", U'ю'),
    ch("ё", U'ё'),
};

/// Служебный ряд букв: Aa, слой знаков, точка, пробел, стирание, ввод.
///
/// Ширины дают ровно 12 единиц — столько же, сколько в самом длинном ряду
/// букв, поэтому колонки нижнего ряда не съезжают относительно верхних.
constexpr Key kLettersBottom[] = {
    cmd("Aa", Cmd::Shift),
    cmd("123", Cmd::ToSymbols),
    ch(".", U'.'),
    chw("пробел", U' ', 4),
    sp("Стереть", keymap::Special::Backspace, 2),
    sp("Ввод", keymap::Special::Enter, 2),
    cmd("ЯЗ", Cmd::Lang),
};

constexpr Row kLatinRows[] = {
    {kLatin0, 10},
    {kLatin1, 9},
    {kLatin2, 7},
    {kLettersBottom, 7},
};
constexpr Row kRuRows[] = {
    {kRu0, 12},
    {kRu1, 11},
    {kRu2, 10},
    {kLettersBottom, 7},
};

constexpr Layout kLatin = {kLatinRows, 4};
constexpr Layout kRussian = {kRuRows, 4};

// --- Цифры и знаки --------------------------------------------------------
//
// Один слой на оба языка: знаки от языка не зависят, а цифры нужны ровно те,
// что на A164. Все подписи — в efontJA_16 (таблицу покрытия проверяет
// scripts/check_font_glyphs.py).

constexpr Key kSym0[] = {
    ch("1", U'1'),
    ch("2", U'2'),
    ch("3", U'3'),
    ch("4", U'4'),
    ch("5", U'5'),
    ch("6", U'6'),
    ch("7", U'7'),
    ch("8", U'8'),
    ch("9", U'9'),
    ch("0", U'0'),
};
constexpr Key kSym1[] = {
    ch("-", U'-'),
    ch("_", U'_'),
    ch("=", U'='),
    ch("+", U'+'),
    ch("!", U'!'),
    ch("?", U'?'),
    ch("@", U'@'),
    ch("#", U'#'),
    ch("$", U'$'),
    ch("%", U'%'),
};
constexpr Key kSym2[] = {
    ch("(", U'('),
    ch(")", U')'),
    ch("[", U'['),
    ch("]", U']'),
    ch("{", U'{'),
    ch("}", U'}'),
    ch("/", U'/'),
    ch("\\", U'\\'),
    ch(":", U':'),
    ch(";", U';'),
    ch("'", U'\''),
    ch("\"", U'"'),
};
constexpr Key kSymBottom[] = {
    cmd("АБВ", Cmd::ToLetters),
    ch(",", U','),
    ch(".", U'.'),
    chw("пробел", U' ', 4),
    sp("Стереть", keymap::Special::Backspace, 2),
    sp("Ввод", keymap::Special::Enter, 2),
    cmd("ЯЗ", Cmd::Lang),
};

constexpr Row kSymRows[] = {
    {kSym0, 10},
    {kSym1, 10},
    {kSym2, 12},
    {kSymBottom, 7},
};

constexpr Layout kSymbols = {kSymRows, 4};

}  // namespace

Layout layout(Layer layer, keymap::Layout lang)
{
    if (layer == Layer::Symbols) return kSymbols;
    return lang == keymap::Layout::Russian ? kRussian : kLatin;
}

char32_t symbol(const Key& key, bool shift)
{
    if (key.cmd != Cmd::Char) return 0;
    char32_t cp = key.code;
    if (!shift) return cp;

    // Заглавная — сдвиг кодовой точки на 0x20. Это верно для латиницы
    // (a..z → A..Z, 0x20) и для основной кириллицы (а..я → А..Я, 0x20), но
    // НЕ для «ё»: она вынесена в отдельный блок (ё U+0451, Ё U+0401), и там
    // разница 0x50. Сдвинуть её на 0x20 значило бы получить «б» вместо «Ё».
    if (cp == U'ё') return U'Ё';
    if ((cp >= U'a' && cp <= U'z') || (cp >= U'а' && cp <= U'я')) return cp - 0x20;
    return cp;
}

uint8_t row_units(Layout l, uint8_t row)
{
    if (row >= l.count) return 0;
    const Row& r = l.rows[row];
    uint16_t sum = 0;
    for (uint8_t i = 0; i < r.count; ++i)
        sum += r.keys[i].width;
    return static_cast<uint8_t>(sum > 255 ? 255 : sum);
}

}  // namespace softkey
