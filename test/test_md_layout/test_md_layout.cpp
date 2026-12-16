/*
 * Тесты раскладки markdown в визуальные строки экрана.
 *
 * Здесь проверяется то, что на плате ищут глазами и не всегда находят:
 * сколько строк занял документ, какой стиль у строки, ровно ли влезла таблица
 * в ширину, не потерялся ли текст при переносе и не разрезалась ли кириллица
 * пополам. Поэтому — десятки проверок на хосте.
 */

#include <string.h>

#include <unity.h>

#include "util/md_layout.h"

void setUp(void) {}
void tearDown(void) {}

namespace {

// Буферы статические: документ может быть большим, а стек теста не резиновый.
constexpr size_t kLineCap = 512;
constexpr size_t kTextCap = 16 * 1024;
constexpr size_t kScratchCap = 4 * 1024;

mdlayout::Line g_lines[kLineCap];
char g_text[kTextCap];
char g_scratch[kScratchCap];
mdlayout::Buffers g_buf{g_lines, kLineCap, g_text, kTextCap, g_scratch, kScratchCap};

mdlayout::Result run(const char* src, size_t width)
{
    return mdlayout::layout(src, src != nullptr ? strlen(src) : 0, width, g_buf);
}

const char* row_text(size_t i)
{
    return g_text + g_lines[i].offset;
}

/// Ширина строки в столбцах экрана: символы U+3000 и выше — по два, прочие — по одному.
size_t columns(const char* s)
{
    const unsigned char* p = reinterpret_cast<const unsigned char*>(s);
    size_t cols = 0;
    while (*p != 0) {
        size_t n = 1;
        uint32_t cp = *p;
        if ((*p & 0xE0) == 0xC0) {
            n = 2;
            cp = *p & 0x1F;
        } else if ((*p & 0xF0) == 0xE0) {
            n = 3;
            cp = *p & 0x0F;
        } else if ((*p & 0xF8) == 0xF0) {
            n = 4;
            cp = *p & 0x07;
        }
        for (size_t i = 1; i < n; ++i)
            cp = (cp << 6) | (p[i] & 0x3F);
        cols += cp >= 0x3000 ? 2 : 1;
        p += n;
    }
    return cols;
}

void assert_style(size_t i, mdlayout::Style style)
{
    TEST_ASSERT_EQUAL_UINT(static_cast<unsigned>(style), g_lines[i].style);
}

void assert_row(size_t i, mdlayout::Style style, const char* expected)
{
    assert_style(i, style);
    TEST_ASSERT_EQUAL_STRING(expected, row_text(i));
}

}  // namespace

// --- Пустое и простое -------------------------------------------------------

void test_empty_is_one_row()
{
    const mdlayout::Result r = run("", 40);
    TEST_ASSERT_EQUAL_UINT(1, r.rows);
    TEST_ASSERT_FALSE(r.truncated);
    assert_row(0, mdlayout::Style::Normal, "");
}

void test_null_src_is_one_row()
{
    const mdlayout::Result r = run(nullptr, 40);
    TEST_ASSERT_EQUAL_UINT(1, r.rows);
    assert_row(0, mdlayout::Style::Normal, "");
}

void test_plain_lines_kept()
{
    const mdlayout::Result r = run("первая\nвторая", 40);
    TEST_ASSERT_EQUAL_UINT(2, r.rows);
    assert_row(0, mdlayout::Style::Normal, "первая");
    assert_row(1, mdlayout::Style::Normal, "вторая");
}

void test_blank_line_is_empty_row()
{
    const mdlayout::Result r = run("а\n\nб", 40);
    TEST_ASSERT_EQUAL_UINT(3, r.rows);
    assert_row(1, mdlayout::Style::Normal, "");
}

// --- Заголовки --------------------------------------------------------------

void test_headings_levels_and_text()
{
    const mdlayout::Result r = run("# Один\n## Два\n### Три\n#### Четыре", 40);
    TEST_ASSERT_EQUAL_UINT(4, r.rows);
    assert_row(0, mdlayout::Style::Heading1, "Один");
    assert_row(1, mdlayout::Style::Heading2, "Два");
    assert_row(2, mdlayout::Style::Heading3, "Три");
    assert_row(3, mdlayout::Style::Heading3, "Четыре");
}

void test_heading_closing_hashes_removed()
{
    TEST_ASSERT_EQUAL_UINT(1, run("## Сброс фильтра ##", 40).rows);
    assert_row(0, mdlayout::Style::Heading2, "Сброс фильтра");
}

