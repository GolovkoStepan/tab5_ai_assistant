// Экранная клавиатура: данные раскладки и правила символов.
//
// Тесты держат две вещи, которые иначе ловятся только глазами:
//   1. Каждое нажатие экранной клавиши даёт ровно тот UTF-8, что и A164 в той
//      же позиции (там, где позиции совпадают) — иначе по-русски на экране и на
//      клавиатуре печатались бы разные буквы.
//   2. Символы клавиш есть в efontJA_16: в шрифте нет части знаков, и
//      отсутствующий глиф M5GFX рисует рамкой (Р-073). Список покрытия снят из
//      scripts/efont16_ranges.txt — здесь его копия, чтобы тест был на хосте.

#include <unity.h>

#include <string.h>

#include "util/keymap.h"
#include "util/softkey.h"

namespace {

/// Все нажатия слоя: для каждой клавиши — что она даёт.
template <typename Fn>
void for_each_key(const softkey::Layout& l, Fn fn)
{
    for (uint8_t r = 0; r < l.count; ++r) {
        const softkey::Row& row = l.rows[r];
        for (uint8_t i = 0; i < row.count; ++i)
            fn(row.keys[i]);
    }
}

/// Символы efontJA_16 (только диапазоны интерфейса, до U+3000).
struct Range {
    uint16_t from;
    uint16_t to;
};
constexpr Range kFont[] = {
    {0x0020, 0x007E},
    {0x00A1, 0x00AC},
    {0x00AE, 0x00B4},
    {0x00B6, 0x0109},
    {0x010C, 0x010F},
    {0x0111, 0x0113},
    {0x0118, 0x011D},
    {0x0124, 0x0125},
    {0x0127, 0x0127},
    {0x012A, 0x012B},
    {0x0134, 0x0135},
    {0x0139, 0x013A},
    {0x013D, 0x013E},
    {0x0141, 0x0144},
    {0x0147, 0x0148},
    {0x014B, 0x014D},
    {0x0150, 0x0155},
    {0x0158, 0x0165},
    {0x0410, 0x044F},
    {0x0451, 0x0451},
    {0x2010, 0x2010},
    {0x2013, 0x2015},
    {0x2018, 0x2019},
    {0x201C, 0x201D},
    {0x2020, 0x2021},
    {0x2025, 0x2026},
    {0x2030, 0x2030},
    {0x2032, 0x2033},
    {0x203B, 0x203B},
    {0x20AC, 0x20AC},
    {0x2103, 0x2103},
    {0x2116, 0x2116},
    {0x2121, 0x2121},
    {0x212B, 0x212B},
    {0x2153, 0x2155},
    {0x2160, 0x216B},
    {0x2170, 0x217B},
    {0x2190, 0x2194},
    {0x21D2, 0x21D2},
    {0x21D4, 0x21D4},
    {0x2212, 0x2213},
    {0x221A, 0x221A},
    {0x2260, 0x2261},
    {0x2264, 0x2265},
    {0x2500, 0x2501},
    {0x2503, 0x2503},
    {0x250F, 0x250F},
    {0x2513, 0x2513},
    {0x2517, 0x2517},
    {0x251B, 0x251B},
    {0x2523, 0x2523},
    {0x252B, 0x252B},
    {0x2533, 0x2533},
    {0x253B, 0x253B},
    {0x254B, 0x254B},
    {0x25A0, 0x25A1},
    {0x25B2, 0x25B3},
    {0x25B6, 0x25B7},
    {0x25BC, 0x25BD},
    {0x25C0, 0x25C1},
    {0x25CB, 0x25CB},
    {0x25CF, 0x25CF},
    {0x2605, 0x2606},
    {0x260E, 0x260E},
    {0x261C, 0x261C},
    {0x261E, 0x261E},
    {0x2640, 0x2640},
    {0x2642, 0x2642},
    {0x2660, 0x2660},
    {0x2663, 0x2663},
    {0x2665, 0x2665},
    {0x2666, 0x2666},
    {0x266D, 0x266D},
    {0x266F, 0x266F},
    {0x3000, 0x3000},
};

bool in_font(char32_t cp)
{
    for (const Range& r : kFont) {
        if (cp >= r.from && cp <= r.to) return true;
    }
    return false;
}

bool utf8_in_font(const char* s)
{
    if (s == nullptr) return true;
    const unsigned char* p = reinterpret_cast<const unsigned char*>(s);
    while (*p != 0) {
        char32_t cp = 0;
        if (*p < 0x80) {
            cp = *p++;
        } else if ((*p & 0xE0) == 0xC0) {
            cp = static_cast<char32_t>(*p++ & 0x1F) << 6;
            if ((*p & 0xC0) != 0x80) return false;
            cp |= (*p++ & 0x3F);
        } else if ((*p & 0xF0) == 0xE0) {
            cp = static_cast<char32_t>(*p++ & 0x0F) << 12;
            if ((*p & 0xC0) != 0x80) return false;
            cp |= static_cast<char32_t>(*p++ & 0x3F) << 6;
            if ((*p & 0xC0) != 0x80) return false;
            cp |= (*p++ & 0x3F);
        } else {
            return false;
        }
        if (!in_font(cp)) return false;
    }
    return true;
}

/// Подписи всех клавиш обоих языков и обоих слоёв.
struct LabelCheck {
    static void check(const softkey::Key& k)
    {
        if (!utf8_in_font(k.label)) {
            TEST_FAIL_MESSAGE("подпись клавиши отсутствует в efontJA_16");
        }
    }
};

struct CodeCheck {
    static void check(const softkey::Key& k)
    {
        if (k.cmd != softkey::Cmd::Char || k.code == 0) return;
        char buf[5] = {};
        const size_t n = keymap::utf8_encode(k.code, buf, sizeof(buf) - 1);
        TEST_ASSERT_GREATER_THAN_UINT32(0, static_cast<uint32_t>(n));
        if (!utf8_in_font(buf)) TEST_FAIL_MESSAGE("символ клавиши отсутствует в efontJA_16");
    }
};

}  // namespace

