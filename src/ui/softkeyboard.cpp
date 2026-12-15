// Экранная клавиатура: отрисовка и попадание пальцем.
// Данные раскладки и правила символов — в util/softkey.

#include "ui/softkeyboard.h"

#include <M5Unified.h>
#include <stdio.h>
#include <string.h>

#include "ui/draw.h"
#include "ui/theme.h"

namespace ui {
namespace {

constexpr uint16_t kColorBg = theme::kSurface;         // фон полной панели
constexpr uint16_t kColorBarBg = theme::kSurface;      // фон полосы действий
constexpr uint16_t kColorKey = theme::kSurfaceRaised;  // обычная клавиша
constexpr uint16_t kColorEdge = theme::kBorder;        // рамка
constexpr uint16_t kColorText = theme::kText;
constexpr uint16_t kColorActive = theme::kAccentSoft;  // включённая защёлка
constexpr uint16_t kColorActiveEdge = theme::kAccent;  // её рамка
constexpr uint16_t kColorDim = theme::kTextDim;
constexpr uint16_t kColorStrip = theme::kSurface;

/// Поля кнопки под подпись и наименьшая ширина: в «←» толщиной 12 px не
/// попасть, а «/» — один символ.
constexpr int kActionPadX = 8;
constexpr int kActionMinW = 44;

/// Стрелки в полосе: четыре квадратных кнопки слева.
constexpr int kArrowW = 34;
constexpr int kArrowGap = 4;
constexpr int kArrowH = 22;

/// Ширина кнопки под её подпись.
int label_width(const char* label, int min_w)
{
    M5.Display.setFont(ui::font());
    const int w = M5.Display.textWidth(label) + 2 * kActionPadX;
    return w < min_w ? min_w : w;
}

/// Что написано на переключателе режима.
const char* mode_label(SoftMode m)
{
    return m == SoftMode::Bar ? "Клавиши" : "Свернуть";
}

/// Стрелки слева в полосе: подписи и события в одном порядке.
const char* const kArrowLabels[4] = {"←", "↑", "↓", "→"};
constexpr keymap::Special kArrowSpecials[4] = {
    keymap::Special::Left, keymap::Special::Up, keymap::Special::Down, keymap::Special::Right};

/// Откуда начинается текст состояния: правее стрелок.
int state_x()
{
    return SoftKeyboard::kPad + 4 * (kArrowW + kArrowGap);
}

}  // namespace

SoftAction soft_action_ctrl(const char* label, char key)
{
    SoftAction a;
    a.label = label;
    a.event.type = hw::KeyEvent::Type::Char;
    a.event.utf8[0] = key;
    a.event.utf8[1] = '\0';
    a.event.ctrl = true;
    return a;
}

SoftAction soft_action_special(const char* label, keymap::Special s)
{
    SoftAction a;
    a.label = label;
    a.event.type = hw::KeyEvent::Type::Special;
    a.event.special = s;
    return a;
}

SoftAction soft_action_ctrl_special(const char* label, keymap::Special s)
{
    SoftAction a = soft_action_special(label, s);
    a.event.ctrl = true;
    return a;
}

SoftAction soft_action_char(const char* label, char c)
{
    SoftAction a;
    a.label = label;
    a.event.type = hw::KeyEvent::Type::Char;
    a.event.utf8[0] = c;
    a.event.utf8[1] = '\0';
    return a;
}

SoftKeyboard& soft_keyboard()
{
    // Один объект на устройство. Статический, а не на стеке: он живёт всё
    // время работы, и экраны обращаются к нему из своих методов.
    static SoftKeyboard k;
    return k;
}

namespace {
/// Есть ли клавиатура A164. Без неё панель обязательна.
bool g_ui_enabled = false;
}  // namespace

void soft_ui_set_keyboard_present(bool present)
{
    g_ui_enabled = !present;
    // Нет клавиатуры — панель должна появиться сама: без неё на экране нечем
    // нажать «сохранить», а человек не догадается открыть её вручную.
    if (g_ui_enabled) {
        soft_keyboard().show_bar();
    } else {
        soft_keyboard().hide();
    }
}

bool soft_ui_enabled()
{
    return g_ui_enabled;
}

int soft_shift()
{
    return soft_keyboard().full() ? -SoftKeyboard::kHeight : 0;
}

int soft_bottom()
{
    // Граница — ровно верх панели: с буквами это 522, в полосе — 684.
    //
    // Без панели и в полосе — прежние `kHintY - 8` (684). Возвращать здесь
    // высоту экрана нельзя: экран заливал бы и строку подсказок, которую в
    // режиме просмотра он же и не перерисовывает, — подсказка исчезала бы до
    // следующего полного кадра.
    SoftKeyboard& k = soft_keyboard();
    return k.full() ? k.top(M5.Display.height()) : ui::kHintY - 8;
}

void soft_clear(int y)
{
    const int bottom = soft_bottom();
    if (y >= bottom) return;
    M5.Display.fillRect(0, y, M5.Display.width(), bottom - y, ui::theme::kBg);
}

void soft_clear_hints()
{
    // С развёрнутыми клавишами строка подсказок лежит под панелью: стирать её
    // значит стереть клавиши. Панель и так закроет это место.
    if (soft_keyboard().full()) return;
    const int y = ui::kHintY - 8;
    M5.Display.fillRect(0, y, M5.Display.width(), M5.Display.height() - y, ui::theme::kBg);
}

bool soft_hints(const SoftAction* actions, uint8_t count, bool allow_full)
{
    SoftKeyboard& k = soft_keyboard();
    if (!g_ui_enabled) {
        // С A164 подсказка живёт на своём месте, кнопок нет.
        if (k.visible()) k.hide();
        return true;
    }
    k.set_full_allowed(allow_full);
    k.set_actions(actions, count);
    // Режим здесь НЕ меняется: он уже стоит такой, какой нужен экрану (полоса
    // с самого входа, буквы — с входа в правку). Менять его посреди отрисовки
    // значило бы поменять высоту рабочей области прямо под рисующим экраном.
    //
    // Панель рисуется после экрана, а экран в этом же кадре заливал свою
    // область — включая место панели при полной перерисовке. Без этой пометки
    // клавиши остались бы стёртыми до следующего нажатия.
    k.invalidate();
    return false;
}

void SoftKeyboard::show_full()
{
    // С клавиатурой A164 экранная не нужна: клавиши под рукой.
    if (!g_ui_enabled) return;
    // `_full_allowed` здесь НЕ проверяется: разворачивают клавиши только экраны,
    // которые сами вошли в режим правки (show_full зовётся из begin_edit и
    // set_mode). Флаг запрещает лишь кнопку «Клавиши» — иначе, вернувшись из
    // просмотра заметки в правку, человек не получил бы букв: флаг просмотра
    // остался бы запрещающим.
    if (_mode == SoftMode::Full) return;
    const bool was_hidden = (_mode == SoftMode::Hidden);
    _mode = SoftMode::Full;
    if (was_hidden) {
        _shift = false;
        _layer = softkey::Layer::Letters;
    }
    _dirty = true;
}

void SoftKeyboard::show_bar()
{
    if (!g_ui_enabled) return;
    if (_mode == SoftMode::Bar) return;
    _mode = SoftMode::Bar;
    _dirty = true;
}

void SoftKeyboard::hide()
{
    _mode = SoftMode::Hidden;
    _shift = false;
    _layer = softkey::Layer::Letters;
    _dirty = false;
    _status[0] = '\0';
    // Кнопки чужие для следующего экрана: экран, который их поставил, больше
    // не нарисует полосу, а нажатие всё равно придёт сюда же.
    _action_count = 0;
}

void SoftKeyboard::set_status(const char* text)
{
    const char* src = text != nullptr ? text : "";
    if (strcmp(_status, src) == 0) return;
    snprintf(_status, sizeof(_status), "%s", src);
    if (visible()) _dirty = true;
}

void SoftKeyboard::set_actions(const SoftAction* actions, uint8_t count)
{
    const uint8_t n = count > kMaxActions ? kMaxActions : count;
    // Кнопки ставятся каждым кадром подсказок (draw_hints), поэтому «грязно» —
    // только по настоящей смене: иначе полоса мигала бы каждый кадр.
    bool changed = (n != _action_count);
    for (uint8_t i = 0; i < n; ++i) {
        if (!changed) {
            const SoftAction& old = _actions[i];
            const SoftAction& now = actions[i];
            if (old.event.type != now.event.type || old.event.special != now.event.special ||
                old.event.ctrl != now.event.ctrl || old.event.utf8[0] != now.event.utf8[0] ||
                strcmp(old.label != nullptr ? old.label : "", now.label != nullptr ? now.label : "") != 0) {
                changed = true;
            }
        }
        _actions[i] = actions[i];
    }
    _action_count = n;
    if (changed && visible()) _dirty = true;
}

int SoftKeyboard::top(int screen_h) const
{
    if (_mode == SoftMode::Full) return screen_h - kHeight;
    // Полоса стоит там, где была строка подсказок: она её и заменяет.
    return ui::kHintY - 8;
}

void SoftKeyboard::action_rect(uint8_t index, int& x, int& w) const
{
    // Справа налево, левее переключателя режима: порядок кнопок не должен
    // зависеть от их числа.
    int right = M5.Display.width() - kPad;
    if (_full_allowed) right -= label_width(mode_label(_mode), kActionMinW) + kGap;
    for (int i = 0; i < static_cast<int>(index); ++i)
        right -= label_width(_actions[i].label, kActionMinW) + kGap;
    w = label_width(_actions[index].label, kActionMinW);
    x = right - w;
}

void SoftKeyboard::mode_rect(int& x, int& w) const
{
    w = label_width(mode_label(_mode), kActionMinW);
    x = M5.Display.width() - kPad - w;
}

void SoftKeyboard::arrow_rect(uint8_t index, int& x, int& w) const
{
    w = kArrowW;
    x = kPad + index * (kArrowW + kArrowGap);
}

void SoftKeyboard::key_rect(int screen_h, uint8_t row, uint8_t key, int& x, int& y, int& w, int& h) const
{
    const softkey::Layout l = softkey::layout(_layer, _layout);
    const int avail = M5.Display.width() - 2 * kPad;
    const int unit = (avail + kGap) / softkey::kGridUnits;
    const int units = softkey::row_units(l, row);
    const int row_w = units * unit - kGap;

    // Ряд центрирован: у русского первый ряд на 12 единиц, у латиницы — на 10.
    // Прижимать влево значило бы, что «q» и «й» стоят в разных местах, и палец
    // каждый раз искал бы их заново.
    x = (M5.Display.width() - row_w) / 2;
    for (uint8_t i = 0; i < key; ++i)
        x += l.rows[row].keys[i].width * unit;

    y = top(screen_h) + kStripH + kGap + row * (kKeyH + kGap);
    w = l.rows[row].keys[key].width * unit - kGap;
    h = kKeyH;
}

bool SoftKeyboard::hit(int x, int y, int screen_h, uint8_t& row, uint8_t& key) const
{
    if (_mode != SoftMode::Full || y < top(screen_h) + kStripH) return false;

    const softkey::Layout l = softkey::layout(_layer, _layout);
    for (uint8_t r = 0; r < l.count && r < kRowCount; ++r) {
        for (uint8_t k = 0; k < l.rows[r].count; ++k) {
            int kx = 0, ky = 0, kw = 0, kh = 0;
            key_rect(screen_h, r, k, kx, ky, kw, kh);
            if (x >= kx && x < kx + kw && y >= ky && y < ky + kh) {
                row = r;
                key = k;
                return true;
            }
        }
    }
    return false;
}

void SoftKeyboard::draw(int screen_h)
{
    if (_mode == SoftMode::Hidden) return;
    _dirty = false;

    if (_mode == SoftMode::Bar) {
        draw_bar(screen_h);
        return;
    }

    const int y0 = top(screen_h);
    M5.Display.fillRect(0, y0, M5.Display.width(), kHeight, kColorBg);
    M5.Display.drawFastHLine(0, y0, M5.Display.width(), kColorEdge);

    draw_strip(y0, kStripH);

    const softkey::Layout l = softkey::layout(_layer, _layout);
    for (uint8_t r = 0; r < l.count && r < kRowCount; ++r) {
        for (uint8_t k = 0; k < l.rows[r].count; ++k)
            draw_key(screen_h, r, k);
    }
}

void SoftKeyboard::draw_bar(int screen_h)
{
    // Полоса стоит на месте строки подсказок и заменяет её целиком: подсказки
    // «Ctrl+S — сохранить» без клавиатуры нечем выполнить, а рядом с кнопкой
    // они писали бы то же самое дважды.
    const int y = top(screen_h);
    M5.Display.fillRect(0, y, M5.Display.width(), kBarH, kColorBarBg);
    draw_strip(y, kBarH);
}

void SoftKeyboard::draw_strip(int y, int h)
{
    M5.Display.fillRect(0, y + 1, M5.Display.width(), h - 2, kColorStrip);

    // Слева — четыре стрелки. Без A164 это единственный способ пройти по
    // списку и поменять значение в форме, поэтому они есть в обоих режимах.
    const int ay = y + (h - kArrowH) / 2;
    for (uint8_t i = 0; i < 4; ++i) {
        int ax = 0, aw = 0;
        arrow_rect(i, ax, aw);
        M5.Display.fillRoundRect(ax, ay, aw, kArrowH, 3, kColorKey);
        M5.Display.drawRoundRect(ax, ay, aw, kArrowH, 3, kColorEdge);
        M5.Display.setTextDatum(textdatum_t::middle_center);
        M5.Display.setTextColor(kColorText);
        M5.Display.drawString(kArrowLabels[i], ax + aw / 2, ay + kArrowH / 2);
        M5.Display.setTextDatum(textdatum_t::top_left);
    }

    // Справа — кнопки экрана и переключатель режима. Ширину считаем заранее,
    // чтобы состояние слева не наехало на кнопки.
    int right = M5.Display.width() - kPad;
    const int btn_y = y + (h - 24) / 2;
    for (uint8_t i = 0; i < _action_count; ++i) {
        int ax = 0, aw = 0;
        action_rect(i, ax, aw);
        M5.Display.fillRoundRect(ax, btn_y, aw, 24, 3, kColorKey);
        M5.Display.drawRoundRect(ax, btn_y, aw, 24, 3, kColorEdge);
        char scratch[24];
        ui::text(ui::fit_width(_actions[i].label, aw - 6, scratch, sizeof(scratch)), ax + 5, btn_y + 4, kColorText,
            kColorKey);
        right = ax - kGap;
    }
    if (_full_allowed) {
        int hx = 0, hw = 0;
        mode_rect(hx, hw);
        M5.Display.fillRoundRect(hx, btn_y, hw, 24, 3, kColorKey);
        M5.Display.drawRoundRect(hx, btn_y, hw, 24, 3, kColorEdge);
        ui::text(mode_label(_mode), hx + 5, btn_y + 4, kColorDim, kColorKey);
        right = hx - kGap;
    }

    // Между стрелками и кнопками — состояние. Если экран сказал что-то важное
    // (ошибка сохранения), это важнее языка: язык и так виден по клавишам.
    char left[128];
    if (_status[0] != '\0') {
        snprintf(left, sizeof(left), "%s", _status);
    } else if (_mode == SoftMode::Full) {
        snprintf(left, sizeof(left), "%s%s", _layout == keymap::Layout::Russian ? "РУС" : "ENG", _shift ? " · Aa" : "");
    } else {
        left[0] = '\0';
    }

    const int room = right - state_x() - 4;
    if (left[0] != '\0' && room > 20) {
        char scratch[128];
        const int ty = y + (h - 16) / 2;
        ui::text(ui::fit_width(left, room, scratch, sizeof(scratch)), state_x(), ty,
            _status[0] != '\0' ? ui::theme::kWarn : (_layout == keymap::Layout::Russian ? theme::kText : kColorDim),
            kColorStrip);
    }
}

void SoftKeyboard::draw_key(int screen_h, uint8_t row, uint8_t key)
{
    const softkey::Layout l = softkey::layout(_layer, _layout);
    if (row >= l.count || key >= l.rows[row].count) return;
    const softkey::Key& k = l.rows[row].keys[key];

    int x = 0, y = 0, w = 0, h = 0;
    key_rect(screen_h, row, key, x, y, w, h);

    const bool active = (k.cmd == softkey::Cmd::Shift && _shift);

    M5.Display.fillRoundRect(x, y, w, h, 4, active ? kColorActive : kColorKey);
    M5.Display.drawRoundRect(x, y, w, h, 4, active ? kColorActiveEdge : kColorEdge);

    // У букв и цифр подпись — сам символ с учётом Aa: заглавная надпись честно
    // показывает, что напечатается.
    char buf[5] = {};
    const char* shown = k.label;
    if (k.cmd == softkey::Cmd::Char) {
        const size_t n = keymap::utf8_encode(key_symbol(k), buf, sizeof(buf) - 1);
        if (n > 0) shown = buf;
    }

    char scratch[24];
    shown = ui::fit_width(shown, w - 8, scratch, sizeof(scratch));

    const bool big = k.cmd == softkey::Cmd::Char && key_symbol(k) != U' ';
    const bool dim = k.cmd != softkey::Cmd::Char;

    M5.Display.setTextDatum(textdatum_t::middle_center);
    // На включённой защёлке фон тёмно-акцентный, поэтому подпись светлая —
    // приглушённый цвет на нём читался бы плохо.
    M5.Display.setTextColor((active || !dim) ? kColorText : kColorDim);
    M5.Display.setFont(big ? &fonts::efontJA_24 : ui::font());
    M5.Display.drawString(shown, x + w / 2, y + h / 2);
    M5.Display.setFont(ui::font());
    M5.Display.setTextDatum(textdatum_t::top_left);
}

bool SoftKeyboard::key_center(const char* label, int screen_h, int& x, int& y) const
{
    if (_mode != SoftMode::Full || label == nullptr) return false;
    const softkey::Layout l = softkey::layout(_layer, _layout);
    for (uint8_t r = 0; r < l.count && r < kRowCount; ++r) {
        for (uint8_t k = 0; k < l.rows[r].count; ++k) {
            const softkey::Key& key = l.rows[r].keys[k];
            // Подпись сравнивается как нарисована: у букв с Aa она меняется,
            // поэтому «Стереть» и «Пробел» ищутся по своей подписи, а буквы —
            // в обоих регистрах.
            bool same = key.label != nullptr && strcmp(key.label, label) == 0;
            if (!same && key.cmd == softkey::Cmd::Char) {
                char32_t cp = key_symbol(key);
                char buf[5] = {};
                const size_t n = keymap::utf8_encode(cp, buf, sizeof(buf) - 1);
                if (n > 0 && strcmp(buf, label) == 0) same = true;
                // Для приёмки удобнее звать букву так, как она нарисована при
                // снятой защёлке: «й» находит и «Й».
                if (!same) {
                    char32_t base = softkey::symbol(key, false);
                    char buf2[5] = {};
                    const size_t n2 = keymap::utf8_encode(base, buf2, sizeof(buf2) - 1);
                    if (n2 > 0 && strcmp(buf2, label) == 0) same = true;
                }
            }
            if (!same) continue;
            int kx = 0, ky = 0, kw = 0, kh = 0;
            key_rect(screen_h, r, k, kx, ky, kw, kh);
            x = kx + kw / 2;
            y = ky + kh / 2;
            return true;
        }
    }
    return false;
}

bool SoftKeyboard::action_center(uint8_t index, int screen_h, int& x, int& y) const
{
    if (index >= _action_count) return false;
    int ax = 0, aw = 0;
    action_rect(index, ax, aw);
    const int strip_h = _mode == SoftMode::Bar ? kBarH : kStripH;
    const int btn_h = 24;
    x = ax + aw / 2;
    y = top(screen_h) + (strip_h - btn_h) / 2 + btn_h / 2;
    return true;
}

bool SoftKeyboard::arrow_center(uint8_t index, int screen_h, int& x, int& y) const
{
    if (index > 3) return false;
    int ax = 0, aw = 0;
    arrow_rect(index, ax, aw);
    const int strip_h = _mode == SoftMode::Bar ? kBarH : kStripH;
    x = ax + aw / 2;
    y = top(screen_h) + (strip_h - kArrowH) / 2 + kArrowH / 2;
    return true;
}

bool SoftKeyboard::mode_center(int screen_h, int& x, int& y) const
{
    if (!_full_allowed || _mode == SoftMode::Hidden) return false;
    int hx = 0, hw = 0;
    mode_rect(hx, hw);
    const int strip_h = _mode == SoftMode::Bar ? kBarH : kStripH;
    const int btn_h = 24;
    x = hx + hw / 2;
    y = top(screen_h) + (strip_h - btn_h) / 2 + btn_h / 2;
    return true;
}

TouchResult SoftKeyboard::onTouch(int x, int y, int screen_h, hw::KeyEvent& out)
{
    if (_mode == SoftMode::Hidden || y < top(screen_h)) return TouchResult::None;

    // Полоса и клавиши: сначала кнопки, потом клавиши, потом промах. Тап между
    // ними не должен уходить экрану — иначе прокрутил бы ленту под панелью.
    const int strip_h = _mode == SoftMode::Bar ? kBarH : kStripH;
    if (y < top(screen_h) + strip_h + 1) {
        const int ay = top(screen_h) + (strip_h - kArrowH) / 2;
        for (uint8_t i = 0; i < 4; ++i) {
            int ax = 0, aw = 0;
            arrow_rect(i, ax, aw);
            if (x >= ax && x < ax + aw && y >= ay && y < ay + kArrowH) {
                out = hw::KeyEvent{};
                out.type = hw::KeyEvent::Type::Special;
                out.special = kArrowSpecials[i];
                return TouchResult::Event;
            }
        }

        for (uint8_t i = 0; i < _action_count; ++i) {
            int ax = 0, aw = 0;
            action_rect(i, ax, aw);
            if (x >= ax && x < ax + aw) {
                out = _actions[i].event;
                return TouchResult::Event;
            }
        }

        if (_full_allowed) {
            int hx = 0, hw = 0;
            mode_rect(hx, hw);
            if (x >= hx && x < hx + hw) {
                // Переключатель: из полосы — буквы, из букв — обратно в полосу.
                // Полностью «спрятать» нельзя: без A164 это оставило бы экран
                // вообще без кнопок, и вернуть их было бы нечем.
                if (_mode == SoftMode::Bar) {
                    show_full();
                } else {
                    show_bar();
                }
                return TouchResult::Consumed;
            }
        }
        return TouchResult::Consumed;
    }

    uint8_t row = 0, key = 0;
    if (!hit(x, y, screen_h, row, key)) return TouchResult::Consumed;

    const softkey::Layout l = softkey::layout(_layer, _layout);
    const softkey::Key& k = l.rows[row].keys[key];

    switch (k.cmd) {
    case softkey::Cmd::Shift:
        _shift = !_shift;
        draw(screen_h);
        return TouchResult::Consumed;

    case softkey::Cmd::ToSymbols:
    case softkey::Cmd::ToLetters:
        _layer = (k.cmd == softkey::Cmd::ToSymbols) ? softkey::Layer::Symbols : softkey::Layer::Letters;
        _shift = false;
        draw(screen_h);
        return TouchResult::Consumed;

    case softkey::Cmd::Lang:
        // Язык общий с A164 — отдаём событием LayoutToggle, ровно как Ctrl+Space
        // у клавиатуры. main сохранит раскладку и переключит драйвер.
        _layout = (_layout == keymap::Layout::Russian) ? keymap::Layout::Latin : keymap::Layout::Russian;
        _shift = false;
        draw(screen_h);
        out = hw::KeyEvent{};
        out.type = hw::KeyEvent::Type::Special;
        out.special = keymap::Special::LayoutToggle;
        return TouchResult::Event;

    case softkey::Cmd::Special:
        out = hw::KeyEvent{};
        out.type = hw::KeyEvent::Type::Special;
        out.special = k.special;
        // Защёлка одноразовая: после действия тоже снимаем, иначе следующая
        // буква окажется заглавной и человек не поймёт почему.
        if (_shift) {
            _shift = false;
            draw(screen_h);
        }
        return TouchResult::Event;

    case softkey::Cmd::Char: {
        const char32_t cp = key_symbol(k);
        if (cp == 0) return TouchResult::Consumed;
        out = hw::KeyEvent{};
        out.type = hw::KeyEvent::Type::Char;
        const size_t n = keymap::utf8_encode(cp, out.utf8, sizeof(out.utf8) - 1);
        if (n == 0) return TouchResult::Consumed;
        out.utf8[n] = '\0';
        out.shift = _shift;

        // Защёлка снимается после первой же буквы. Перерисовываем всю панель:
        // подсвеченная Aa на нижнем ряду иначе врала бы, что следующая буква
        // снова заглавная.
        if (_shift) {
            _shift = false;
            draw(screen_h);
        }
        return TouchResult::Event;
    }
    }

    return TouchResult::Consumed;
}

}  // namespace ui