void test_hash_inside_line_is_not_heading()
{
    const mdlayout::Result r = run("язык C# и пункт №5", 40);
    TEST_ASSERT_EQUAL_UINT(1, r.rows);
    assert_row(0, mdlayout::Style::Normal, "язык C# и пункт №5");
}

void test_heading_inline_markup_removed()
{
    run("# **Важно** и `код`", 40);
    assert_row(0, mdlayout::Style::Heading1, "Важно и код");
}

void test_long_heading_wraps()
{
    const mdlayout::Result r = run("# один два три четыре", 10);
    TEST_ASSERT_EQUAL_UINT(2, r.rows);
    assert_row(0, mdlayout::Style::Heading1, "один два");
    assert_row(1, mdlayout::Style::Heading1, "три четыре");
}

// --- Списки -----------------------------------------------------------------

void test_bullets_use_dot_and_indent()
{
    const mdlayout::Result r = run("- первый\n  - вложенный\n1. нумерованный\n10) ещё", 40);
    TEST_ASSERT_EQUAL_UINT(4, r.rows);
    assert_row(0, mdlayout::Style::ListItem, "• первый");
    assert_row(1, mdlayout::Style::ListItem, "  • вложенный");
    assert_row(2, mdlayout::Style::ListItem, "1. нумерованный");
    assert_row(3, mdlayout::Style::ListItem, "10. ещё");
}

void test_list_continuation_is_indented()
{
    const mdlayout::Result r = run("- один два три четыре пять", 12);
    TEST_ASSERT_EQUAL_UINT(3, r.rows);
    assert_row(0, mdlayout::Style::ListItem, "• один два");
    assert_row(1, mdlayout::Style::ListItem, "  три четыре");
    assert_row(2, mdlayout::Style::ListItem, "  пять");
}

void test_star_and_plus_are_bullets()
{
    run("* раз\n+ два", 40);
    assert_row(0, mdlayout::Style::ListItem, "• раз");
    assert_row(1, mdlayout::Style::ListItem, "• два");
}

// --- Цитаты -----------------------------------------------------------------

void test_quote_has_bar()
{
    const mdlayout::Result r = run("> цитата\n>> вложенная", 40);
    TEST_ASSERT_EQUAL_UINT(2, r.rows);
    assert_row(0, mdlayout::Style::Quote, "│ цитата");
    assert_row(1, mdlayout::Style::Quote, "│ │ вложенная");
}

void test_quote_wraps_with_bar_repeated()
{
    const mdlayout::Result r = run("> один два три четыре", 12);
    TEST_ASSERT_EQUAL_UINT(2, r.rows);
    assert_row(0, mdlayout::Style::Quote, "│ один два");
    assert_row(1, mdlayout::Style::Quote, "│ три четыре");
}

// --- Код --------------------------------------------------------------------

void test_code_block_keeps_spaces_and_tabs()
{
    const mdlayout::Result r = run("до\n```\nint x = 1;\n\tif (x) {\n\n}\n```\nпосле", 40);
    TEST_ASSERT_EQUAL_UINT(6, r.rows);
    assert_row(0, mdlayout::Style::Normal, "до");
    assert_row(1, mdlayout::Style::Code, "int x = 1;");
    assert_row(2, mdlayout::Style::Code, "    if (x) {");
    assert_row(3, mdlayout::Style::Code, "");
    assert_row(4, mdlayout::Style::Code, "}");
    assert_row(5, mdlayout::Style::Normal, "после");
}

void test_code_is_not_reformatted_inline()
{
    const mdlayout::Result r = run("```\n**не жирный** [x](y)\n```", 40);
    TEST_ASSERT_EQUAL_UINT(1, r.rows);
    assert_row(0, mdlayout::Style::Code, "**не жирный** [x](y)");
}

void test_code_wraps_hard_at_width()
{
    const mdlayout::Result r = run("```\n0123456789ABCDEF\n```", 8);
    TEST_ASSERT_EQUAL_UINT(2, r.rows);
    assert_row(0, mdlayout::Style::Code, "01234567");
    assert_row(1, mdlayout::Style::Code, "89ABCDEF");
}

void test_tilde_fence()
{
    const mdlayout::Result r = run("~~~\nкод\n~~~", 40);
    TEST_ASSERT_EQUAL_UINT(1, r.rows);
    assert_row(0, mdlayout::Style::Code, "код");
}

