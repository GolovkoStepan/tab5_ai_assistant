// Экран «Обновление» (`Ctrl+U`).
//
// Подробности и обоснование — в include/ui/ota_screen.h. Экран только
// показывает состояние и сообщает, что человек попросил: проверку и запись
// делает main через hw::OtaUpdater.
//
// Перерисовка по фазам, а не покадрово. Запись образа идёт минуты, и полный
// кадр 1280x720 на каждой порции данных — это сотни заливок экрана; на панели
// TAB5 такое видно как мерцание. Поэтому прогресс обновляет только полосу и
// подпись под ней.

#include "ui/ota_screen.h"

#include <M5Unified.h>

#include <stdio.h>
#include <string.h>

#include "ui/draw.h"
#include "ui/softkeyboard.h"
#include "ui/theme.h"
#include "ui/tray.h"

namespace ui {
namespace {

// --- Геометрия 1280x720 (поворот 3) -----------------------------------------
constexpr int kMargin = 16;
constexpr int kTitleY = 12;

/// Строки «что за образ» идут крупно и отдельно: их читают перед нажатием.
constexpr int kSourceY = 96;
constexpr int kVerdictY = 148;
constexpr int kWarningY = 200;

/// Вкладки под заголовком.
constexpr int kTabsY = 52;

/// Список релизов занимает середину экрана.
///
/// Высоту считаем, а не подбираем: 14 строк по 30 px начиная с 156 — это
/// 156…576, дальше две строки «Установлена»/«Запись в» (592 и 626) и полоса
/// подсказки (684). Перекрытие здесь не видно до первого показа: тексты просто
/// лягут друг на друга, и цифры сойдутся только на глаз.
constexpr int kListTopY = 120;
constexpr int kListRowsY = 156;
constexpr int kListRowH = 30;
constexpr size_t kListRows = 14;
constexpr int kListRowsBottom = kListRowsY + static_cast<int>(kListRows) * kListRowH;
constexpr int kListInfoY = kListRowsBottom + 16;

/// Полоса прогресса.
constexpr int kBarY = 268;
constexpr int kBarH = 26;
constexpr int kBarLabelY = 306;

/// Строки состояния внизу: версия сейчас и слот записи.
constexpr int kInfoY = 372;
constexpr int kRowH = 34;

constexpr uint16_t kColorLabel = theme::kTextFaint;
constexpr uint16_t kColorValue = theme::kTextDim;
constexpr uint16_t kColorFaint = theme::kTextFaint;
constexpr uint16_t kColorGood = theme::kSuccess;
constexpr uint16_t kColorBad = theme::kDanger;
constexpr uint16_t kColorWarn = theme::kWarn;
constexpr uint16_t kColorBar = theme::kAccent;

/// Область значений не заходит под трей: он есть и на этом экране.
constexpr int kValuePad = 24;

/// Подсказка зависит от фазы: показывать «Ctrl+S — записать» там, где писать
/// ещё нечего, значило бы предлагать опасное действие без вердикта.
///
/// Вкладка тоже важна: на пустом списке «Enter — проверить образ» проверял бы
/// путь, которого нет.
///
/// `has_rows` — есть ли из чего выбирать. Список содержит только пригодные
/// релизы, поэтому «из чего выбирать» = «пригодные есть». На пустом списке
/// подсказка про `↑↓` и `Enter` звала бы нажимать впустую.
const char* hint_for(OtaScreen::Phase phase, OtaScreen::Tab tab, bool has_rows)
{
    if (tab == OtaScreen::Tab::Github && phase == OtaScreen::Phase::Idle) {
        return "Ctrl+H — прочитать список с GitHub · Ctrl+Tab — файл с карты · Esc — назад";
    }
    switch (phase) {
    case OtaScreen::Phase::Idle: return "Enter — проверить образ · Esc — назад · Ctrl+M — меню";
    case OtaScreen::Phase::Checking: return "Проверяю образ, ничего не записывается…";
    case OtaScreen::Phase::Verdict: return "Ctrl+S — записать · Enter — проверить снова · Esc — назад";
    case OtaScreen::Phase::Writing: return "Идёт запись — не выключайте питание";
    case OtaScreen::Phase::Written: return "R — перезагрузиться в новую прошивку · Esc — остаться";
    case OtaScreen::Phase::Failed: return "Enter — проверить снова · Esc — назад · Ctrl+M — меню";
    case OtaScreen::Phase::Loading: return "Читаю список с GitHub…";
    case OtaScreen::Phase::List:
        if (!has_rows) return "Ctrl+H — прочитать список заново · Ctrl+Tab — карта · Esc — назад";
        return "↑↓ — выбор · Enter — скачать и записать · Ctrl+H — обновить · Ctrl+Tab — карта";
    case OtaScreen::Phase::Downloading: return "Идёт скачивание и запись — не выключайте питание";
    }
    return "";
}

/// Подсказка для текущего состояния экрана.
const char* hint_for(const ui::OtaScreen::View& view)
{
    return hint_for(view.phase, view.tab, view.releases != nullptr && view.releases->count > 0);
}

/// Кнопки панели для текущей фазы — те же действия, что в подсказке.
///
/// Обновление не то действие, которое стоит делать пальцем мимоходом, поэтому
/// кнопок мало и они повторяют клавиши один в один: экран о них не знает.
uint8_t soft_actions_for(const ui::OtaScreen::View& view, ui::SoftAction* out, uint8_t cap)
{
    const bool has_rows = view.releases != nullptr && view.releases->count > 0;
    uint8_t n = 0;
    const auto add = [&](const ui::SoftAction& a) {
        if (n < cap) out[n++] = a;
    };

    if (view.tab == ui::OtaScreen::Tab::Github && view.phase == ui::OtaScreen::Phase::Idle) {
        add(ui::soft_action_ctrl("Список", 'h'));
        add(ui::soft_action_ctrl_special("С карты", keymap::Special::Tab));
        add(ui::soft_action_special("Назад", keymap::Special::Escape));
        return n;
    }
    switch (view.phase) {
    case ui::OtaScreen::Phase::Idle:
        add(ui::soft_action_special("Проверить", keymap::Special::Enter));
        add(ui::soft_action_special("Назад", keymap::Special::Escape));
        break;
    case ui::OtaScreen::Phase::Verdict:
        add(ui::soft_action_ctrl("Записать", 's'));
        add(ui::soft_action_special("Проверить", keymap::Special::Enter));
        add(ui::soft_action_special("Назад", keymap::Special::Escape));
        break;
    case ui::OtaScreen::Phase::Written: {
        // «Перезагрузиться» без A164 иначе не нажать пальцем: R — одна буква.
        ui::SoftAction r = ui::soft_action_char("Перезагрузка", 'r');
        add(r);
        add(ui::soft_action_special("Остаться", keymap::Special::Escape));
        break;
    }
    case ui::OtaScreen::Phase::Failed:
    case ui::OtaScreen::Phase::List:
        if (view.phase == ui::OtaScreen::Phase::List && has_rows) {
            add(ui::soft_action_special("Скачать", keymap::Special::Enter));
        } else {
            add(ui::soft_action_special("Проверить", keymap::Special::Enter));
        }
        add(ui::soft_action_ctrl("Обновить", 'h'));
        add(ui::soft_action_ctrl_special("С карты", keymap::Special::Tab));
        add(ui::soft_action_special("Назад", keymap::Special::Escape));
        break;
    // Идёт работа: нажимать нечего и не надо — питание трогать нельзя.
    case ui::OtaScreen::Phase::Checking:
    case ui::OtaScreen::Phase::Writing:
    case ui::OtaScreen::Phase::Loading:
    case ui::OtaScreen::Phase::Downloading: break;
    }
    return n;
}

/// Строка подсказки или кнопки панели на её месте.
void draw_hint(const ui::OtaScreen::View& view)
{
    ui::SoftAction a[5];
    const uint8_t n = soft_actions_for(view, a, 5);
    if (ui::soft_hints(a, n, false)) ui::text(hint_for(view), kMargin, ui::kHintY, kColorFaint);
}

const char* title_for(OtaScreen::Phase phase)
{
    switch (phase) {
    case OtaScreen::Phase::Idle: return "Обновление прошивки";
    case OtaScreen::Phase::Checking: return "Проверка образа";
    case OtaScreen::Phase::Verdict: return "Образ проверен";
    case OtaScreen::Phase::Writing: return "Запись прошивки";
    case OtaScreen::Phase::Written: return "Прошивка записана";
    case OtaScreen::Phase::Failed: return "Обновление не удалось";
    case OtaScreen::Phase::Loading: return "Список версий";
    case OtaScreen::Phase::List: return "Версии на GitHub";
    case OtaScreen::Phase::Downloading: return "Запись с GitHub";
    }
    return "Обновление";
}

uint16_t title_color(OtaScreen::Phase phase)
{
    switch (phase) {
    case OtaScreen::Phase::Verdict:
    case OtaScreen::Phase::Written: return kColorGood;
    case OtaScreen::Phase::Failed: return kColorBad;
    default: return theme::kText;
    }
}

/// Подпись прогресса: «1.42 МиБ из 2.96 МиБ (48 %)».
///
/// Проценты считаются от размера образа; если размер неизвестен, показываем
/// только записанное — врать «100 %» на неполной записи нельзя.
void progress_label(size_t written, size_t total, char* out, size_t out_len)
{
    if (total == 0) {
        snprintf(out, out_len, "%u байт", static_cast<unsigned>(written));
        return;
    }
    const unsigned long long w = written;
    const unsigned long long t = total;
    const unsigned pct = static_cast<unsigned>((w * 100ULL) / t);
    snprintf(out, out_len, "%u.%02u МиБ из %u.%02u МиБ (%u %%)",
        static_cast<unsigned>((w * 100ULL) / 1048576ULL / 100ULL),
        static_cast<unsigned>((w * 100ULL) / 1048576ULL % 100ULL),
        static_cast<unsigned>((t * 100ULL) / 1048576ULL / 100ULL),
        static_cast<unsigned>((t * 100ULL) / 1048576ULL % 100ULL), pct);
}

/// Ширина полосы прогресса и сколько пикселей залито при данном прогрессе.
///
/// Считается в одном месте, чтобы отрисовка приращения и полная отрисовка не
/// разошлись в округлении: иначе полоса «дрожала» бы на границе пикселя.
int bar_width()
{
    const int right = ui::tray_left_edge(M5.Display.width()) - kValuePad;
    const int width = right - kMargin;
    return width > 0 ? width : 0;
}

/// Длина заливки во ВНУТРЕННЕЙ полосе: рамка и зазор съедают по 2 px с каждой
/// стороны, и заливка на всю ширину вышла бы за правый край при 100 %.
int bar_inner_width()
{
    const int width = bar_width();
    return width > 4 ? width - 4 : 0;
}

int bar_filled_for(size_t written, size_t total)
{
    const int width = bar_inner_width();
    if (width <= 0 || total == 0) return 0;

    const unsigned long long frac =
        (static_cast<unsigned long long>(written) * static_cast<unsigned long long>(width)) / total;
    int filled = static_cast<int>(frac);
    if (filled > width) filled = width;
    if (filled < 0) filled = 0;
    return filled;
}

/// Нарисовать вкладки: «С GitHub» и «С карты».
///
/// Вкладки вместо двух экранов: выбор версии и выбор файла — это одно решение
/// «что писать», и разносить его по двум разделам меню значило бы заставлять
/// помнить, где какой.
void draw_tabs(OtaScreen::Tab tab)
{
    const int y = kTabsY;
    // Вкладка — пилюля: активная залита приглушённым акцентом с белым текстом
    // и подчёркнута, неактивная — тёмная поверхность с приглушённым текстом.
    const int gh_x = kMargin;
    const int loc_x = kMargin + 240;
    const char* gh = "С GitHub";
    const char* loc = "С карты";
    const bool gh_on = (tab == OtaScreen::Tab::Github);
    const bool loc_on = (tab == OtaScreen::Tab::Local);

    ui::surface(gh_x, y - 4, 200, 28, gh_on ? theme::kAccentSoft : theme::kSurface, 8);
    ui::surface(loc_x, y - 4, 200, 28, loc_on ? theme::kAccentSoft : theme::kSurface, 8);
    ui::text(gh, gh_x + 14, y, gh_on ? theme::kText : kColorFaint, gh_on ? theme::kAccentSoft : theme::kSurface);
    ui::text(loc, loc_x + 14, y, loc_on ? theme::kText : kColorFaint, loc_on ? theme::kAccentSoft : theme::kSurface);

    M5.Display.fillRoundRect(gh_x + 4, y + 22, 192, 3, 1, gh_on ? theme::kAccent : theme::kTrack);
    M5.Display.fillRoundRect(loc_x + 4, y + 22, 192, 3, 1, loc_on ? theme::kAccent : theme::kTrack);
}

/// Подпись строки списка: «v1.2.0 · 2026-11-29 · 2.99 МиБ».
void release_row(const github::Release& r, char* out, size_t out_len)
{
    // Размер ассета — миллионы байт. `%lu` здесь не годится: cppcheck в CI
    // справедливо ругался, что аргумент `unsigned long long`, а формат ждёт
    // `unsigned long`. Считаем в `unsigned`: 6 МиБ × 100 — это 600, в 32 бита
    // влезает с большим запасом, и тип совпадает с `%u` на любом хосте.
    const unsigned mib_x100 =
        static_cast<unsigned>(r.size / 1048576u) * 100u + static_cast<unsigned>((r.size % 1048576u) * 100u / 1048576u);
    snprintf(out, out_len, "%s · %s · %u.%02u МиБ", r.tag, r.date[0] != '\0' ? r.date : "дата неизвестна",
        mib_x100 / 100, mib_x100 % 100);
}

/// Сколько строк списка помещается в его область.
size_t list_rows(const ui::OtaScreen::View& view)
{
    // Больше, чем влезает, не рисуем: `visible_rows` приходит из main, и
    // расхождение с геометрией экрана означало бы строки поверх подписей.
    return view.visible_rows < kListRows ? view.visible_rows : kListRows;
}

/// Нарисовать одну строку списка: фон и подпись.
///
/// Все строки списка пригодны — непригодные отсеяны в `github::parse`, — поэтому
/// ни серого цвета, ни причины отказа здесь больше нет. Раньше причина рисовалась
/// второй строкой в тех же 30 px, и на живой плате выяснилось, что она наезжает
/// на подпись соседней строки: в строку 16-пиксельного шрифта вторая строка не
/// влезает.
void draw_release_row(const ui::OtaScreen::View& view, size_t index, int width, int right)
{
    const github::Release& r = view.releases->items[index];
    const int y = kListRowsY + static_cast<int>(index - view.scroll) * kListRowH;
    const bool sel = (index == view.selected);

    // Фон закрашиваем всегда: иначе снятая подсветка не сотрётся, и список
    // после ↑↓ превратится в кашу. Границы — строго внутри строки, без выхода
    // наверх: `threads_screen` уже наступал на эти грабли — подсветка с `y - 3`
    // оставляла верхние 3 px на строке, которая больше не выбрана, и это
    // читалось как «две строки подсвечены».
    // Правый край — до стрелок прокрутки: их столбец рисуется отдельно.
    M5.Display.fillRect(kMargin - 4, y, right - 20 - (kMargin - 4), kListRowH - 2, ui::theme::kBg);

    // Выбранная строка — скруглённая подложка с акцентной полосой слева, а не
    // рамка: рамка на тёмном экране почти не видна с полутора метров.
    if (sel) ui::selection(kMargin - 4, y + 1, right - 20 - (kMargin - 4), kListRowH - 4);

    char row[160];
    release_row(r, row, sizeof(row));

    char scratch[200];
    const char* shown_text = ui::fit_width(row, width - 40, scratch, sizeof(scratch));
    // `text_plain`, а не `text`: под глифами не заливается фон, и подсветка
    // строки остаётся ровной полосой. С `text` каждый глиф нёс бы плашку фона
    // экрана поверх акцентной подложки — строка выглядела бы «в клетку».
    ui::text_plain(shown_text, kMargin + 8, y, sel ? theme::kText : kColorValue);
}

/// Стрелки прокрутки на правом краю списка.
///
/// Отдельной функцией, потому что звать их надо и после точечной перерисовки
/// строки. Фон строки сейчас кончается ровно на столбце стрелок, то есть их не
/// трогает, — но это верно только до первого изменения геометрии, а пропавшая
/// «▼» выглядит не как ошибка отрисовки, а как «список кончился». Одна лишняя
/// пара глифов дешевле такой тишины.
void draw_list_arrows(const ui::OtaScreen::View& view, int right, size_t rows)
{
    if (view.scroll > 0) ui::text("▲", right - 20, kListRowsY, kColorFaint);
    if (view.releases != nullptr && view.releases->count > view.scroll + rows)
        ui::text("▼", right - 20, kListRowsY + static_cast<int>(rows - 1) * kListRowH, kColorFaint);
}

/// Нарисовать список релизов целиком — с состоянием и стрелками прокрутки.
void draw_release_list(const ui::OtaScreen::View& view)
{
    const int right = ui::tray_left_edge(M5.Display.width()) - kValuePad;
    const int width = right - kMargin;

    // Стираем всю область списка: строк могло стать меньше (например, после
    // `Ctrl+H` список опустел), и остатки прежних строк иначе висели бы под
    // подписью.
    M5.Display.fillRect(kMargin, kListTopY, width, kListRowsBottom - kListTopY, ui::theme::kBg);

    // Здесь тоже обрезка по ширине, как и на строках списка, но геометрия другая:
    // подпись одна во всю ширину, и 914 px хватает на всё. Буфер общий с
    // `View::list_note`, поэтому `fit_width` не упрётся в собственную длину.
    char note[sizeof(view.list_note)];
    ui::text(ui::fit_width(view.list_note, width, note, sizeof(note)), kMargin, kListTopY, kColorFaint);

    if (view.releases == nullptr) return;

    const size_t rows = list_rows(view);
    for (size_t shown = 0; shown < rows; ++shown) {
        const size_t index = view.scroll + shown;
        if (index >= view.releases->count) break;
        draw_release_row(view, index, width, right);
    }

    // «Ещё ниже/выше» — чтобы прокрутка была видна, а не угадывалась.
    draw_list_arrows(view, right, rows);
}

/// Строка «подпись — значение».
void draw_pair(int y, const char* label, const char* value, uint16_t color)
{
    const int right = ui::tray_left_edge(M5.Display.width()) - kValuePad;
    M5.Display.fillRect(kMargin, y - 4, right - kMargin, kRowH - 2, ui::theme::kBg);
    ui::text(label, kMargin, y, kColorLabel);
    char scratch[200];
    const char* shown = ui::fit_width(value, right - (kMargin + 220), scratch, sizeof(scratch));
    ui::text(shown, kMargin + 220, y, color);
}

}  // namespace

void OtaScreen::onEnter()
{
    _redraw_all = true;
    _drawn_valid = false;
}

void OtaScreen::set_view(const View& view)
{
    _view = view;
}

void OtaScreen::draw_bar(size_t written, size_t total)
{
    const int width = bar_width();
    if (width <= 0) return;

    const int filled = bar_filled_for(written, total);

    // Полная отрисовка — только когда на панели полосы нет или сменился
    // масштаб. Иначе на каждой порции данных заливался бы весь прямоугольник
    // фона, а затем поверх него — заполнение: на трёхмиллионном образе это
    // сотни полных заливок 900x26, и панель показывает это мерцанием.
    const bool fresh = _bar_filled < 0 || _bar_total != total || _bar_filled > filled;
    const int bar_r = kBarH / 2;
    const int inner_x = kMargin + 2;
    const int inner_y = kBarY + 2;
    const int inner_h = kBarH - 4;
    const int inner_r = bar_r - 2;
    if (fresh) {
        M5.Display.fillRoundRect(kMargin, kBarY, width, kBarH, bar_r, theme::kTrack);
        if (filled > 0) M5.Display.fillRoundRect(inner_x, inner_y, filled, inner_h, inner_r, kColorBar);
        M5.Display.drawRoundRect(kMargin, kBarY, width, kBarH, bar_r, kColorValue);
    } else if (filled > _bar_filled) {
        // Только прирост: заливаем строго внутри рамки, не задевая её. Прямоугольник
        // на всю высоту внутренней полосы допустим лишь в её середине: на
        // скруглённых концах он залезал бы на рамку (угол заполнения выходил за
        // неё). Поэтому конец полосы перерисовываем скруглённым, а пока ширина
        // меньше диаметра скругления — перерисовываем заполнение целиком.
        if (_bar_filled < inner_r * 2) {
            M5.Display.fillRoundRect(inner_x, inner_y, filled, inner_h, inner_r, kColorBar);
        } else {
            M5.Display.fillRect(inner_x + _bar_filled - inner_r, inner_y, filled - _bar_filled, inner_h, kColorBar);
            M5.Display.fillRoundRect(inner_x + filled - inner_r * 2, inner_y, inner_r * 2, inner_h, inner_r, kColorBar);
        }
    }
    _bar_filled = filled;
    _bar_total = total;

    char label[64];
    progress_label(written, total, label, sizeof(label));
    // Подпись перерисовываем только при смене текста: «2.11 МиБ из 2.99 МиБ
    // (70 %)» меняется раз в несколько порций, а не на каждой, и рисовать её
    // вхолостую — тоже мерцание.
    if (strcmp(label, _bar_label) != 0) {
        M5.Display.fillRect(kMargin, kBarLabelY - 2, width, 22, ui::theme::kBg);
        ui::text(label, kMargin, kBarLabelY, kColorFaint);
        snprintf(_bar_label, sizeof(_bar_label), "%s", label);
    }
}

void OtaScreen::invalidate()
{
    _redraw_all = true;
    _drawn_valid = false;
}

OtaScreen::Request OtaScreen::onKey(const hw::KeyEvent& ev)
{
    const bool is_special = ev.type == hw::KeyEvent::Type::Special;
    const bool is_char = ev.type == hw::KeyEvent::Type::Char && ev.utf8[0] != '\0';

    // Список релизов: у него свои клавиши, и они проверяются раньше общих.
    // Иначе Enter на строке списка означал бы «проверить образ» — а образа
    // ещё нет: его сначала надо скачать.
    //
    // Ctrl+Tab — переключение вкладки. Проверяется раньше списка: иначе из
    // списка на «С карты» было бы не перейти — ветка списка возвращает ответ
    // на всё, что ей незнакомо.
    if (ev.ctrl && is_special && ev.special == keymap::Special::Tab) return Request::SwitchTab;

    // Ctrl+H — «обновить список». Вкладка «H», потому что «R» занята
    // перезагрузкой: перезагрузить плату и перечитать список — разные
    // действия, и путать их нельзя. Работает и после записи: вернуться к
    // списку, чтобы поставить другую версию, — обычное дело.
    //
    // Проверяется РАНЬШЕ ветки списка: та возвращает `Request::None` на всё
    // незнакомое, и Ctrl+H до общей проверки не доходил — на заполненном
    // списке клавиша молчала, хотя подсказка её обещала. Отсюда же работает
    // и пустой список (пригодных релизов могло не быть вовсе): тогда `↑↓` и
    // `Enter` делать нечего, а перечитать — единственное осмысленное действие.
    //
    // Исключение — идущая запись: она блокирующая, и кадры с клавишами в неё
    // не попадают вовсе; проверка стоит ради честности условия, а не работы.
    if (_view.tab == Tab::Github && is_char && ev.ctrl && (strcmp(ev.utf8, "h") == 0 || strcmp(ev.utf8, "р") == 0)) {
        const bool busy =
            _view.phase == Phase::Checking || _view.phase == Phase::Writing || _view.phase == Phase::Downloading;
        if (!busy) return Request::LoadReleases;
    }

    if (_view.tab == Tab::Github && _view.phase == Phase::List) {
        if (is_special && ev.special == keymap::Special::Up) return move_selection(-1);
        if (is_special && ev.special == keymap::Special::Down) return move_selection(1);
        if (is_special && ev.special == keymap::Special::Enter) return Request::DownloadRelease;
        if (is_special && ev.special == keymap::Special::Escape) return Request::Close;
        return Request::None;
    }

    // Вкладка GitHub без списка: читать его единственное осмысленное действие.
    // Enter здесь НЕ должен уходить в проверку файла с карты — на этой вкладке
    // человек смотрит на релизы, и «проверяю /firmware.bin» было бы ответом не
    // на тот вопрос. Остальные клавиши — общие (Esc, Ctrl+Tab).
    //
    // Только до списка: после скачивания фаза `Written`/`Failed`, и там нужны
    // общие клавиши — «R — перезагрузиться» иначе не дошло бы до экрана, и
    // записанная прошивка не запускалась бы без выключения питания.
    if (_view.tab == Tab::Github && (_view.phase == Phase::Idle || _view.phase == Phase::Loading)) {
        if (is_special && ev.special == keymap::Special::Enter) return Request::LoadReleases;
        if (is_special && ev.special == keymap::Special::Escape) return Request::Close;
        return Request::None;
    }

    if (is_special && ev.special == keymap::Special::Escape) return Request::Close;

    // R — перезагрузка после записи. В ЙЦУКЕН это «к». Проверяется до вкладки:
    // после скачивания с GitHub вкладка остаётся «С GitHub», и без этого
    // записанная оттуда прошивка не запустилась бы иначе как выключением
    // питания — а экранная подсказка обещает именно R.
    if (!ev.ctrl && is_char && (strcmp(ev.utf8, "r") == 0 || strcmp(ev.utf8, "к") == 0)) {
        if (_view.phase == Phase::Written) return Request::Reboot;
        return Request::None;
    }

    // Проверить и записать можно только выбранный файл на карте: на вкладке
    // GitHub образа ещё нет — там скачивание (`Enter` в списке), и «проверяю
    // /firmware.bin» после неудачного скачивания было бы ответом не на тот
    // вопрос. Поэтому дальше — только вкладка «С карты».
    if (_view.tab != Tab::Local) return Request::None;

    // Проверить образ можно всегда, кроме момента, когда уже идёт работа:
    // второй проверки поверх записи быть не может, а поверх проверки — обе
    // бессмысленны.
    const bool busy = _view.phase == Phase::Checking || _view.phase == Phase::Writing ||
                      _view.phase == Phase::Loading || _view.phase == Phase::Downloading;

    if (is_special && ev.special == keymap::Special::Enter && !busy) {
        // После записи Enter ничего не проверяет: файл уже записан, и повторная
        // проверка читалась бы как «а вдруг не записалось».
        if (_view.phase == Phase::Written) return Request::None;
        return Request::Check;
    }

    // Ctrl+S — запись. Только из вердикта: иначе это «записать то, что не
    // проверяли», а именно этого экран и должен не допускать.
    if (ev.ctrl && is_char && (strcmp(ev.utf8, "s") == 0 || strcmp(ev.utf8, "ы") == 0)) {
        if (_view.phase == Phase::Verdict) return Request::Write;
        return Request::None;
    }

    return Request::None;
}

OtaScreen::Request OtaScreen::move_selection(int delta)
{
    const github::List* list = _view.releases;
    if (list == nullptr || list->count == 0) return Request::None;

    // Шаг только по границам списка: «выше первой строки» не оборачивается в
    // последнюю — на опасном экране промах стрелкой не должен менять выбор
    // на противоположный конец списка.
    const long next = static_cast<long>(_view.selected) + delta;
    if (next < 0 || next >= static_cast<long>(list->count)) return Request::None;
    _view.selected = static_cast<size_t>(next);

    // Прокрутка вручную: `visible_rows` задаёт main (зависит от высоты), а
    // экран не знает, сколько строк влезет, поэтому просто держит выбор в окне.
    if (_view.selected < _view.scroll) _view.scroll = _view.selected;
    if (_view.visible_rows > 0 && _view.selected >= _view.scroll + _view.visible_rows)
        _view.scroll = _view.selected - _view.visible_rows + 1;

    return Request::SelectRelease;
}

OtaScreen::Request OtaScreen::onTouch(int x, int y)
{
    (void)x;
    // Полоса подсказки — «назад», как на «О программе»: экран без кнопок, и
    // палец без клавиатуры должен уметь выйти.
    if (y >= ui::kHintY - 12) return Request::Close;
    return Request::None;
}

void OtaScreen::draw()
{
    const int right = ui::tray_left_edge(M5.Display.width()) - kValuePad;
    const int width = right - kMargin;

    // Список релизов, который уже нарисован, — отдельный путь. При `↑↓` меняется
    // ровно две строки, и гонять `fillScreen` на каждое нажатие незачем: экран
    // на мгновение становился чёрным, и это и было «мерцание». Раньше здесь
    // любое отличие уходило в общий `fillScreen` ниже — он и правда проще, но
    // цена в 720 строк чёрного на каждую стрелку оказалась заметной глазом.
    const bool in_list = _view.tab == Tab::Github &&
                         (_view.phase == Phase::List || _view.phase == Phase::Loading || _view.phase == Phase::Idle);
    const bool was_list =
        _drawn_valid && _drawn.tab == Tab::Github &&
        (_drawn.phase == Phase::List || _drawn.phase == Phase::Loading || _drawn.phase == Phase::Idle);

    if (!_redraw_all && _drawn_valid && in_list && was_list) {
        // Заголовок и подсказка — только если фаза правда другая: при `↑↓` они
        // те же, и лишняя перерисовка добавляла бы мерцания к мерцанию.
        if (_view.phase != _drawn.phase) {
            M5.Display.fillRect(kMargin, kTitleY - 4, right - kMargin + kValuePad, 28, theme::kBg);
            ui::header(title_for(_view.phase), kMargin, kTitleY - 2, right + kValuePad, title_color(_view.phase));

            // Разделитель над подсказкой стирается вместе с полосой, поэтому
            // при смене фазы его надо вернуть — иначе после первого же
            // «читаю список…» линия исчезла бы навсегда.
            M5.Display.fillRect(kMargin, ui::kHintY - 10, right - kMargin + kValuePad, 28, theme::kBg);
            ui::divider_h(kMargin, ui::kHintY - 8, right - kMargin + kValuePad);
            draw_hint(_view);
        }

        // Сдвиг списка (прокрутка, перечитывание) — строки съехали все сразу,
        // и двух строк мало: перерисовываем область целиком, но без `fillScreen`.
        if (_view.scroll != _drawn.scroll || strcmp(_view.list_note, _drawn.list_note) != 0) {
            draw_release_list(_view);
        } else if (_view.selected != _drawn.selected) {
            // Обычный `↑↓`: снять подсветку со старой строки, поставить на
            // новую — ровно те две строки, между которыми переехал выбор.
            const size_t rows = list_rows(_view);
            const auto repaint = [&](size_t index) {
                if (index < _view.scroll || index >= _view.scroll + rows) return;
                if (_view.releases == nullptr || index >= _view.releases->count) return;
                draw_release_row(_view, index, width, right);
            };
            repaint(_drawn.selected);
            repaint(_view.selected);
            // Фон строки доходит до края области и затирает стрелки прокрутки —
            // возвращаем их, иначе на длинном списке они исчезнут после первого
            // же нажатия.
            draw_list_arrows(_view, right, rows);
        }

        if (strcmp(_view.current_version, _drawn.current_version) != 0 || strcmp(_view.target, _drawn.target) != 0) {
            draw_pair(kListInfoY, "Установлена", _view.current_version, kColorValue);
            draw_pair(kListInfoY + kRowH, "Запись в", _view.target, kColorValue);
        }

        _drawn = _view;
        return;
    }

    if (_redraw_all || !_drawn_valid || in_list != was_list) {
        _redraw_all = false;

        M5.Display.fillScreen(ui::theme::kBg);
        ui::draw_tray(M5.Display.width());

        // Экран залит целиком — полосы на панели больше нет.
        _bar_filled = -1;
        _bar_label[0] = '\0';

        // Заголовок и подсказка меняются вместе с фазой, поэтому при полной
        // отрисовке рисуем их здесь, а при точечной — только если фаза другая.
        ui::header(title_for(_view.phase), kMargin, kTitleY - 2, right + kValuePad, title_color(_view.phase));
        ui::divider_h(kMargin, ui::kHintY - 8, right - kMargin + kValuePad);
        draw_hint(_view);

        draw_tabs(_view.tab);

        // Список релизов — отдельный режим экрана: у него нет ни «источника»,
        // ни вердикта, зато есть двадцать строк. Фаза `Idle` тоже сюда: пустой
        // список с подсказкой «Ctrl+H» полезнее, чем «Источник: не выбран».
        if (in_list) {
            draw_release_list(_view);
            draw_pair(kListInfoY, "Установлена", _view.current_version, kColorValue);
            draw_pair(kListInfoY + kRowH, "Запись в", _view.target, kColorValue);
            _drawn = _view;
            _drawn_valid = true;
            return;
        }

        // Что за образ: путь или адрес.
        ui::text("Источник", kMargin, kSourceY, kColorLabel);
        char scratch[200];
        const char* shown = ui::fit_width(
            _view.source[0] != '\0' ? _view.source : "не выбран", right - (kMargin + 220), scratch, sizeof(scratch));
        ui::text(shown, kMargin + 220, kSourceY, kColorValue);

        // Вердикт: главная строка экрана.
        if (_view.verdict[0] != '\0') {
            const uint16_t color = _view.phase == Phase::Failed ? kColorBad : kColorGood;
            ui::text("Вердикт", kMargin, kVerdictY, kColorLabel);
            const char* vshown = ui::fit_width(_view.verdict, right - (kMargin + 220), scratch, sizeof(scratch));
            ui::text(vshown, kMargin + 220, kVerdictY, color);
        }

        // Предупреждение — отдельным цветом: «версия не новее» не отказ, но и не
        // то, что стоит пролистать.
        if (_view.warning[0] != '\0') {
            const char* wshown = ui::fit_width(_view.warning, right - kMargin, scratch, sizeof(scratch));
            ui::text(wshown, kMargin, kWarningY, kColorWarn);
        }

        draw_pair(kInfoY, "Установлена", _view.current_version, kColorValue);
        draw_pair(kInfoY + kRowH, "Запись в", _view.target, kColorValue);

        if (_view.phase == Phase::Writing || _view.phase == Phase::Written || _view.phase == Phase::Downloading)
            draw_bar(_view.written, _view.total);

        _drawn = _view;
        _drawn_valid = true;
        return;
    }

    // Точечное обновление: фаза изменилась — перерисовываем заголовок,
    // подсказку и полосу, остальное только если правда изменилось.
    if (_view.phase != _drawn.phase) {
        M5.Display.fillRect(kMargin, kTitleY - 4, right - kMargin + kValuePad, 28, theme::kBg);
        ui::header(title_for(_view.phase), kMargin, kTitleY - 2, right + kValuePad, title_color(_view.phase));

        M5.Display.fillRect(kMargin, ui::kHintY - 2, right - kMargin + kValuePad, 20, ui::theme::kBg);
        draw_hint(_view);

        if (_view.phase != Phase::Writing && _view.phase != Phase::Written && _view.phase != Phase::Downloading) {
            M5.Display.fillRect(kMargin, kBarY, right - kMargin, kBarH + 34, ui::theme::kBg);
            _bar_filled = -1;  // полосы на панели больше нет
            _bar_label[0] = '\0';
        }
    }

    if (strcmp(_view.source, _drawn.source) != 0 || strcmp(_view.verdict, _drawn.verdict) != 0 ||
        strcmp(_view.warning, _drawn.warning) != 0 || strcmp(_view.current_version, _drawn.current_version) != 0 ||
        strcmp(_view.target, _drawn.target) != 0 || _view.tab != _drawn.tab || _view.selected != _drawn.selected ||
        _view.scroll != _drawn.scroll || strcmp(_view.list_note, _drawn.list_note) != 0) {
        // Содержимое изменилось — проще перерисовать кадр целиком, чем
        // вычислять, какая из пяти строк съехала. Это бывает редко: при
        // вердикте и при отказе, а не на каждой порции записи.
        M5.Display.fillScreen(ui::theme::kBg);
        invalidate();
        draw();
        return;
    }

    // Меняется только прогресс.
    if ((_view.phase == Phase::Writing || _view.phase == Phase::Downloading) &&
        (_view.written != _drawn.written || _view.total != _drawn.total)) {
        draw_bar(_view.written, _view.total);
        _drawn.written = _view.written;
        _drawn.total = _view.total;
    }
}

bool OtaScreen::dirty() const
{
    if (_redraw_all || !_drawn_valid) return true;
    if (_view.phase != _drawn.phase) return true;
    if (_view.tab != _drawn.tab) return true;
    if (_view.selected != _drawn.selected || _view.scroll != _drawn.scroll) return true;
    if (strcmp(_view.list_note, _drawn.list_note) != 0) return true;
    if (strcmp(_view.source, _drawn.source) != 0) return true;
    if (strcmp(_view.verdict, _drawn.verdict) != 0) return true;
    if (strcmp(_view.warning, _drawn.warning) != 0) return true;
    if (strcmp(_view.current_version, _drawn.current_version) != 0) return true;
    if (strcmp(_view.target, _drawn.target) != 0) return true;
    if (_view.written != _drawn.written || _view.total != _drawn.total) return true;
    return false;
}

}  // namespace ui
