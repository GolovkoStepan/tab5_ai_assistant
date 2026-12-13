// Проверка геометрии частичной перерисовки строки статуса.
//
// Правило найено приёмкой (мерцание в записи и озвучке, Р-072). Ошибка в нём
// не видна на коротких строках и не видна глазами вообще: стёртый чужой текст
// исчезает на один кадр и появляется снова при следующем обновлении.

#include <unity.h>

#include "util/status_line.h"

namespace {

constexpr int kXLeft = 16;
constexpr int kXRight = 1264;

statusline::Plan p(int old_l, int new_l, int old_r, int new_r)
{
    return statusline::plan(kXLeft, kXRight, old_l, new_l, old_r, new_r);
}

}  // namespace

/// Строка не изменилась — стирать нечего.
void test_nothing_changed()
{
    const statusline::Plan out = p(100, 100, 200, 200);
    TEST_ASSERT_EQUAL_INT(0, out.left_tail.w);
    TEST_ASSERT_EQUAL_INT(0, out.right_tail.w);
}

/// Левый текст укоротился: хвост правее нового текста.
void test_left_shrinks()
{
    const statusline::Plan out = p(120, 80, 200, 200);
    TEST_ASSERT_EQUAL_INT(kXLeft + 80, out.left_tail.x);
    TEST_ASSERT_EQUAL_INT(40, out.left_tail.w);
}

/// Левый текст вырос: стирать нечего, новый текст накрыл старый.
void test_left_grows()
{
    const statusline::Plan out = p(80, 120, 200, 200);
    TEST_ASSERT_EQUAL_INT(0, out.left_tail.w);
}

/// Правый текст укоротился: хвост освобождается слева от нового.
void test_right_shrinks()
{
    const statusline::Plan out = p(100, 100, 300, 200);
    TEST_ASSERT_EQUAL_INT(kXRight - 300, out.right_tail.x);
    TEST_ASSERT_EQUAL_INT(100, out.right_tail.w);
}

/// Правый текст вырос: новый накрыл старый, стирать нечего.
void test_right_grows()
{
    const statusline::Plan out = p(100, 100, 200, 300);
    TEST_ASSERT_EQUAL_INT(0, out.right_tail.w);
}

/// Хвост левого блока не залезает на правый: стираем только до его начала.
///
/// Длинная запись («запись 20 с [||||||||||] Ctrl+E — стоп», ~900 px) укоротилась
/// до «говорю 40 %», а правый блок начинается на 1000. Без ограничения стёрли
/// бы цифры правого блока.
void test_left_tail_stops_at_right_block()
{
    // Правый блок занимает последние 200 px и начинается на 1000.
    const int right_start = 1000;
    const statusline::Plan out = statusline::plan(kXLeft, right_start + 200, 1100, 384, 200, 200);
    TEST_ASSERT_EQUAL_INT(kXLeft + 384, out.left_tail.x);
    TEST_ASSERT_EQUAL_INT(right_start - (kXLeft + 384), out.left_tail.w);
}

/// Хвост правого блока не залезает на левый.
void test_right_tail_stops_at_left_block()
{
    // Новый левый текст кончается на 600, новый правый занимает всё до конца.
    const int left_end = 600;
    const statusline::Plan out = statusline::plan(kXLeft, kXRight, left_end - kXLeft, left_end - kXLeft, 600, 600);
    TEST_ASSERT_EQUAL_INT(0, out.right_tail.w);
}

/// Оба блока укоротились одновременно — два хвоста, и они не пересекаются.
void test_both_shrink_no_overlap()
{
    const statusline::Plan out = p(300, 100, 300, 100);
    TEST_ASSERT_EQUAL_INT(200, out.left_tail.w);
    TEST_ASSERT_EQUAL_INT(200, out.right_tail.w);
    TEST_ASSERT_TRUE(out.left_tail.x + out.left_tail.w <= out.right_tail.x);
}

/// Пустой статус: прежний текст стёрт целиком.
void test_cleared()
{
    const statusline::Plan out = p(200, 0, 300, 0);
    TEST_ASSERT_EQUAL_INT(kXLeft, out.left_tail.x);
    TEST_ASSERT_EQUAL_INT(200, out.left_tail.w);
    TEST_ASSERT_EQUAL_INT(kXRight - 300, out.right_tail.x);
    TEST_ASSERT_EQUAL_INT(300, out.right_tail.w);
}

/// Строки не помещаются в поле — хвосты не должны выходить за края.
void test_no_negative_or_overflow()
{
    const statusline::Plan out = p(5000, 100, 5000, 100);
    TEST_ASSERT_TRUE(out.left_tail.x >= kXLeft);
    TEST_ASSERT_TRUE(out.right_tail.x >= kXLeft);
    TEST_ASSERT_TRUE(out.left_tail.x + out.left_tail.w <= kXRight);
    TEST_ASSERT_TRUE(out.right_tail.x + out.right_tail.w <= kXRight);
}

int main(int, char**)
{
    UNITY_BEGIN();

    RUN_TEST(test_nothing_changed);
    RUN_TEST(test_left_shrinks);
    RUN_TEST(test_left_grows);
    RUN_TEST(test_right_shrinks);
    RUN_TEST(test_right_grows);
    RUN_TEST(test_left_tail_stops_at_right_block);
    RUN_TEST(test_right_tail_stops_at_left_block);
    RUN_TEST(test_both_shrink_no_overlap);
    RUN_TEST(test_cleared);
    RUN_TEST(test_no_negative_or_overflow);

    return UNITY_END();
}