/// `~~~текст~~~` на одной строке — зачёркнутый текст, а не ограда кода:
/// иначе незакрытая ограда съела бы остаток документа.
void test_strikethrough_inline_not_fence()
{
    const mdlayout::Result r = run("~~~зачёркнутый текст~~~\nпосле", 40);
    TEST_ASSERT_EQUAL_UINT(2, r.rows);
    assert_row(0, mdlayout::Style::Normal, "зачёркнутый текст");
    assert_row(1, mdlayout::Style::Normal, "после");
}

// --- Линия ------------------------------------------------------------------

void test_rule_is_full_width()
{
    const mdlayout::Result r = run("---\n***\n___", 10);
    TEST_ASSERT_EQUAL_UINT(3, r.rows);
    assert_style(0, mdlayout::Style::Rule);
    assert_style(1, mdlayout::Style::Rule);
    assert_style(2, mdlayout::Style::Rule);
    TEST_ASSERT_EQUAL_UINT(10, columns(row_text(0)));
}

// --- Таблицы ----------------------------------------------------------------

void test_table_has_borders_and_alignment()
{
    const char* src =
        "| Прибор | Срок |\n"
        "|---|---|\n"
        "| Очиститель | 6 мес |\n";
    const mdlayout::Result r = run(src, 40);
    TEST_ASSERT_EQUAL_UINT(5, r.rows);
    TEST_ASSERT_FALSE(r.truncated);
    assert_row(0, mdlayout::Style::TableBorder, "┌────────────┬───────┐");
    assert_row(1, mdlayout::Style::TableHeader, "│ Прибор     │ Срок  │");
    assert_row(2, mdlayout::Style::TableBorder, "├────────────┼───────┤");
    assert_row(3, mdlayout::Style::TableCell, "│ Очиститель │ 6 мес │");
    assert_row(4, mdlayout::Style::TableBorder, "└────────────┴───────┘");
}

void test_table_without_outer_pipes()
{
    const char* src = "a | b\n---|---\n1 | 2\n";
    const mdlayout::Result r = run(src, 20);
    TEST_ASSERT_EQUAL_UINT(5, r.rows);
    assert_row(1, mdlayout::Style::TableHeader, "│ a   │ b   │");
    assert_row(3, mdlayout::Style::TableCell, "│ 1   │ 2   │");
}

void test_table_align_colon()
{
    const char* src =
        "| лево | центр | право |\n"
        "| :--- | :---: | ---: |\n"
        "| 1 | 2 | 3 |\n";
    run(src, 40);
    assert_row(1, mdlayout::Style::TableHeader, "│ лево │ центр │ право │");
    assert_row(3, mdlayout::Style::TableCell, "│ 1    │   2   │     3 │");
}

void test_table_cell_wraps_inside_column()
{
    const char* src =
        "| Имя | Описание |\n"
        "|---|---|\n"
        "| A | очень длинное описание ячейки |\n";
    const mdlayout::Result r = run(src, 20);
    // Таблица сжимается под экран: широкая колонка уже текста, ячейка
    // переносится на несколько строк, и каждая строка остаётся в рамках.
    TEST_ASSERT_GREATER_THAN(5, r.rows);
    for (size_t i = 0; i < r.rows; ++i) {
        TEST_ASSERT_LESS_OR_EQUAL_UINT(20, columns(row_text(i)));
    }
    assert_style(3, mdlayout::Style::TableCell);
    assert_row(3, mdlayout::Style::TableCell, "│ A   │ очень      │");
}

void test_table_fits_width_and_then_shrinks()
{
    const char* src =
        "| A | B |\n"
        "|---|---|\n"
        "| 1 | 2 |\n";
    const mdlayout::Result r = run(src, 13);
    TEST_ASSERT_EQUAL_UINT(5, r.rows);
    for (size_t i = 0; i < 5; ++i)
        TEST_ASSERT_EQUAL_UINT(13, columns(row_text(i)));
}

void test_inline_strikethrough_removed()
{
    const mdlayout::Result r = run("до ~~зачёркнутый текст~~ после", 40);
    TEST_ASSERT_EQUAL_UINT(1, r.rows);
    assert_row(0, mdlayout::Style::Normal, "до зачёркнутый текст после");
    TEST_ASSERT_EQUAL_UINT(1, run("10~20 градусов", 40).rows);
    assert_row(0, mdlayout::Style::Normal, "10~20 градусов");
}

