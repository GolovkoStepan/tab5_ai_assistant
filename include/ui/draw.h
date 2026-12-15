#pragma once

// Примитивы отрисовки поверх M5GFX. Только железная часть: логики здесь нет,
// поэтому и тестов нет — проверяется глазами на плате.
//
// Заголовочный файл без .cpp: функции крошечные, а лишний объект в сборке
// ничего не даёт.

#include <M5Unified.h>

#include <stdio.h>
#include <string.h>

#include "ui/theme.h"

namespace ui {

/// Базовая линия нижней строки подсказок — одна на все экраны.
///
/// Подсказка «что нажимать» стоит на каждом экране в одном и том же месте, и
/// разъезд на два пикселя между экранами при переходах заметен: строка словно
/// подпрыгивает. 692 = 720 - 16 (высота шрифта) - 12 (воздух снизу). Горизонтальная
/// линия над подсказкой рисуется на `kHintY - 8`.
constexpr int kHintY = 692;

/// Шрифт интерфейса: efontJA (Efont Biwidth), 16 px.
///
/// Почему не lgfxJapanGothic_16, который стоит по умолчанию в примерах M5GFX:
/// в нём два дефекта, критичных для редактора текста.
///   1. Обратный слэш (U+005C) нарисован как иена `¥` — шрифт следует JIS X 0201,
///      где 0x5C это знак иены, а не обратный слэш.
///   2. Подчёркивание (U+005F) — пустой глиф (w=0, h=0), то есть не рисуется
///      вообще. Проверено разбором таблицы глифов, не на глаз.
/// У efontJA_16 оба знака корректны, есть кириллица, «», №, стрелки, тире и
/// многоточие. Покрытие нужного набора — 171 символ из 172 (пустой только
/// пробел, так и должно быть).
inline const lgfx::IFont* font()
{
    return &lgfx::fonts::efontJA_16;
}

/// Крупный шрифт для заголовков экранов: efontJA_24.
///
/// Жирные начертания (`efontJA_16_b`, `efontJA_24_b`) есть в M5GFX, но каждое
/// весит 465–794 КБ флеша — ради заголовков не подключаем. Разница кегля уже
/// отделяет заголовок от текста, а акцентная полоска слева добавляет иерархии.
inline const lgfx::IFont* font_big()
{
    return &lgfx::fonts::efontJA_24;
}

/// Рисует строку с явно заданным выравниванием.
///
/// Выравнивание НЕ наследуется между вызовами намеренно: ячейки сетки
/// переключают datum на middle_center, и если после этого не задать его заново,
/// строка уезжает и обрезается слева. Это уже случалось на диагностике.
inline void text(const char* text, int x, int y, uint16_t fg, uint16_t bg = theme::kBg, const lgfx::IFont* f = nullptr)
{
    M5.Display.setFont(f ? f : ui::font());
    M5.Display.setTextDatum(textdatum_t::top_left);
    M5.Display.setTextColor(fg, bg);
    M5.Display.drawString(text, x, y);
}

/// Рисует строку БЕЗ фона: промежутки между глифами не закрашиваются.
///
/// Нужно там, где область уже залита одним цветом. Заливка фона под каждым
/// глифом стоит почти столько же, сколько сам глиф: на ленте чата это 222 мс
/// против 125 мс на кадр. Панель TAB5 физически портретная (720×1280), а
/// рисуем мы в альбомной (1280×720), то есть каждый глиф ещё и поворачивается
/// программно — экономить здесь есть на чём.
inline void text_plain(const char* text, int x, int y, uint16_t fg, const lgfx::IFont* f = nullptr)
{
    M5.Display.setFont(f ? f : ui::font());
    M5.Display.setTextDatum(textdatum_t::top_left);
    M5.Display.setTextColor(fg);
    M5.Display.drawString(text, x, y);
}

/// Строка, прижатая к правому краю.
inline void text_right(
    const char* text, int right, int y, uint16_t fg, uint16_t bg = theme::kBg, const lgfx::IFont* f = nullptr)
{
    M5.Display.setFont(f ? f : ui::font());
    M5.Display.setTextDatum(textdatum_t::top_right);
    M5.Display.setTextColor(fg, bg);
    M5.Display.drawString(text, right, y);
    // Возвращаем обычное выравнивание: иначе следующая строка слева уедет.
    M5.Display.setTextDatum(textdatum_t::top_left);
}

/// Строка, центрированная по горизонтали.
inline void text_center(
    const char* text, int center_x, int y, uint16_t fg, uint16_t bg = theme::kBg, const lgfx::IFont* f = nullptr)
{
    M5.Display.setFont(f ? f : ui::font());
    M5.Display.setTextDatum(textdatum_t::top_center);
    M5.Display.setTextColor(fg, bg);
    M5.Display.drawString(text, center_x, y);
    M5.Display.setTextDatum(textdatum_t::top_left);
}

/// Обрезать строку по ПИКСЕЛЬНОЙ ширине, а не по числу символов.
///
/// Заголовки и имена состоят из кириллицы (2 байта) и латиницы (1 байт), поэтому
/// символьная оценка врёт в разы: 96 байт — это 96 латинских букв или 48
/// кириллических. Обрезка идёт по границе UTF-8, иначе M5GFX нарисовал бы
/// вместо буквы рамку.
///
/// @param scratch     буфер для результата (используется, только если режем)
/// @param scratch_len его размер, не меньше 2
/// @return исходную строку, если она помещается, иначе — обрезанную с «…»
inline const char* fit_width(
    const char* text, int room, char* scratch, size_t scratch_len, const lgfx::IFont* f = nullptr)
{
    if (text == nullptr || room <= 0 || scratch == nullptr || scratch_len < 2) return "";

    // Шрифт ставим явно: мерим тем же, которым будем рисовать.
    M5.Display.setFont(f ? f : ui::font());

    if (M5.Display.textWidth(text) <= room) return text;

    const size_t cap = scratch_len - 4;  // место под «…» (3 байта UTF-8)
    size_t len = strlen(text);
    if (len > cap) len = cap;
    memcpy(scratch, text, len);
    scratch[len] = '\0';

    while (len > 0) {
        --len;
        while (len > 0 && (static_cast<unsigned char>(scratch[len]) & 0xC0) == 0x80)
            --len;
        scratch[len] = '\0';
        char probe[192];
        snprintf(probe, sizeof(probe), "%s…", scratch);
        if (M5.Display.textWidth(probe) <= room) {
            snprintf(scratch, scratch_len, "%s", probe);
            return scratch;
        }
    }

    scratch[0] = '\0';
    return scratch;
}

// --- Виджеты темы -----------------------------------------------------------
//
// Все виджеты рисуют только свою область и не трогают остальной экран: ими
// пользуются и полная перерисовка, и точечная. Скруглённые подложки требуют
// затирания всей прежней области (включая «уголки») — это обязанность
// вызывающего, как и раньше с `fillRect`.

/// Скруглённая залитая поверхность (карточка, плашка, кнопка).
inline void surface(int x, int y, int w, int h, uint16_t color, int radius = 8)
{
    if (w <= 0 || h <= 0) return;
    M5.Display.fillRoundRect(x, y, w, h, radius, color);
}

/// Скруглённая поверхность с рамкой в один пиксель.
inline void card(int x, int y, int w, int h, uint16_t fill, uint16_t border, int radius = 8)
{
    if (w <= 0 || h <= 0) return;
    M5.Display.fillRoundRect(x, y, w, h, radius, fill);
    M5.Display.drawRoundRect(x, y, w, h, radius, border);
}

/// Подложка выбранной строки: скруглённая плашка и акцентная полоса слева.
///
/// Полоса — вместо прежнего маркера `>`: она не занимает колонку текста и
/// читается даже на цветном фоне. При снятии выбора вызывающий обязан залить
/// прежнюю область фоном целиком — иначе останутся «уголки» плашки.
inline void selection(int x, int y, int w, int h, uint16_t fill = theme::kAccentSoft, uint16_t bar = theme::kAccent)
{
    if (w <= 0 || h <= 0) return;
    M5.Display.fillRoundRect(x, y, w, h, 6, fill);
    const int bar_w = 3;
    const int inset = 5;
    if (h > inset * 2) M5.Display.fillRoundRect(x, y + inset, bar_w, h - inset * 2, 1, bar);
}

/// Стереть подложку выбранной строки: залить её область фоном.
inline void clear_selection(int x, int y, int w, int h, uint16_t bg = theme::kBg)
{
    if (w <= 0 || h <= 0) return;
    M5.Display.fillRect(x, y, w, h, bg);
}

/// Заголовок экрана: крупный кегль и акцентная полоска слева.
///
/// `right_limit` — докуда заголовок имеет право занимать строку (обычно до
/// трея или до правой подписи). Длинный заголовок обрезается по этой границе
/// с многоточием тем же шрифтом, которым рисуется.
///
/// Строка заголовка живёт в верхней полосе до `kTrayH`, поэтому высоты 24 px
/// хватает: `efontJA_24` занимает 24 px и не залезает на контент, когда тот
/// начинается с 48–84.
inline void header(const char* title, int x, int y, int right_limit, uint16_t fg = theme::kText)
{
    if (title == nullptr || title[0] == '\0') return;
    // Акцентная полоска слева от названия: 4×22, скруглённая.
    M5.Display.fillRoundRect(x, y + 1, 4, 22, 2, theme::kAccent);
    char buf[160];
    const int room = right_limit - (x + 14);
    const char* shown = fit_width(title, room, buf, sizeof(buf), font_big());
    text(shown, x + 14, y - 2, fg, theme::kBg, font_big());
}

/// Бейдж: короткая подпись на скруглённой плашке (роль, статус, метка).
inline void badge(const char* label, int x, int y, uint16_t fg, uint16_t bg)
{
    if (label == nullptr || label[0] == '\0') return;
    M5.Display.setFont(ui::font());
    const int w = M5.Display.textWidth(label) + 14;
    const int h = 20;
    M5.Display.fillRoundRect(x, y, w, h, 6, bg);
    ui::text(label, x + 7, y + 2, fg, bg);
}

/// Тонкий разделитель по ширине области.
inline void divider_h(int x, int y, int w, uint16_t color = theme::kBorder)
{
    if (w <= 0) return;
    M5.Display.drawFastHLine(x, y, w, color);
}

/// Вертикальный разделитель.
inline void divider_v(int x, int y, int h, uint16_t color = theme::kBorder)
{
    if (h <= 0) return;
    M5.Display.drawFastVLine(x, y, h, color);
}

/// Скроллбар: дорожка и ползунок со скруглёнными концами.
inline void scrollbar(int x, int y, int w, int h, int thumb_y, int thumb_h, uint16_t track = theme::kTrack,
    uint16_t thumb = theme::kTextFaint)
{
    if (w <= 0 || h <= 0) return;
    M5.Display.fillRoundRect(x, y, w, h, w / 2, track);
    if (thumb_h > 0) M5.Display.fillRoundRect(x, thumb_y, w, thumb_h, w / 2, thumb);
}

}  // namespace ui