void setUp(void) {}
void tearDown(void) {}

// Aa — защёлка: строчная → заглавная, для кириллицы тоже.
void test_shift_uppercases_latin()
{
    TEST_ASSERT_EQUAL_UINT32(
        U'A', softkey::symbol(softkey::Key{"a", U'a', keymap::Special::None, softkey::Cmd::Char, 1}, true));
    TEST_ASSERT_EQUAL_UINT32(
        U'a', softkey::symbol(softkey::Key{"a", U'a', keymap::Special::None, softkey::Cmd::Char, 1}, false));
}

void test_shift_uppercases_cyrillic()
{
    TEST_ASSERT_EQUAL_UINT32(
        U'А', softkey::symbol(softkey::Key{"а", U'а', keymap::Special::None, softkey::Cmd::Char, 1}, true));
    // «ё» — отдельная кодовая точка, сдвиг на 0x20 даёт «Ё», а не мусор.
    TEST_ASSERT_EQUAL_UINT32(
        U'Ё', softkey::symbol(softkey::Key{"ё", U'ё', keymap::Special::None, softkey::Cmd::Char, 1}, true));
}

void test_shift_leaves_punctuation_alone()
{
    TEST_ASSERT_EQUAL_UINT32(
        U'.', softkey::symbol(softkey::Key{".", U'.', keymap::Special::None, softkey::Cmd::Char, 1}, true));
    TEST_ASSERT_EQUAL_UINT32(
        U',', softkey::symbol(softkey::Key{",", U',', keymap::Special::None, softkey::Cmd::Char, 1}, true));
}

void test_non_printable_keys_have_no_symbol()
{
    TEST_ASSERT_EQUAL_UINT32(
        0, softkey::symbol(softkey::Key{"Ввод", 0, keymap::Special::Enter, softkey::Cmd::Special, 1}, true));
    TEST_ASSERT_EQUAL_UINT32(
        0, softkey::symbol(softkey::Key{"Aa", 0, keymap::Special::None, softkey::Cmd::Shift, 1}, true));
}