void test_checklist_markers()
{
    const mdlayout::Result r = run("- [x] Сделано\n- [ ] Не сделано\n- [X] Тоже\n   1. [x] Подшаг", 40);
    TEST_ASSERT_EQUAL_UINT(4, r.rows);
    assert_row(0, mdlayout::Style::ListItem, "✓ Сделано");
    assert_row(1, mdlayout::Style::ListItem, "□ Не сделано");
    assert_row(2, mdlayout::Style::ListItem, "✓ Тоже");
    // Нумерованный чек-лист маркером списка не является: остаётся как есть.
    assert_row(3, mdlayout::Style::ListItem, "   1. [x] Подшаг");
}

void test_inline_markup_inside_table_removed()
{
    const char* src =
        "| Ссылка | Статус |\n"
        "|---|---|\n"
        "| [mi.com](https://mi.com) | **ок** |\n";
    run(src, 40);
    assert_row(3, mdlayout::Style::TableCell, "│ mi.com │ ок     │");
}

void test_missing_cells_are_empty()
{
    const char* src =
        "| A | B |\n"
        "|---|---|\n"
        "| 1 |\n";
    const mdlayout::Result r = run(src, 20);
    TEST_ASSERT_EQUAL_UINT(5, r.rows);
    assert_row(3, mdlayout::Style::TableCell, "│ 1   │     │");
}

void test_too_many_columns_truncated_flag()
{
    const char* src =
        "| a | b | c | d | e | f | g | h |\n"
        "|---|---|---|---|---|---|---|---|\n"
        "| 1 | 2 | 3 | 4 | 5 | 6 | 7 | 8 |\n";
    const mdlayout::Result r = run(src, 12);
    TEST_ASSERT_TRUE(r.truncated);
    TEST_ASSERT_GREATER_THAN(0, r.rows);
    for (size_t i = 0; i < r.rows; ++i)
        TEST_ASSERT_LESS_OR_EQUAL_UINT(12, columns(row_text(i)));
}

void test_not_a_table_without_separator()
{
    const mdlayout::Result r = run("| a | b |\nобычная строка\n", 40);
    TEST_ASSERT_EQUAL_UINT(2, r.rows);
    for (size_t i = 0; i < r.rows; ++i)
        assert_style(i, mdlayout::Style::Normal);
}

// --- Перенос и UTF-8 --------------------------------------------------------

void test_long_line_wraps_by_words()
{
    const mdlayout::Result r = run("один два три четыре", 10);
    // «один два» — 8 столбцов, «три» уже не влезает (8+1+3=12), а «три четыре»
    // ровно 10 — две строки.
    TEST_ASSERT_EQUAL_UINT(2, r.rows);
    assert_row(0, mdlayout::Style::Normal, "один два");
    assert_row(1, mdlayout::Style::Normal, "три четыре");
}

void test_cyrillic_not_split()
{
    const mdlayout::Result r = run("шшшшшшшшшшшш", 5);
    TEST_ASSERT_EQUAL_UINT(3, r.rows);
    assert_row(0, mdlayout::Style::Normal, "шшшшш");
    assert_row(2, mdlayout::Style::Normal, "шш");
}

void test_inline_link_becomes_text()
{
    const mdlayout::Result r = run("см. [mi.com](https://mi.com/x) тут", 40);
    TEST_ASSERT_EQUAL_UINT(1, r.rows);
    assert_row(0, mdlayout::Style::Normal, "см. mi.com тут");
}

void test_buffer_overflow_reports_truncated()
{
    mdlayout::Line lines[2];
    char text[32];
    char scratch[64];
    mdlayout::Buffers small{lines, 2, text, sizeof(text), scratch, sizeof(scratch)};
    for (size_t i = 0; i < 2; ++i)
        lines[i] = mdlayout::Line{};
    const mdlayout::Result r = mdlayout::layout("раз\nдва\nтри", 0, 40, small);
    TEST_ASSERT_TRUE(r.truncated);
    TEST_ASSERT_EQUAL_UINT(2, r.rows);
    TEST_ASSERT_EQUAL_STRING("раз", small.text + lines[0].offset);
    TEST_ASSERT_EQUAL_STRING("два", small.text + lines[1].offset);
}

void test_null_buffers_do_not_crash()
{
    mdlayout::Buffers empty{};
    const mdlayout::Result r = mdlayout::layout("текст", 0, 40, empty);
    TEST_ASSERT_EQUAL_UINT(0, r.rows);
}

