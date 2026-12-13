#include "util/status_line.h"

namespace statusline {
namespace {

/// Непокрытая часть ЛЕВОГО (прижатого влево) текста.
///
/// Прежний текст занимал [start, start+old_w), новый — [start, start+new_w).
/// Если новый короче, открытый кусок — справа: [start+new_w, start+old_w).
Rect left_gap(int start, int old_w, int new_w, int keep_lo, int keep_hi)
{
    const int from = start + new_w;
    const int to = start + old_w;

    int lo = from > keep_lo ? from : keep_lo;
    int hi = to < keep_hi ? to : keep_hi;
    if (hi <= lo) return Rect{};
    return Rect{lo, hi - lo};
}

/// Непокрытая часть ПРАВОГО (прижатого вправо) текста.
///
/// Прежний текст занимал [x_right-old_w, x_right), новый — [x_right-new_w,
/// x_right). Если новый короче, открытый кусок — СЛЕВА от него:
/// [x_right-old_w, x_right-new_w).
Rect right_gap(int x_right, int old_w, int new_w, int keep_lo, int keep_hi)
{
    const int from = x_right - old_w;
    const int to = x_right - new_w;

    int lo = from > keep_lo ? from : keep_lo;
    int hi = to < keep_hi ? to : keep_hi;
    if (hi <= lo) return Rect{};
    return Rect{lo, hi - lo};
}

}  // namespace

Plan plan(int x_left, int x_right, int old_left_w, int new_left_w, int old_right_w, int new_right_w)
{
    Plan out;

    // Новые границы блоков: правый прижат к правому краю, всё левее его начала
    // — поле левого блока.
    const int new_left_end = x_left + new_left_w;
    const int new_right_start = x_right - new_right_w;

    // Левый хвост не заходит на новый правый блок: иначе стёрли бы цифры
    // токенов, которые только что нарисованы.
    out.left_tail = left_gap(x_left, old_left_w, new_left_w, x_left, new_right_start);

    // Правый хвост не заходит на новый левый блок по той же причине.
    out.right_tail = right_gap(x_right, old_right_w, new_right_w, new_left_end, x_right);

    return out;
}

}  // namespace statusline