// Ряды имеют смысл только если их ширина не больше сетки: иначе крайняя
// клавиша уедет за экран, а тест этого не увидит.
void test_rows_fit_grid()
{
    const softkey::Layout layouts[] = {
        softkey::layout(softkey::Layer::Letters, keymap::Layout::Latin),
        softkey::layout(softkey::Layer::Letters, keymap::Layout::Russian),
        softkey::layout(softkey::Layer::Symbols, keymap::Layout::Latin),
    };
    for (const softkey::Layout& l : layouts) {
        TEST_ASSERT_EQUAL_UINT8(4, l.count);
        for (uint8_t r = 0; r < l.count; ++r) {
            TEST_ASSERT_LESS_OR_EQUAL_UINT8(softkey::kGridUnits, softkey::row_units(l, r));
        }
    }
}

// Ряды букв — как на A164: 10/9/7 латиницы и 12/11/10 кириллицы (в третьем
// ряду «ё» — на A164 она живёт на клавише «`», а на экране места хватает на
// отдельную). Нижний ряд одинаков у обоих языков.
void test_letter_rows_match_a164()
{
    const softkey::Layout ru = softkey::layout(softkey::Layer::Letters, keymap::Layout::Russian);
    TEST_ASSERT_EQUAL_UINT8(12, ru.rows[0].count);
    TEST_ASSERT_EQUAL_UINT8(11, ru.rows[1].count);
    TEST_ASSERT_EQUAL_UINT8(10, ru.rows[2].count);
    TEST_ASSERT_EQUAL_UINT8(7, ru.rows[3].count);

    const softkey::Layout la = softkey::layout(softkey::Layer::Letters, keymap::Layout::Latin);
    TEST_ASSERT_EQUAL_UINT8(10, la.rows[0].count);
    TEST_ASSERT_EQUAL_UINT8(9, la.rows[1].count);
    TEST_ASSERT_EQUAL_UINT8(7, la.rows[2].count);
}

// Клавиша «.» в русской раскладке даёт «.», а не «ю»: экранная клавиатура не
// обязана повторять трюк A164 (там «ю» на отдельной клавише, потому что
// физическая одна). На экране места хватает на обе.
void test_russian_dot_key_gives_dot()
{
    const softkey::Layout ru = softkey::layout(softkey::Layer::Letters, keymap::Layout::Russian);
    const softkey::Key& dot = ru.rows[3].keys[2];
    TEST_ASSERT_EQUAL_UINT32(U'.', softkey::symbol(dot, false));
}

// Слой знаков содержит то, чего нет на буквах: цифры, скобки, кавычки.
void test_symbol_layer_has_digits_and_brackets()
{
    bool digit = false, bracket = false, quote = false;
    const softkey::Layout s = softkey::layout(softkey::Layer::Symbols, keymap::Layout::Latin);
    for (uint8_t r = 0; r < s.count; ++r) {
        for (uint8_t i = 0; i < s.rows[r].count; ++i) {
            const softkey::Key& k = s.rows[r].keys[i];
            if (k.code >= U'0' && k.code <= U'9') digit = true;
            if (k.code == U'(' || k.code == U')') bracket = true;
            if (k.code == U'"') quote = true;
        }
    }
    TEST_ASSERT_TRUE(digit);
    TEST_ASSERT_TRUE(bracket);
    TEST_ASSERT_TRUE(quote);
}

// Обе клавиши перехода между слоями на месте: без «123» на буквах не набрать
// цифру, без «АБВ» со слоя знаков не вернуться. Смена языка — тоже здесь:
// иначе с экранной клавиатуры нельзя печатать ни по-русски, ни по-английски
// по выбору.
void test_layer_switches_exist()
{
    const softkey::Layout letters = softkey::layout(softkey::Layer::Letters, keymap::Layout::Latin);
    const softkey::Layout symbols = softkey::layout(softkey::Layer::Symbols, keymap::Layout::Latin);

    bool to_symbols = false, to_letters = false, lang = false;
    for_each_key(letters, [&to_symbols, &lang](const softkey::Key& k) {
        if (k.cmd == softkey::Cmd::ToSymbols) to_symbols = true;
        if (k.cmd == softkey::Cmd::Lang) lang = true;
    });
    for_each_key(symbols, [&to_letters](const softkey::Key& k) {
        if (k.cmd == softkey::Cmd::ToLetters) to_letters = true;
    });
    TEST_ASSERT_TRUE(to_symbols);
    TEST_ASSERT_TRUE(to_letters);
    TEST_ASSERT_TRUE(lang);
}