void test_width_one_still_wraps()
{
    const mdlayout::Result r = run("аб", 1);
    TEST_ASSERT_EQUAL_UINT(2, r.rows);
    assert_row(0, mdlayout::Style::Normal, "а");
    assert_row(1, mdlayout::Style::Normal, "б");
}

void test_table_cut_reported_separately()
{
    const char* src = "| a | b | c |\n|---|---|---|\n| 1 | 2 | 3 |\n";
    const mdlayout::Result r = run(src, 10);
    TEST_ASSERT_TRUE(r.table_cut);
    TEST_ASSERT_TRUE(r.truncated);
}

void test_table_more_than_eight_columns_reported()
{
    const char* src =
        "| a | b | c | d | e | f | g | h | i |\n"
        "|---|---|---|---|---|---|---|---|---|\n"
        "| 1 | 2 | 3 | 4 | 5 | 6 | 7 | 8 | 9 |\n";
    const mdlayout::Result r = run(src, 120);
    TEST_ASSERT_TRUE(r.table_cut);
    TEST_ASSERT_EQUAL_UINT(5, r.rows);
}

void test_unclosed_fence_runs_to_end()
{
    const mdlayout::Result r = run("```\nкод\nещё", 40);
    TEST_ASSERT_EQUAL_UINT(2, r.rows);
    assert_row(0, mdlayout::Style::Code, "код");
    assert_row(1, mdlayout::Style::Code, "ещё");
}

void test_too_long_line_shows_start_without_cutting_utf8()
{
    mdlayout::Line lines[4];
    char text[128];
    char scratch[10];
    mdlayout::Buffers small{lines, 4, text, sizeof(text), scratch, sizeof(scratch)};
    const mdlayout::Result r = mdlayout::layout("абвгдеёжзийклмноп", 0, 40, small);
    TEST_ASSERT_EQUAL_UINT(1, r.rows);
    TEST_ASSERT_EQUAL_STRING("абвг", small.text + lines[0].offset);
}

int main(int, char**)
{
    UNITY_BEGIN();
    RUN_TEST(test_empty_is_one_row);
    RUN_TEST(test_null_src_is_one_row);
    RUN_TEST(test_plain_lines_kept);
    RUN_TEST(test_blank_line_is_empty_row);
    RUN_TEST(test_headings_levels_and_text);
    RUN_TEST(test_heading_closing_hashes_removed);
    RUN_TEST(test_hash_inside_line_is_not_heading);
    RUN_TEST(test_heading_inline_markup_removed);
    RUN_TEST(test_long_heading_wraps);
    RUN_TEST(test_bullets_use_dot_and_indent);
    RUN_TEST(test_list_continuation_is_indented);
    RUN_TEST(test_star_and_plus_are_bullets);
    RUN_TEST(test_quote_has_bar);
    RUN_TEST(test_quote_wraps_with_bar_repeated);
    RUN_TEST(test_code_block_keeps_spaces_and_tabs);
    RUN_TEST(test_code_is_not_reformatted_inline);
    RUN_TEST(test_code_wraps_hard_at_width);
    RUN_TEST(test_tilde_fence);
    RUN_TEST(test_strikethrough_inline_not_fence);
    RUN_TEST(test_rule_is_full_width);
    RUN_TEST(test_table_has_borders_and_alignment);
    RUN_TEST(test_table_without_outer_pipes);
    RUN_TEST(test_table_align_colon);
    RUN_TEST(test_table_cell_wraps_inside_column);
    RUN_TEST(test_table_fits_width_and_then_shrinks);
    RUN_TEST(test_inline_strikethrough_removed);
    RUN_TEST(test_checklist_markers);
    RUN_TEST(test_inline_markup_inside_table_removed);
    RUN_TEST(test_missing_cells_are_empty);
    RUN_TEST(test_too_many_columns_truncated_flag);
    RUN_TEST(test_table_cut_reported_separately);
    RUN_TEST(test_table_more_than_eight_columns_reported);
    RUN_TEST(test_not_a_table_without_separator);
    RUN_TEST(test_unclosed_fence_runs_to_end);
    RUN_TEST(test_long_line_wraps_by_words);
    RUN_TEST(test_cyrillic_not_split);
    RUN_TEST(test_inline_link_becomes_text);
    RUN_TEST(test_too_long_line_shows_start_without_cutting_utf8);
    RUN_TEST(test_buffer_overflow_reports_truncated);
    RUN_TEST(test_null_buffers_do_not_crash);
    RUN_TEST(test_width_one_still_wraps);
    return UNITY_END();
}
