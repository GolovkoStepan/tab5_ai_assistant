// Экран помощи и меню переходов.
//
// Подсказки в нижней полосе чата выросли до двух колонок и перестали помещаться
// в 1280 px: правая строка наезжала на левую. Сокращать их до нечитаемых
// аббревиатур не хотелось, поэтому команды собраны здесь, а внизу чата осталась
// одна короткая строка.
//
// Левая колонка — меню переходов: стрелки, Enter, тап. Правая — справочник по
// командам экранов; нажимать их отсюда нельзя, и это подписано.
//
// Экран не переключает себя сам: он выставляет Target, а переход делает main.

#include "ui/help_screen.h"

#include <M5Unified.h>

#include "ui/draw.h"
#include "ui/softkeyboard.h"
#include "ui/theme.h"
#include "ui/tray.h"

namespace ui {
namespace {

// --- Геометрия 1280x720 (поворот 3) -----------------------------------------
constexpr int kMargin = 16;
constexpr int kTitleY = 12;
constexpr int kListY = 84;
constexpr int kRowH = 38;

/// Левая колонка меню — до этой координаты. Правая начинается с kRightX.
constexpr int kLeftW = 470;
constexpr int kRightX = kLeftW + 40;

constexpr uint16_t kColorDim = theme::kTextDim;
constexpr uint16_t kColorFaint = theme::kTextFaint;

/// Пункт меню: подпись, клавиша и что откроется.
struct Item {
    const char* keys;
    const char* title;
    HelpScreen::Target target;
};

constexpr Item kItems[] = {
    {"Ctrl+T", "Треды", HelpScreen::Target::Threads},
    {"Ctrl+O", "Документы", HelpScreen::Target::Notes},
    {"Ctrl+A", "Настройки API", HelpScreen::Target::ApiSettings},
    {"Ctrl+G", "Параметры", HelpScreen::Target::DeviceSettings},
    {"Ctrl+W", "Wi-Fi", HelpScreen::Target::Wifi},
    {"Ctrl+B", "Напоминания", HelpScreen::Target::Reminders},
    {"Ctrl+D", "Диагностика", HelpScreen::Target::Diagnostic},
    {"Ctrl+U", "Обновление", HelpScreen::Target::Ota},
    {"Ctrl+I", "О программе", HelpScreen::Target::About},
};

constexpr int kItemCount = static_cast<int>(sizeof(kItems) / sizeof(kItems[0]));

/// Справочник команд по экранам: подпись раздела и строка команд.
struct Section {
    const char* title;
    const char* lines[4];
};

constexpr Section kSections[] = {
    // Чат и голос — один раздел: это один экран, и голос в нём такие же
    // клавиши, как отправка. Двумя разделами столбец не помещался под линию
    // подсказок после того, как добавились напоминания.
    {"Чат и голос",
        {
            "Enter — отправить · Esc — прервать или очистить",
            "↑↓ — лента · Alt+↑↓ — история · тап — прокрутка",
            "Ctrl+E — записать вопрос · Ctrl+P — озвучить",
            "Ctrl+S — в архив · Ctrl+N — новый · Ctrl+R — сброс",
        }},
    {"Документы (Ctrl+O)",
        {
            "↑ ↓ — выбор · Enter — открыть · ← → — страницы",
            "Ctrl+N — новая заметка · / — поиск",
            "Enter — править · Ctrl+S — сохранить",
            "Ctrl+Z — отмена · Del — удалить · Esc — назад",
        }},
    {"Напоминания (Ctrl+B)",
        {
            "↑↓ — выбор · Enter — сделано · Ctrl+N — новое",
            "Ctrl+E — изменить срок · Del — отложить на день",
            "Ctrl+Del — удалить · Ctrl+R — перечитать карту",
            "Текст, дата и повтор — стрелками · Esc — в чат",
        }},
    {"Треды · API · Wi-Fi · Параметры",
        {
            "↑↓ — выбор · Enter — открыть или править",
            "←→ — значение или страницы · Del — удалить",
            "Ctrl+N — новый тред · / — поиск в тредах",
            "Ctrl+S — сохранить · Esc — выход без правки",
        }},
    {"Везде",
        {
            "Ctrl+Space — раскладка ЙЦУКЕН / латиница",
            // Без A164 вместо строки подсказок внизу стоит панель с кнопками.
            // Сказать об этом важнее, чем повторить «Esc — назад».
            "Без A164 внизу кнопки · «Клавиши» — буквы",
            "Ctrl+G — параметры · Ctrl+M — меню",
            "Ctrl+U — обновление · Ctrl+I — о программе",
        }},
    // Обновление — единственный раздел, где клавиши зависят от вкладки, и
    // спутать их легко: Enter на «С GitHub» скачивает, на «С карты» только
    // проверяет. Поэтому он здесь отдельным разделом, а не двумя строчками
    // в общем списке.
    {"Обновление (Ctrl+U)",
        {
            "С GitHub: ↑↓ — версия · Enter — скачать и записать",
            "Ctrl+H — прочитать список · Ctrl+Tab — вкладка",
            "С карты: Enter — проверить · Ctrl+S — записать",
            "R — перезагрузиться · Esc — назад",
        }},
};

constexpr int kSectionCount = static_cast<int>(sizeof(kSections) / sizeof(kSections[0]));

}  // namespace

void HelpScreen::onEnter()
{
    _selected = 0;
    _drawn_selected = -1;
    _target = Target::None;
    _redraw_all = true;
}

HelpScreen::Target HelpScreen::take_target()
{
    const Target t = _target;
    _target = Target::None;
    return t;
}

bool HelpScreen::onKey(const hw::KeyEvent& ev)
{
    if (ev.type == hw::KeyEvent::Type::Special) {
        switch (ev.special) {
        case keymap::Special::Escape: return true;

        case keymap::Special::Up:
            if (_selected > 0) --_selected;
            return false;

        case keymap::Special::Down:
            if (_selected + 1 < kItemCount) ++_selected;
            return false;

        case keymap::Special::Enter:
        case keymap::Special::Space: _target = kItems[_selected].target; return false;

        default: return false;
        }
    }

    // Ctrl+M, Ctrl+W, Ctrl+A разбирает main до того, как событие дойдёт сюда:
    // это глобальные команды, и они работают с любого экрана. Здесь остаются
    // только стрелки, Enter и Esc — то, что принадлежит самому меню.

    return false;
}

void HelpScreen::force_redraw()
{
    _redraw_all = true;
}

bool HelpScreen::onTouch(int x, int y)
{
    if (x >= kLeftW) return false;

    const int row = (y - kListY) / kRowH;
    if (row < 0 || row >= kItemCount) return false;

    // Повторный тап по выбранному пункту открывает его — как в списке тредов
    // и в архиве. Иначе на устройстве без клавиатуры меню было бы тупиком.
    if (row == _selected) {
        _target = kItems[row].target;
        return true;
    }

    _selected = row;
    return true;
}

void HelpScreen::draw()
{
    if (_redraw_all) {
        _redraw_all = false;
        M5.Display.fillScreen(theme::kBg);
        draw_rows();
        _drawn_selected = _selected;

        ui::divider_h(0, ui::kHintY - 8, M5.Display.width());
        // Все подсказки меню — внизу, как на остальных экранах. Раньше
        // «Ctrl+M — закрыть» стояла справа в шапке, то есть на месте трея:
        // подсказка про закрытие оказывалась в том углу, который читают как
        // состояние устройства, и спорила со значками Wi-Fi и батареи.
        // Кнопки вместо подсказки, когда A164 нет: стрелки в полосе панели, а
        // здесь — открыть и закрыть.
        const ui::SoftAction a[] = {ui::soft_action_special("Открыть", keymap::Special::Enter),
            ui::soft_action_special("Закрыть", keymap::Special::Escape)};
        if (!ui::soft_hints(a, 2, false)) return;
        ui::text("↑ ↓ — выбор · Enter — открыть · Esc или Ctrl+M — закрыть", kMargin, ui::kHintY, kColorFaint);
        return;
    }

    if (_drawn_selected != _selected) draw_selection();
}

void HelpScreen::draw_rows()
{
    ui::header("Меню и команды", kMargin, kTitleY - 2, ui::tray_left_edge(M5.Display.width()));
    ui::draw_tray(M5.Display.width());

    // Заголовки колонок: без них неясно, что слева можно нажимать, а справа
    // нельзя. Это единственное место, где разница вообще видна.
    ui::text("Перейти", kMargin, kListY - 32, kColorFaint);
    ui::text("Команды", kRightX, kListY - 32, kColorFaint);

    for (int i = 0; i < kItemCount; ++i) {
        const int y = kListY + i * kRowH;

        // Клавиша — пилюля на приподнятой поверхности и отдельной колонкой:
        // так список читается как таблица, и глазу не надо искать сочетание
        // внутри строки.
        M5.Display.fillRoundRect(kMargin, y + 6, 88, 26, 8, theme::kSurface);
        ui::text(kItems[i].keys, kMargin + 10, y + 10, kColorDim, theme::kSurface);
        ui::text(kItems[i].title, kMargin + 100, y + 10, theme::kText);
    }

    // Разделитель колонок: без него правая часть читалась бы как продолжение
    // строк меню.
    const int list_h = kItemCount * kRowH;
    ui::divider_v(kLeftW, kListY - 8, list_h + 8);

    int y = kListY;
    for (int s = 0; s < kSectionCount; ++s) {
        // Акцентная полоска перед названием раздела — как у заголовка экрана.
        M5.Display.fillRoundRect(kRightX, y + 2, 3, 14, 1, theme::kCyan);
        ui::text(kSections[s].title, kRightX + 10, y, theme::kCyan);
        y += 20;
        for (int l = 0; l < 4; ++l) {
            if (kSections[s].lines[l] == nullptr) break;
            ui::text(kSections[s].lines[l], kRightX + 10, y, kColorDim);
            y += 19;
        }
        // Зазор между разделами — 2, а не 12: разделов шесть, по четыре
        // строки. С прежними отступами последняя строка уходила под линию над
        // подсказкой (684, см. kHintY), и «R — перезагрузиться» накрывалась
        // подсказкой меню. Сейчас столбец кончается на 672.
        y += 2;
    }

    draw_selection();
}

void HelpScreen::draw_selection()
{
    const auto paint = [this](int row, bool selected) {
        const int y = kListY + row * kRowH;
        // Стираем прежнюю строку целиком (включая «уголки» скругления), затем
        // либо подложку выбора с акцентной полосой, либо просто фон.
        ui::clear_selection(kMargin - 4, y, kLeftW - kMargin, kRowH);
        if (selected) ui::selection(kMargin - 4, y + 2, kLeftW - kMargin - 8, kRowH - 4);
        M5.Display.fillRoundRect(kMargin, y + 6, 88, 26, 8, selected ? theme::kSurfaceRaised : theme::kSurface);
        ui::text(kItems[row].keys, kMargin + 10, y + 10, selected ? theme::kText : kColorDim,
            selected ? theme::kSurfaceRaised : theme::kSurface);
        ui::text(kItems[row].title, kMargin + 100, y + 10, theme::kText, selected ? theme::kAccentSoft : theme::kBg);
    };

    // Стираем по нарисованному номеру, а не по предыдущему выбору: между
    // кадрами могло пройти несколько нажатий.
    if (_drawn_selected >= 0 && _drawn_selected < kItemCount && _drawn_selected != _selected)
        paint(_drawn_selected, false);

    paint(_selected, true);
    _drawn_selected = _selected;
}

}  // namespace ui