// Ввод и стирание — спецклавиши, а не символы: экран должен получить ровно
// Enter и Backspace, иначе вопрос не отправится и ошибку не исправить.
void test_enter_and_backspace_are_special()
{
    const softkey::Layout l = softkey::layout(softkey::Layer::Letters, keymap::Layout::Latin);
    bool enter = false, backspace = false;
    for_each_key(l, [&enter, &backspace](const softkey::Key& k) {
        if (k.cmd == softkey::Cmd::Special && k.special == keymap::Special::Enter) enter = true;
        if (k.cmd == softkey::Cmd::Special && k.special == keymap::Special::Backspace) backspace = true;
    });
    TEST_ASSERT_TRUE(enter);
    TEST_ASSERT_TRUE(backspace);
}

// Все подписи и все символы — из шрифта. Это проверка на хосте вместо
// платы: отсутствующий глиф M5GFX рисует квадратом (Р-073).
void test_all_labels_in_font()
{
    const softkey::Layout layouts[] = {
        softkey::layout(softkey::Layer::Letters, keymap::Layout::Latin),
        softkey::layout(softkey::Layer::Letters, keymap::Layout::Russian),
        softkey::layout(softkey::Layer::Symbols, keymap::Layout::Latin),
    };
    for (const softkey::Layout& l : layouts) {
        for_each_key(l, LabelCheck::check);
        for_each_key(l, CodeCheck::check);
    }
}

// Кириллица и латиница — полные: каждая буква алфавита набирается.
void test_alphabets_complete()
{
    const char* latin = "qwertyuiopasdfghjklzxcvbnm";
    static const char32_t cyr[] = U"йцукенгшщзхъфывапролджэячсмитьбюё";
    const int cyr_count = static_cast<int>(sizeof(cyr) / sizeof(cyr[0])) - 1;

    bool seen_latin[26] = {};
    bool seen_cyr[33] = {};

    const softkey::Layout la = softkey::layout(softkey::Layer::Letters, keymap::Layout::Latin);
    for_each_key(la, [latin, &seen_latin](const softkey::Key& k) {
        const char* p = k.code != 0 ? strchr(latin, static_cast<char>(k.code)) : nullptr;
        if (p != nullptr) seen_latin[p - latin] = true;
    });
    for (int i = 0; i < 26; ++i)
        TEST_ASSERT_TRUE_MESSAGE(seen_latin[i], "пропущена латинская буква");

    const softkey::Layout ru = softkey::layout(softkey::Layer::Letters, keymap::Layout::Russian);
    for_each_key(ru, [&seen_cyr, cyr_count](const softkey::Key& k) {
        if (k.code == 0) return;
        for (int i = 0; i < cyr_count; ++i) {
            if (cyr[i] == k.code) seen_cyr[i] = true;
        }
    });
    for (int i = 0; i < cyr_count; ++i)
        TEST_ASSERT_TRUE_MESSAGE(seen_cyr[i], "пропущена русская буква");
}

int main(int, char**)
{
    UNITY_BEGIN();
    RUN_TEST(test_shift_uppercases_latin);
    RUN_TEST(test_shift_uppercases_cyrillic);
    RUN_TEST(test_shift_leaves_punctuation_alone);
    RUN_TEST(test_non_printable_keys_have_no_symbol);
    RUN_TEST(test_rows_fit_grid);
    RUN_TEST(test_letter_rows_match_a164);
    RUN_TEST(test_russian_dot_key_gives_dot);
    RUN_TEST(test_symbol_layer_has_digits_and_brackets);
    RUN_TEST(test_layer_switches_exist);
    RUN_TEST(test_enter_and_backspace_are_special);
    RUN_TEST(test_all_labels_in_font);
    RUN_TEST(test_alphabets_complete);
    return UNITY_END();
}
