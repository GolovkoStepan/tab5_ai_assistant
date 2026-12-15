// Экран напоминаний.
//
// Список перечитывается с карты при каждом входе: напоминание мог поставить
// агент голосом, пока экран был закрыт, и копия в памяти устарела бы молча.
//
// Порядок строк — не порядок хранения. В файле записи лежат как добавлены
// (инструменты агента адресуют их по индексу), а на экране важнее «что пора»
// сверху: просроченное, сегодняшнее, ближайшее, потом выполненные. Поэтому
// экран держит свой порядок показа (`_order`), а не переставляет записи.
//
// Строка состояния зависит от часов. Если RTC не выставлен, напоминания
// показываются, но без «просрочено»: без времени это была бы выдумка. Об этом
// сказано в заголовке, а не молчанием.

#include "ui/reminders_screen.h"

#include <M5Unified.h>
#include <stdarg.h>
#include <stdio.h>
#include <string.h>

#include "ui/draw.h"
#include "ui/softkeyboard.h"
#include "ui/theme.h"
#include "ui/tray.h"
#include "util/text_edit.h"

namespace ui {
namespace {

// --- Геометрия 1280x720 (поворот 3) -----------------------------------------
constexpr int kMargin = 16;
constexpr int kTitleY = 12;
constexpr int kListY = 76;
constexpr int kRowH = 34;
/// Нижняя полоса: сообщение и подсказка. Начинается там, где кончается список
/// (76 + 15·34 = 586): щель осталась бы от предыдущего экрана, и в ней висели
/// бы части его содержимого.
constexpr int kFooterYFull = kListY + 15 * kRowH;

int footer_y()
{
    return kFooterYFull + ui::soft_shift();
}
int error_y()
{
    return footer_y() + 34;
}

int visible_rows()
{
    return (footer_y() - kListY) / kRowH;
}

/// Ширина полосы прокрутки и её левый край.
constexpr int kScrollW = 6;
int scrollbar_x()
{
    return M5.Display.width() - kScrollW;
}

constexpr uint16_t kColorDim = theme::kTextDim;
constexpr uint16_t kColorFaint = theme::kTextFaint;
constexpr uint16_t kColorBad = theme::kDanger;
constexpr uint16_t kColorDue = theme::kWarn;
constexpr uint16_t kColorDone = theme::kTextFaint;
constexpr uint16_t kColorFrame = theme::kBorder;

bool is_char(const hw::KeyEvent& ev)
{
    return ev.type == hw::KeyEvent::Type::Char && ev.utf8[0] != '\0';
}

/// Совпадают ли записи по всему, что видно человеку.
///
/// Сравнивается по полям, а не `memcmp`: в структуре есть выравнивание, и
/// побайтовое сравнение ловило бы неинициализированные байты как изменение.
bool same_item(const reminder::Item& a, const reminder::Item& b)
{
    return strcmp(a.text, b.text) == 0 && a.year == b.year && a.month == b.month && a.day == b.day &&
           a.hour == b.hour && a.minute == b.minute && a.has_time == b.has_time && a.repeat_days == b.repeat_days &&
           a.archived == b.archived && a.done_year == b.done_year && a.done_month == b.done_month &&
           a.done_day == b.done_day;
}

/// Ctrl+<латинская буква> или та же клавиша в ЙЦУКЕН.
bool is_ctrl(const hw::KeyEvent& ev, char latin, const char* cyrillic)
{
    if (!ev.ctrl || !is_char(ev)) return false;
    if (ev.utf8[0] == latin && ev.utf8[1] == '\0') return true;
    return cyrillic != nullptr && strcmp(ev.utf8, cyrillic) == 0;
}

}  // namespace

void RemindersScreen::init(hw::ReminderStore& store)
{
    _store = &store;
}

/// Индекс выбранной записи в хранилище.
///
/// Возвращает false, если выбранного нет или список успел укоротиться: агент
/// мог удалить запись в ту же секунду, что человек нажал клавишу, а `_order`
/// хранит индексы на момент прошлой сортировки. Проверка границы дешевле
/// чтения за концом массива.
bool RemindersScreen::selected_index(size_t* out) const
{
    if (out == nullptr || _store == nullptr) return false;
    if (_selected < 0 || _selected >= static_cast<int>(_order_count)) return false;
    const size_t index = _order[_selected];
    if (index >= _store->list().count) return false;
    *out = index;
    return true;
}

bool RemindersScreen::now(reminder::Moment* out) const
{
    // Условие «часы осмысленны» живёт в хранилище, а не здесь: если однажды
    // изменится (например, появится второй источник времени), правило не
    // разойдётся между экраном и инструментами агента.
    return hw::ReminderStore::now(out);
}

void RemindersScreen::onEnter()
{
    _mode = Mode::List;
    _selected = 0;
    _first = 0;
    _error[0] = '\0';
    _notice_ok = false;
    _text[0] = '\0';
    _text_len = 0;

    reload();
    _checked_ms = millis();

    _need_clear = true;
    _redraw_all = true;
}

void RemindersScreen::onExit()
{
    // Незавершённый ввод не должен пережить уход с экрана: иначе следующее
    // открытие показало бы форму с чужим текстом в поле. Панель сворачивает
    // main при любом переходе (switch_screen → show_bar), здесь её не трогаем.
    _mode = Mode::List;
    _text[0] = '\0';
    _text_len = 0;
}

bool RemindersScreen::reload()
{
    bool ok = false;
    if (_store != nullptr) {
        ok = _store->begin();
        if (!ok) {
            // Без карты сохранить нечего, а пустой список читался бы как «у
            // меня ничего не было». Говорим причину прямо, различая «нет
            // карты» и «файл не разобран»: во втором случае карта на месте, и
            // человеку нужно чинить файл, а не искать SD.
            // Цвет отказа, а не подтверждения: notice() помечает сообщение
            // успешным, а здесь говорить нечего.
            if (_store->card_ok()) {
                fail("Файл /reminders.json не разобран · поправьте его или удалите: rm /reminders.json yes");
            } else {
                fail("Карта недоступна: напоминания не прочитать и не сохранить");
            }
        } else if (_store->skipped() > 0) {
            // Молчать нельзя: «напоминаний меньше, чем было» человек спишет на
            // своё забывание, а не на испорченный файл.
            char msg[160];
            snprintf(msg, sizeof(msg), "Не прочитано записей: %u · Ctrl+N добавит заново",
                static_cast<unsigned>(_store->skipped()));
            notice(msg);
        }
    }

    sort_rows();
    _redraw_all = true;
    return ok;
}

void RemindersScreen::sort_rows()
{
    _order_count = 0;
    if (_store == nullptr) return;

    reminder::List& list = _store->list();

    reminder::Moment current{};
    const bool have_today = now(&current);

    // Три группы: наступившие, будущие, выполненные. Проход в три шага дешевле
    // сортировки с компаратором и предсказуем: порядок не зависит от
    // устойчивости сортировки.
    for (int group = 0; group < 3; ++group) {
        size_t bucket[reminder::kMaxReminders];
        size_t n = 0;

        for (size_t i = 0; i < list.count; ++i) {
            const reminder::Item& item = list.items[i];
            const reminder::State st =
                have_today ? reminder::state_on(item, current, nullptr, nullptr) : reminder::State::Ok;

            const int g = item.archived ? 2 : (have_today && st != reminder::State::Ok ? 0 : 1);
            if (g != group) continue;
            bucket[n++] = i;
        }

        // Вставками: на 64 записях это в худшем случае 2000 сравнений, а
        // порядок нужен по сроку, а не по индексу.
        for (size_t i = 1; i < n; ++i) {
            const size_t key = bucket[i];
            const reminder::Item& a = list.items[key];
            const long ka = reminder::due_minutes(a);
            size_t j = i;
            while (j > 0) {
                const reminder::Item& b = list.items[bucket[j - 1]];
                const long kb = reminder::due_minutes(b);
                // Наступившие и будущие — по возрастанию срока (раньше сверху);
                // выполненные — по убыванию даты выполнения (свежее сверху).
                const bool stop = group == 2 ? (ka <= kb) : (ka >= kb);
                if (stop) break;
                bucket[j] = bucket[j - 1];
                --j;
            }
            bucket[j] = key;
        }

        for (size_t i = 0; i < n; ++i)
            _order[_order_count++] = bucket[i];
    }

    // Отпечаток снимается здесь же: после этой точки порядок и состояние
    // строк отвечают тому, что в памяти, и tick() не станет перерисовывать
    // список из-за собственной же правки.
    _signature = signature();
}

void RemindersScreen::clamp_scroll()
{
    const int count = static_cast<int>(_order_count);
    if (count <= visible_rows()) {
        _first = 0;
        return;
    }
    if (_first > _selected) _first = _selected;
    if (_selected >= _first + visible_rows()) _first = _selected - visible_rows() + 1;
    if (_first < 0) _first = 0;
    if (_first > count - visible_rows()) _first = count - visible_rows();
}

/// Отпечаток списка: количество, тексты и даты. Сравнивается в tick(), чтобы
/// заметить правку агента. Хеш, а не сравнение с копией: копия списка — это
/// ещё 8 КБ в памяти устройства ради ответа «изменилось ли».
size_t RemindersScreen::signature() const
{
    if (_store == nullptr) return 0;
    reminder::List& list = _store->list();

    // FNV-1a: дешёвая и без таблиц. Коллизия здесь не страшна — она только
    // отложила бы перерисовку до следующего изменения, а не испортила данные.
    size_t h = 2166136261u;
    auto eat = [&h](const void* data, size_t n) {
        const unsigned char* p = static_cast<const unsigned char*>(data);
        for (size_t i = 0; i < n; ++i) {
            h ^= p[i];
            h *= 16777619u;
        }
    };

    eat(&list.count, sizeof(list.count));
    for (size_t i = 0; i < list.count; ++i) {
        const reminder::Item& item = list.items[i];
        eat(item.text, strlen(item.text));
        eat(&item.year, sizeof(item.year));
        eat(&item.month, sizeof(item.month));
        eat(&item.day, sizeof(item.day));
        eat(&item.hour, sizeof(item.hour));
        eat(&item.minute, sizeof(item.minute));
        eat(&item.has_time, sizeof(item.has_time));
        eat(&item.repeat_days, sizeof(item.repeat_days));
        eat(&item.done_year, sizeof(item.done_year));
        eat(&item.archived, sizeof(item.archived));
    }
    // Сегодняшняя дата — часть отпечатка. Без неё в полночь «сегодня» не
    // превратилось бы в «просрочено на 1 день»: строки те же, отпечаток тот
    // же, и экран ждал бы нажатия клавиши. Смена суток — такое же внешнее
    // изменение, как правка агентом.
    reminder::Moment current{};
    if (now(&current)) {
        eat(&current.year, sizeof(current.year));
        eat(&current.month, sizeof(current.month));
        eat(&current.day, sizeof(current.day));
        // Часы и минуты входят в отпечаток: срок «через 2 минуты» переходит в
        // «пора» сам, без нажатия клавиши. Без этого список показывал бы «через
        // 2 минуты» и через полчаса — цифра застыла бы на месте.
        eat(&current.hour, sizeof(current.hour));
        eat(&current.minute, sizeof(current.minute));
    } else {
        // Часы не выставлены — тоже состояние: когда их выставят, состояние
        // строк должно пересчитаться без вмешательства человека.
        const char none = '-';
        eat(&none, 1);
    }
    return h;
}

void RemindersScreen::tick()
{
    if (_store == nullptr) return;

    // Раз в секунду: изменения приходят от человека или от модели, а не сами.
    // Чаще — это лишняя работа в кадре, реже — список отстаёт на глазах.
    const unsigned long now = millis();
    if (now - _checked_ms < 1000) return;
    _checked_ms = now;

    if (signature() == _signature) return;

    // Список изменился не нами (агент поставил или отметил). Перечитывать
    // карту не нужно: изменения уже в том же хранилище, что видит экран.
    const Mode was = _mode;
    if (was == Mode::DueEdit) {
        // Правка открыта — смотрим не на отпечаток списка, а на саму правимую
        // запись: отпечаток включает сегодняшнюю дату, и в полночь он меняется
        // сам по себе, а терять набранные поля из-за этого незачем.
        //
        // Проверка нужна потому, что индекс мог уехать: агент отметил запись
        // выполненной (она ушла в конец и поменялась местами с другой) или
        // удалил её. Сохранение по старому индексу переписало бы срок чужому
        // напоминанию — это хуже, чем отменить правку.
        const bool gone = _edit_index >= _store->list().count;
        if (!gone && same_item(_store->list().items[_edit_index], _edit_before)) {
            // Та же запись, ничего не изменилось — отпечаток просто обновляем,
            // чтобы не проверять заново каждую секунду.
            _signature = signature();
            return;
        }
        cancel_edit();
        fail("Список изменился — правка отменена, выберите заново");
        sort_rows();
        if (_selected >= static_cast<int>(_order_count)) {
            _selected = _order_count > 0 ? static_cast<int>(_order_count) - 1 : 0;
        }
        clamp_scroll();
        return;
    }
    sort_rows();
    if (was == Mode::List) {
        if (_selected >= static_cast<int>(_order_count)) {
            _selected = _order_count > 0 ? static_cast<int>(_order_count) - 1 : 0;
        }
        clamp_scroll();
    }
    _redraw_all = true;
}

void RemindersScreen::notice(const char* text)
{
    snprintf(_error, sizeof(_error), "%s", text);
    _notice_ok = true;
    Serial.printf("Напоминания: экран — %s\n", text);
    _redraw_all = true;
}

void RemindersScreen::fail(const char* fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(_error, sizeof(_error), fmt, ap);
    va_end(ap);
    _notice_ok = false;
    Serial.printf("Напоминания: отказ — %s\n", _error);
    _redraw_all = true;
}

size_t RemindersScreen::due_count() const
{
    if (_store == nullptr) return 0;
    reminder::Moment current{};
    if (!now(&current)) return 0;
    return reminder::due_count(_store->list(), current);
}

void RemindersScreen::row_state_text(size_t index, char* out, size_t out_len) const
{
    if (out == nullptr || out_len == 0) return;
    out[0] = '\0';
    if (_store == nullptr || index >= _store->list().count) return;

    reminder::Moment current{};
    if (!now(&current)) {
        // Без часов единственное честное состояние — «не посчитать».
        snprintf(out, out_len, "нет часов");
        return;
    }

    long days_left = 0;
    long minutes_left = 0;
    const reminder::Item& item = _store->list().items[index];
    const reminder::State st = reminder::state_on(item, current, &days_left, &minutes_left);
    reminder::state_text(item, st, days_left, minutes_left, out, out_len);
}

// --- Создание и правка ------------------------------------------------------

void RemindersScreen::begin_create()
{
    if (_store == nullptr) return;

    // Файл не разобран или карты нет — создавать нельзя: первое же сохранение
    // заменило бы битый файл пустым списком с одной записью.
    if (!_store->ready()) {
        if (_store->card_ok()) {
            fail("Файл /reminders.json не разобран · поправьте его или удалите: rm /reminders.json yes");
        } else {
            fail("Карта недоступна: напоминания не прочитать и не сохранить");
        }
        return;
    }

    if (_store->list().count >= reminder::kMaxReminders) {
        fail("Список полон: %u напоминаний · удалите ненужные (Ctrl+Del)",
            static_cast<unsigned>(reminder::kMaxReminders));
        return;
    }

    _mode = Mode::CreateText;
    _text[0] = '\0';
    _text_len = 0;
    _repeat = 0;
    _field = Field::Day;

    // Дата по умолчанию — сегодня плюс месяц: «напомни про фильтр» почти всегда
    // значит «не сегодня». Месяц, а не 90 дней: если человек ничего не правит,
    // срок через месяц — разумная середина между «завтра» и «через год».
    int y = 0;
    int m = 0;
    int d = 0;
    int hh = 0;
    int mm = 0;
    reminder::Moment current{};
    if (now(&current)) {
        y = current.year;
        m = current.month;
        d = current.day;
        hh = current.hour;
        mm = current.minute;
        if (!reminder::add_days(y, m, d, 30, &y, &m, &d)) {
            y = 2026;
            m = 1;
            d = 1;
        }
    } else {
        // Часы не выставлены: подставляем начало диапазона. Править всё равно
        // придётся, а пустые поля выглядели бы поломкой.
        y = 2026;
        m = 1;
        d = 1;
    }
    _year = y;
    _month = m;
    _day = d;
    // Время по умолчанию — то же, что сейчас, но срок «на весь день»: если
    // человек включит время, ему останется поправить минуту, а не набирать с
    // нуля. Значение видно только после включения переключателя.
    _hour = hh;
    _minute = mm;
    _has_time = false;
    (void)_field;

    _error[0] = '\0';
    _notice_ok = false;

    // Без A164 текст набирают пальцем — нужны буквы.
    ui::soft_keyboard().show_full();
    _redraw_all = true;
}

void RemindersScreen::begin_due_edit()
{
    size_t index = 0;
    if (!selected_index(&index)) return;

    const reminder::Item& item = _store->list().items[index];
    if (item.archived) {
        fail("Выполненное не сдвинуть · Ctrl+Del — удалить");
        return;
    }

    _mode = Mode::DueEdit;
    _edit_index = index;
    // Копия — чтобы tick() заметил, что запись изменили под нами (агент).
    _edit_before = item;
    _year = item.year;
    _month = item.month;
    _day = item.day;
    _hour = item.hour;
    _minute = item.minute;
    _has_time = item.has_time;
    _repeat = item.repeat_days;
    _field = Field::Day;
    _error[0] = '\0';
    _notice_ok = false;

    ui::soft_keyboard().show_full();
    _redraw_all = true;
}

void RemindersScreen::step_field(int delta)
{
    switch (_field) {
    case Field::Day: {
        // День меняется в пределах месяца: «31» в апреле не должен появляться
        // даже на мгновение, иначе apply() откажет без понятной причины.
        const int dim = reminder::days_in_month(_year, _month);
        _day += delta;
        if (_day > dim) _day = 1;
        if (_day < 1) _day = dim;
        break;
    }
    case Field::Month: {
        _month += delta;
        if (_month > 12) _month = 1;
        if (_month < 1) _month = 12;
        // При смене месяца день мог стать несуществующим: 31 марта → февраль.
        const int dim = reminder::days_in_month(_year, _month);
        if (_day > dim) _day = dim;
        break;
    }
    case Field::Year: {
        _year += delta;
        if (_year < 2020) _year = 2099;
        if (_year > 2099) _year = 2020;
        const int dim = reminder::days_in_month(_year, _month);
        if (_day > dim) _day = dim;
        break;
    }
    case Field::TimeOn: {
        // Переключатель, а не число: включил время — правятся часы и минуты.
        // Начальные значения уже стоят (текущие часы при создании, срок при
        // правке), поэтому включение не обнуляет срок на «00:00».
        _has_time = !_has_time;
        break;
    }
    case Field::Hour: {
        _hour += delta;
        if (_hour > 23) _hour = 0;
        if (_hour < 0) _hour = 23;
        break;
    }
    case Field::Minute: {
        _minute += delta;
        if (_minute > 59) _minute = 0;
        if (_minute < 0) _minute = 59;
        break;
    }
    case Field::Repeat: {
        // Шаг повтора — из готовых значений, а не любое число: набирать 365
        // стрелками бессмысленно, а типичные сроки человек узнаёт в списке.
        static const int kSteps[] = {0, 1, 7, 14, 30, 90, 180, 365, 730, 3650};
        constexpr int kCount = static_cast<int>(sizeof(kSteps) / sizeof(kSteps[0]));
        int at = 0;
        for (int i = 0; i < kCount; ++i) {
            if (kSteps[i] == _repeat) {
                at = i;
                break;
            }
        }
        at += delta;
        if (at < 0) at = 0;
        if (at >= kCount) at = kCount - 1;
        _repeat = kSteps[at];
        break;
    }
    case Field::Count: break;
    }
    _redraw_all = true;
}

void RemindersScreen::next_field(int delta)
{
    // Часы и минуты существуют, только когда время включено: без этого
    // условия стрелка «вправо» уводила бы фокус в поля, которых на экране нет,
    // и нажатия выглядели бы потерянными.
    const bool skip_time = !_has_time;
    int f = static_cast<int>(_field);
    const int count = static_cast<int>(Field::Count);

    for (int step = 0; step < count; ++step) {
        f += delta;
        if (f < 0) f = count - 1;
        if (f >= count) f = 0;
        const Field candidate = static_cast<Field>(f);
        if (skip_time && (candidate == Field::Hour || candidate == Field::Minute)) continue;
        break;
    }

    _field = static_cast<Field>(f);
    _redraw_all = true;
}

void RemindersScreen::cancel_edit()
{
    _mode = Mode::List;
    _text[0] = '\0';
    _text_len = 0;
    _error[0] = '\0';
    _notice_ok = false;
    ui::soft_keyboard().show_bar();
    _redraw_all = true;
}

void RemindersScreen::apply()
{
    if (_store == nullptr) return;

    char err[192];

    if (_mode == Mode::CreateText || _mode == Mode::CreateDue) {
        if (_text_len == 0) {
            fail("Наберите текст напоминания");
            return;
        }

        reminder::Draft draft;
        draft.text = _text;
        draft.text_len = _text_len;
        draft.year = _year;
        draft.month = _month;
        draft.day = _day;
        draft.hour = _hour;
        draft.minute = _minute;
        draft.has_time = _has_time;
        draft.repeat_days = _repeat;

        if (!reminder::validate(draft, err, sizeof(err))) {
            fail("%s", err);
            return;
        }

        // Срок в прошлом отказываем на экране так же, как инструмент агента:
        // иначе «вчера» сохранится и человек увидит «просрочено на 1 день»
        // сразу после того, как поставил напоминание.
        reminder::Item probe{};
        memcpy(probe.text, _text, _text_len);
        probe.text[_text_len] = '\0';
        probe.year = static_cast<uint16_t>(_year);
        probe.month = static_cast<uint8_t>(_month);
        probe.day = static_cast<uint8_t>(_day);
        probe.hour = static_cast<uint8_t>(_has_time ? _hour : 0);
        probe.minute = static_cast<uint8_t>(_has_time ? _minute : 0);
        probe.has_time = _has_time;
        reminder::Moment current{};
        if (now(&current) && reminder::is_past(probe, current)) {
            fail("Этот срок уже прошёл — поправьте дату");
            return;
        }

        if (!reminder::add(_store->list(), draft, err, sizeof(err))) {
            fail("%s", err);
            return;
        }

        // Записали в память — сразу на карту. Не вышло — убираем запись:
        // «добавил, но не сохранил» выглядело бы как работающее напоминание,
        // которого после перезагрузки нет.
        if (!_store->save(err, sizeof(err))) {
            reminder::remove(_store->list(), _store->list().count - 1);
            fail("Не сохранилось: %s", err);
            return;
        }

        if (_has_time) {
            Serial.printf("Напоминания: добавлено «%s» на %02d.%02d.%04d %02d:%02d, повтор %d\n", _text, _day, _month,
                _year, _hour, _minute, _repeat);
        } else {
            Serial.printf(
                "Напоминания: добавлено «%s» на %02d.%02d.%04d, повтор %d\n", _text, _day, _month, _year, _repeat);
        }

        const size_t added = _store->list().count - 1;
        _mode = Mode::List;
        _text[0] = '\0';
        _text_len = 0;
        ui::soft_keyboard().show_bar();
        sort_rows();
        for (size_t i = 0; i < _order_count; ++i) {
            if (_order[i] == added) {
                _selected = static_cast<int>(i);
                break;
            }
        }
        clamp_scroll();
        notice("Напоминание добавлено");
        return;
    }

    // Правка срока: та же запись, только дата и повтор.
    //
    // Индекс проверяем заново: пока поля были открыты, агент мог отметить
    // запись выполненной (она уехала в конец списка и поменялась местами с
    // другой) или удалить её. Запись по старому индексу — уже другая строка, и
    // тихо переписать ей срок хуже, чем сказать «список изменился».
    if (_edit_index >= _store->list().count) {
        _mode = Mode::List;
        ui::soft_keyboard().show_bar();
        fail("Запись исчезла: список изменился — Esc, затем выберите заново");
        sort_rows();
        return;
    }

    // Тот же случай, но без ожидания tick(): между правкой агентом и нажатием
    // Enter проходит меньше секунды, и tick() мог ещё не сработать.
    if (!same_item(_store->list().items[_edit_index], _edit_before)) {
        _mode = Mode::List;
        ui::soft_keyboard().show_bar();
        fail("Запись изменилась — правка отменена, выберите заново");
        sort_rows();
        return;
    }

    if (!reminder::date_valid(_year, _month, _day)) {
        fail("Дата неверна: %02d.%02d.%04d", _day, _month, _year);
        return;
    }

    // Срок в прошлом — тот же отказ, что при создании: правка не должна
    // превращать будущее напоминание в просроченное незаметно для человека.
    {
        reminder::Item probe = _store->list().items[_edit_index];
        probe.year = static_cast<uint16_t>(_year);
        probe.month = static_cast<uint8_t>(_month);
        probe.day = static_cast<uint8_t>(_day);
        probe.hour = static_cast<uint8_t>(_has_time ? _hour : 0);
        probe.minute = static_cast<uint8_t>(_has_time ? _minute : 0);
        probe.has_time = _has_time;
        reminder::Moment current{};
        if (now(&current) && reminder::is_past(probe, current)) {
            fail("Этот срок уже прошёл — поправьте дату");
            return;
        }
    }

    reminder::Item& item = _store->list().items[_edit_index];
    const reminder::Item before = item;
    item.year = static_cast<uint16_t>(_year);
    item.month = static_cast<uint8_t>(_month);
    item.day = static_cast<uint8_t>(_day);
    item.has_time = _has_time;
    item.hour = static_cast<uint8_t>(_has_time ? _hour : 0);
    item.minute = static_cast<uint8_t>(_has_time ? _minute : 0);
    item.repeat_days = static_cast<uint16_t>(_repeat);

    if (!_store->save(err, sizeof(err))) {
        item = before;
        fail("Не сохранилось: %s", err);
        return;
    }

    if (_has_time) {
        Serial.printf("Напоминания: срок изменён на %02d.%02d.%04d %02d:%02d, повтор %d\n", _day, _month, _year, _hour,
            _minute, _repeat);
    } else {
        Serial.printf("Напоминания: срок изменён на %02d.%02d.%04d, повтор %d\n", _day, _month, _year, _repeat);
    }
    _mode = Mode::List;
    ui::soft_keyboard().show_bar();
    sort_rows();
    notice("Срок изменён");
    _redraw_all = true;
}

void RemindersScreen::complete_selected()
{
    size_t index = 0;
    if (!selected_index(&index)) return;

    reminder::Moment current{};
    if (!now(&current)) {
        fail("Часы не выставлены: нужна сеть для NTP");
        return;
    }

    const reminder::Item before = _store->list().items[index];
    char err[128];
    if (!reminder::complete(_store->list(), index, current, err, sizeof(err))) {
        fail("%s", err);
        return;
    }

    if (!_store->save(err, sizeof(err))) {
        _store->list().items[index] = before;
        fail("Не сохранилось: %s", err);
        return;
    }

    const reminder::Item& after = _store->list().items[index];
    if (after.archived) {
        notice("Отмечено выполненным");
    } else {
        char due[48];
        reminder::due_text(after, due, sizeof(due));
        char msg[96];
        snprintf(msg, sizeof(msg), "Сделано · следующий срок %s", due);
        notice(msg);
    }

    sort_rows();
    if (_selected >= static_cast<int>(_order_count)) {
        _selected = _order_count > 0 ? static_cast<int>(_order_count) - 1 : 0;
    }
    clamp_scroll();
    _redraw_all = true;
}

void RemindersScreen::remove_selected()
{
    size_t index = 0;
    if (!selected_index(&index)) return;

    char text[reminder::kMaxText];
    snprintf(text, sizeof(text), "%s", _store->list().items[index].text);

    if (!reminder::remove(_store->list(), index)) return;

    char err[128];
    if (!_store->save(err, sizeof(err))) {
        // Вернуть запись в список уже неоткуда — она стёрта. Но сказать надо:
        // файл остался прежним, и после перезагрузки напоминание вернётся.
        fail("Удалено из списка, но не сохранено: %s", err);
    } else {
        char note[192];
        snprintf(note, sizeof(note), "Удалено: %s", text);
        notice(note);
    }

    sort_rows();
    if (_selected >= static_cast<int>(_order_count)) {
        _selected = _order_count > 0 ? static_cast<int>(_order_count) - 1 : 0;
    }
    clamp_scroll();
    _redraw_all = true;
}

void RemindersScreen::shift_selected(long delta)
{
    size_t index = 0;
    if (!selected_index(&index)) return;
    if (_store->list().items[index].archived) return;

    char err[128];
    if (!reminder::shift_days(_store->list(), index, delta)) {
        fail("Дальше сдвинуть нельзя");
        return;
    }

    if (!_store->save(err, sizeof(err))) {
        reminder::shift_days(_store->list(), index, -delta);
        fail("Не сохранилось: %s", err);
        return;
    }

    char due[48];
    reminder::due_text(_store->list().items[index], due, sizeof(due));
    char msg[96];
    snprintf(msg, sizeof(msg), "Срок сдвинут: %s", due);
    notice(msg);

    sort_rows();
    clamp_scroll();
}

// --- Клавиши ----------------------------------------------------------------

bool RemindersScreen::onKey(const hw::KeyEvent& ev)
{
    if (_store == nullptr) return true;

    // --- Ввод текста нового напоминания ---
    if (_mode == Mode::CreateText) {
        if (ev.type == hw::KeyEvent::Type::Special) {
            switch (ev.special) {
            case keymap::Special::Escape: cancel_edit(); return false;
            case keymap::Special::Enter:
                // Текст набран — переходим к дате. Пустой текст дальше не пустит:
                // сохранить напоминание без слов нечего.
                if (_text_len == 0) {
                    fail("Наберите текст напоминания");
                    return false;
                }
                _mode = Mode::CreateDue;
                _field = Field::Day;
                _error[0] = '\0';
                _redraw_all = true;
                return false;
            case keymap::Special::Backspace: {
                _text_len = textedit::prev_char(_text, _text_len);
                _text[_text_len] = '\0';
                _redraw_all = true;
                return false;
            }
            case keymap::Special::Space:
                if (_text_len + 2 < sizeof(_text)) {
                    _text[_text_len++] = ' ';
                    _text[_text_len] = '\0';
                }
                _redraw_all = true;
                return false;
            default: return false;
            }
        }
        if (is_char(ev)) {
            const size_t add = strlen(ev.utf8);
            if (_text_len + add < sizeof(_text)) {
                memcpy(_text + _text_len, ev.utf8, add);
                _text_len += add;
                _text[_text_len] = '\0';
            }
            _redraw_all = true;
            return false;
        }
        return false;
    }

    // --- Правка даты ---
    if (_mode == Mode::CreateDue || _mode == Mode::DueEdit) {
        if (ev.type == hw::KeyEvent::Type::Special) {
            switch (ev.special) {
            case keymap::Special::Escape: cancel_edit(); return false;
            case keymap::Special::Enter: apply(); return false;
            case keymap::Special::Up: step_field(1); return false;
            case keymap::Special::Down: step_field(-1); return false;
            case keymap::Special::Left: next_field(-1); return false;
            case keymap::Special::Right: next_field(1); return false;
            default: return false;
            }
        }
        // «+» и «-» — шаг поля без стрелок: у панели без A164 это два нажатия
        // вместо четырёх.
        if (is_char(ev) && (ev.utf8[0] == '+' || ev.utf8[0] == '=')) {
            step_field(1);
            return false;
        }
        if (is_char(ev) && ev.utf8[0] == '-') {
            step_field(-1);
            return false;
        }
        return false;
    }

    // --- Список ---
    if (ev.type == hw::KeyEvent::Type::Special) {
        switch (ev.special) {
        case keymap::Special::Escape: return true;
        case keymap::Special::Up:
            // Перерисовку не заказываем: draw() сам видит, что выбор переехал,
            // и перерисовывает две строки. Полный кадр на каждое нажатие
            // заливал бы весь список, а автоповтор стрелки — 80 мс.
            if (_selected > 0) {
                --_selected;
                clamp_scroll();
            }
            return false;
        case keymap::Special::Down:
            if (_selected + 1 < static_cast<int>(_order_count)) {
                ++_selected;
                clamp_scroll();
            }
            return false;
        case keymap::Special::Delete:
            // Del сдвигает срок на день вперёд, Ctrl+Del удаляет. Одно нажатие
            // не должно стирать напоминание, которое ставили на год вперёд.
            if (ev.ctrl) {
                remove_selected();
            } else {
                shift_selected(1);
            }
            return false;
        case keymap::Special::Enter: complete_selected(); return false;
        default: break;
        }
    }

    if (is_ctrl(ev, 'n', "т")) {
        begin_create();
        return false;
    }
    if (is_ctrl(ev, 'e', "у")) {
        begin_due_edit();
        return false;
    }
    if (is_ctrl(ev, 'r', "к")) {
        // «Перечитано» говорим только когда перечиталось всё: иначе на вынутой
        // карте сообщение об отказе, а при битом файле — счёт пропущенных
        // записей заменились бы бодрым подтверждением.
        const bool clean = reload() && (_store == nullptr || _store->skipped() == 0);
        if (clean) notice("Список перечитан с карты");
        return false;
    }

    return false;
}

bool RemindersScreen::onTouch(int x, int y)
{
    if (_mode != Mode::List) return false;
    if (y < kListY || y >= footer_y()) return false;
    if (x >= scrollbar_x()) return false;

    const int row = (y - kListY) / kRowH;
    const int index = _first + row;
    if (index < 0 || index >= static_cast<int>(_order_count)) return false;

    if (_selected == index) {
        // Второй тап по той же строке — «сделано», как Enter. Первый только
        // выбирает: случайное касание не должно отмечать годовой срок
        // выполненным.
        complete_selected();
    } else {
        // Как и стрелки: перерисовать две строки, а не весь список.
        _selected = index;
        clamp_scroll();
    }
    return true;
}

// --- Отрисовка ---------------------------------------------------------------

void RemindersScreen::force_redraw()
{
    // Список под панелью укорачивается: нарисованные строки к прежней высоте
    // больше не относятся.
    _list_valid = false;
    _redraw_all = true;
}

void RemindersScreen::draw()
{
    if (_need_clear) {
        // Экран мог показывать чат с полем ввода и статусом. Чистим целиком
        // один раз при входе: перечислить все щели между областями можно, но
        // одна забытая полоска останется висеть чужим текстом.
        M5.Display.fillScreen(ui::theme::kBg);
        _need_clear = false;
        _redraw_all = true;
    }

    if (_redraw_all) {
        _redraw_all = false;

        // Сменили режим — прежний экран надо стереть целиком. Иначе сообщение
        // из нижней полосы списка осталось бы висеть под формой, а строки
        // списка — под полями даты: оба режима рисуют в одних и тех же местах,
        // но не одни и те же области.
        const bool mode_changed = (_drawn_mode != _mode);
        _drawn_mode = _mode;
        if (mode_changed) ui::soft_clear(kListY);
        _list_valid = false;

        if (_mode == Mode::List) {
            draw_header();
            draw_list();
            draw_footer();
            draw_hints();
        } else {
            // Форма занимает весь экран: списка под ней нет, чтобы поля не
            // путались со строками.
            draw_header();
            draw_form();
            draw_hints();
        }
        return;
    }

    if (_mode != Mode::List) return;

    // Списка на экране нет, хотя он нужен (сменили панель) — рисуем целиком.
    // Без этой ветки draw() ничего бы не делал, а dirty() оставался истинным:
    // кадр крутился бы вхолостую и на экране не появлялось ничего.
    if (!_list_valid) {
        draw_header();
        draw_list();
        draw_footer();
        return;
    }

    // Окно сдвинулось — прокрутка сдвигом готового изображения: перерисовка
    // пятнадцати строк стоит десятки миллисекунд, а автоповтор стрелки — 80 мс,
    // и список не успевал дорисоваться.
    if (_list_valid && _drawn_first != _first) {
        if (shift_list()) return;

        // Сдвиг не сложился (список стал короче, окно уехало дальше строки) —
        // рисуем заново, вместе с заголовком: число напоминаний могло смениться.
        draw_header();
        draw_list();
        draw_footer();
        return;
    }

    // Окно стоит, а выбор переехал — две строки.
    if (_drawn_selected != _selected) draw_selection();
}

void RemindersScreen::draw_header()
{
    M5.Display.fillRect(0, 0, M5.Display.width(), kListY - 4, ui::theme::kBg);

    const size_t total = _store != nullptr ? _store->list().count : 0;
    const size_t due = due_count();

    char title[128];
    if (_mode == Mode::CreateText) {
        snprintf(title, sizeof(title), "Новое напоминание · текст");
    } else if (_mode == Mode::CreateDue) {
        snprintf(title, sizeof(title), "Новое напоминание · срок");
    } else if (_mode == Mode::DueEdit) {
        snprintf(title, sizeof(title), "Срок напоминания");
    } else if (total == 0) {
        snprintf(title, sizeof(title), "Напоминания");
    } else if (due > 0) {
        snprintf(title, sizeof(title), "Напоминания · %u, пора: %u", static_cast<unsigned>(total),
            static_cast<unsigned>(due));
    } else {
        snprintf(title, sizeof(title), "Напоминания · %u", static_cast<unsigned>(total));
    }

    const bool highlight = (_mode == Mode::List && due > 0);
    const int right_edge = ui::tray_left_edge(M5.Display.width());
    reminder::Moment clock_probe{};
    const bool no_clock = !now(&clock_probe);

    // Правая подпись «часы не выставлены» прижата к трею; заголовок получает
    // место строго до неё, а не до края экрана, и обрезается внутри ui::header
    // уже своим шрифтом.
    const char* clock_hint = "часы не выставлены";
    int clock_reserve = 0;
    if (no_clock) {
        M5.Display.setFont(ui::font());
        clock_reserve = M5.Display.textWidth(clock_hint) + 16;
    }
    ui::header(title, kMargin, kTitleY - 1, right_edge - clock_reserve, highlight ? kColorDue : theme::kText);

    // Часы не выставлены — напоминания не сработают, и молчать об этом нельзя.
    if (no_clock) {
        ui::text_right(clock_hint, right_edge, kTitleY + 2, kColorBad);
    }

    ui::draw_tray(M5.Display.width());
}

void RemindersScreen::draw_list()
{
    int rows = 0;
    for (int i = 0; i < visible_rows(); ++i) {
        if (_first + i >= static_cast<int>(_order_count)) break;
        draw_row(i, true);
        ++rows;
    }

    // Список стал короче — хвост области чистим, иначе останутся строки
    // прежнего списка.
    if (rows < visible_rows()) {
        const int from = kListY + rows * kRowH;
        M5.Display.fillRect(0, from, scrollbar_x(), kListY + visible_rows() * kRowH - from, ui::theme::kBg);
    }

    // Пустой список: не пустая область, а объяснение, что делать.
    if (_order_count == 0) {
        ui::text("Напоминаний нет · Ctrl+N — добавить", kMargin, kListY + 8, kColorFaint);
    }

    draw_scrollbar();
    _drawn_selected = _selected;
    remember_list();
}

void RemindersScreen::remember_list()
{
    _drawn_first = _first;
    _drawn_count = _order_count;
    _list_valid = true;
}

void RemindersScreen::draw_selection()
{
    // Перерисовываем обе строки — прежнюю подсвеченную и новую. Обе по их
    // НОМЕРАМ, а не по запомненным экранным строкам: окно могло сдвинуться, и
    // прежний номер теперь лежит на другой высоте.
    //
    // Ширина заливки в draw_row() кончается до полосы прокрутки, поэтому сама
    // полоса от этого не страдает и перерисовывать её здесь не нужно.
    if (_drawn_selected >= 0) draw_row(_drawn_selected - _first, true);
    draw_row(_selected - _first, true);
    _drawn_selected = _selected;
}

bool RemindersScreen::shift_list()
{
    if (!_list_valid) return false;
    if (_drawn_count != _order_count) return false;
    if (_drawn_first == _first) return false;

    // Сдвиг имеет смысл только когда список длиннее окна: иначе строки прижаты
    // к верху, и сдвиг разъехался бы с содержимым.
    if (_order_count <= static_cast<size_t>(visible_rows())) return false;

    // Окно сдвигается ровно на одну строку: так работает клавиатурный выбор, и
    // изображение при этом уезжает на kRowH.
    const int dy = _first - _drawn_first;
    if (dy != 1 && dy != -1) return false;

    const int shift = dy * kRowH;
    const int list_h = visible_rows() * kRowH;

    // Копируем только содержимое, не задевая столбец полосы: иначе на время
    // кадра полоса уехала бы вместе с текстом. Ползунок всё равно надо
    // перерисовать — его положение зависит от _first.
    const int shift_w = scrollbar_x();

    if (dy > 0) {
        // Окно ушло дальше по списку: изображение уезжает ВВЕРХ, снизу
        // открывается новая строка.
        const int d = shift;
        M5.Display.copyRect(0, kListY, shift_w, list_h - d, 0, kListY + d);
        draw_row(visible_rows() - 1, true);
    } else {
        // Окно ушло назад: изображение уезжает ВНИЗ, сверху открывается новая.
        const int d = -shift;
        M5.Display.copyRect(0, kListY + d, shift_w, list_h - d, 0, kListY);
        draw_row(0, true);
    }

    // Подсветка уехала вместе с изображением: она нарисована на строке, которая
    // теперь принадлежит другому напоминанию. Обе строки перерисовываем уже по
    // новым местам.
    draw_selection();

    draw_scrollbar();
    remember_list();
    return true;
}

void RemindersScreen::draw_row(int row, bool fill_bg)
{
    if (row < 0 || row >= visible_rows()) return;

    const int idx = _first + row;
    if (idx < 0 || idx >= static_cast<int>(_order_count)) return;

    const size_t item_index = _order[idx];
    if (_store == nullptr || item_index >= _store->list().count) return;
    const reminder::Item& item = _store->list().items[item_index];

    const bool sel = (idx == _selected);
    const int y = kListY + row * kRowH;

    if (fill_bg) M5.Display.fillRect(0, y, scrollbar_x(), kRowH, theme::kBg);
    if (sel) ui::selection(kMargin - 6, y + 1, M5.Display.width() - 2 * kMargin, kRowH - 3);
    const uint16_t bg = sel ? theme::kAccentSoft : theme::kBg;

    // Столбец состояния, потом дата, потом текст. Ширины фиксированные, чтобы
    // строки не «плясали». У даты с временем и повтором («15.03.2027 14:30 ·
    // каждые 365 дн.») строка шире 250 px и склеивалась с текстом
    // напоминания; поэтому колонка даты — `kDueW` с запасом под самый длинный
    // срок и отступ до текста, а слишком длинная дата обрезается по ней же
    // (с многоточием), а не налезает на соседа.
    char state[72];
    row_state_text(item_index, state, sizeof(state));

    long days_left = 0;
    reminder::State st = reminder::State::Ok;
    reminder::Moment current{};
    const bool have_today = now(&current);
    if (have_today) st = reminder::state_on(item, current, &days_left, nullptr);

    uint16_t state_color = kColorDim;
    if (item.archived) {
        state_color = kColorDone;
    } else if (have_today && st == reminder::State::Overdue) {
        state_color = kColorBad;
    } else if (have_today && st == reminder::State::Due) {
        state_color = kColorDue;
    } else if (have_today && days_left <= 7) {
        // На этой неделе — заметнее, чем «через 40 дней»: неделя это то, что
        // человек ещё может спланировать.
        state_color = theme::kText;
    }

    constexpr int kStateX = kMargin + 18;
    constexpr int kStateW = 224;
    // Самый длинный срок: «15.03.2027 14:30 · каждые 3650 дн.» — 272 px.
    // Плюс 16 px запаса на обрезку и отступ до текста напоминания.
    constexpr int kDueW = 304;
    ui::text(ui::fit_width(state, kStateW - 8, _scratch, sizeof(_scratch)), kStateX, y, state_color, bg);

    const int due_x = kStateX + kStateW;
    char due[48];
    reminder::due_text(item, due, sizeof(due));
    ui::text(ui::fit_width(due, kDueW - 16, _scratch, sizeof(_scratch)), due_x, y,
        item.archived ? kColorDone : kColorFaint, bg);

    const int text_x = due_x + kDueW;
    const int text_room = M5.Display.width() - kMargin - text_x;
    const uint16_t text_color =
        item.archived ? kColorDone : (have_today && st == reminder::State::Overdue ? theme::kText : kColorDim);
    ui::text(ui::fit_width(item.text, text_room, _scratch, sizeof(_scratch)), text_x, y, text_color, bg);
}

void RemindersScreen::draw_scrollbar()
{
    const int track_top = kListY;
    const int track_h = visible_rows() * kRowH;
    const int x = scrollbar_x();

    // Столбец полосы чистим всегда: после прокрутки ползунок с прежнего места
    // остался бы висеть, если полоса стала не нужна.
    M5.Display.fillRect(x, track_top, kScrollW, track_h, theme::kBg);
    if (_order_count <= static_cast<size_t>(visible_rows())) return;

    int thumb_h = static_cast<int>(static_cast<long>(track_h) * visible_rows() / static_cast<long>(_order_count));
    if (thumb_h < 20) thumb_h = 20;

    const int travel = track_h - thumb_h;
    const int max_first = static_cast<int>(_order_count) - visible_rows();
    const int thumb_y = track_top + (max_first > 0 ? travel * _first / max_first : 0);

    ui::scrollbar(x, track_top, kScrollW, track_h, thumb_y, thumb_h);
}

void RemindersScreen::draw_form()
{
    // Форму рисуем заново при каждом изменении, в том числе при переходе
    // стрелкой между полями. Прежняя скруглённая подсветка выходит за карточку
    // на 4 px, и карточка нового поля её не закроет — остались бы «уголки».
    // В наборе текста (CreateText) поля выбора нет, поэтому там чистим только
    // строку ввода ниже, а не весь экран: иначе мерцало бы на каждой букве.
    if (_mode != Mode::CreateText) ui::soft_clear(kListY);

    int y = kListY + 8;

    if (_mode == Mode::CreateText) {
        ui::text("Что напомнить", kMargin, y, kColorFaint);
        y += 26;

        // Поле текста: подчёркивание показывает границы, «|» — конец строки
        // (каретка отдельным прямоугольником тут не нужна: правка только в
        // конце, как в поле вопроса чата).
        M5.Display.fillRect(kMargin, y + 22, M5.Display.width() - 2 * kMargin, 2, kColorFrame);

        // Строку поля заливаем перед текстом: при Backspace новый текст короче
        // прежнего, и его хвост остался бы висеть справа от каретки. Текст
        // рисуется поверх старого, но закрашивает только свои глифы.
        M5.Display.fillRect(kMargin, y - 4, M5.Display.width() - 2 * kMargin, 26, ui::theme::kBg);

        char shown[kMaxText + 2];
        snprintf(shown, sizeof(shown), "%s|", _text);
        ui::text(ui::fit_width(shown, M5.Display.width() - 2 * kMargin - 8, _scratch, sizeof(_scratch)), kMargin + 4, y,
            theme::kText);

        y += 44;
        ui::text("Например: почистить фильтр очистителя воздуха", kMargin, y, kColorFaint);

        if (_error[0] != '\0') {
            ui::text(ui::fit_width(_error, M5.Display.width() - 2 * kMargin, _scratch, sizeof(_scratch)), kMargin,
                error_y(), kColorBad);
        }
        return;
    }

    // Срок и повтор: одинаково для создания и правки.
    ui::text("Срок", kMargin, y, kColorFaint);
    y += 26;

    const int field_w = 96;
    const int field_h = 34;
    int x = kMargin;

    const int vals[3] = {_day, _month, _year};
    const Field fields[3] = {Field::Day, Field::Month, Field::Year};
    const char* labels[3] = {"день", "месяц", "год"};

    for (int i = 0; i < 3; ++i) {
        const bool active = (_field == fields[i]);
        if (active) ui::selection(x - 4, y - 4, field_w + 8, field_h + 8);
        ui::card(x, y, field_w, field_h, theme::kSurface, active ? theme::kWarn : kColorFrame, 8);

        char val[16];
        if (fields[i] == Field::Year) {
            snprintf(val, sizeof(val), "%04d", vals[i]);
        } else {
            snprintf(val, sizeof(val), "%02d", vals[i]);
        }
        ui::text(val, x + 10, y + 8, active ? theme::kWarn : theme::kText, theme::kSurface);
        ui::text(labels[i], x + field_w + 12, y + 8, active ? kColorDim : kColorFaint);
        x += field_w + 110;
    }

    // Время суток: переключатель «весь день / время» и два поля. Отдельной
    // строкой, а не подписью к дате: это такой же срок, как день, и промах
    // пальцем по «весь день» вместо «14:30» сдвигает срабатывание на часы.
    y += field_h + 18;
    {
        const bool active = (_field == Field::TimeOn);
        if (active) ui::selection(kMargin - 4, y - 4, 228, field_h + 8);
        ui::card(kMargin, y, 220, field_h, theme::kSurface, active ? theme::kWarn : kColorFrame, 8);
        ui::text(_has_time ? "время" : "весь день", kMargin + 10, y + 8, active ? theme::kWarn : theme::kText,
            theme::kSurface);
        ui::text("↑↓ — переключить", kMargin + 232, y + 8, active ? kColorDim : kColorFaint);

        if (_has_time) {
            int tx = kMargin + 430;
            const int time_w = 64;
            const Field tfields[2] = {Field::Hour, Field::Minute};
            const int tvals[2] = {_hour, _minute};
            const char* tlabels[2] = {"час", "мин"};
            for (int i = 0; i < 2; ++i) {
                const bool tactive = (_field == tfields[i]);
                if (tactive) ui::selection(tx - 4, y - 4, time_w + 8, field_h + 8);
                ui::card(tx, y, time_w, field_h, theme::kSurface, tactive ? theme::kWarn : kColorFrame, 8);
                char val[8];
                snprintf(val, sizeof(val), "%02d", tvals[i]);
                ui::text(val, tx + 10, y + 8, tactive ? theme::kWarn : theme::kText, theme::kSurface);
                ui::text(tlabels[i], tx + time_w + 10, y + 8, tactive ? kColorDim : kColorFaint);
                tx += time_w + 76;
            }
        }
    }

    y += field_h + 30;
    {
        const bool active = (_field == Field::Repeat);
        if (active) ui::selection(kMargin - 4, y - 4, 148, field_h + 8);
        ui::card(kMargin, y, 140, field_h, theme::kSurface, active ? theme::kWarn : kColorFrame, 8);

        char val[32];
        if (_repeat == 0) {
            snprintf(val, sizeof(val), "нет");
        } else {
            snprintf(val, sizeof(val), "%d дн.", _repeat);
        }
        ui::text(val, kMargin + 10, y + 8, active ? theme::kWarn : theme::kText, theme::kSurface);

        char label[64];
        if (_repeat == 0) {
            snprintf(label, sizeof(label), "повтор (разовое)");
        } else {
            snprintf(label, sizeof(label), "повтор · каждые %d дн.", _repeat);
        }
        ui::text(label, kMargin + 152, y + 8, active ? kColorDim : kColorFaint);
    }

    // Итог: как это будет выглядеть в списке. Видно сразу, и «30 февраля» не
    // дойдёт до сохранения незамеченным.
    y += field_h + 30;
    {
        char due[48];
        reminder::Item probe{};
        snprintf(probe.text, sizeof(probe.text), "%s", _text);
        probe.year = static_cast<uint16_t>(_year);
        probe.month = static_cast<uint8_t>(_month);
        probe.day = static_cast<uint8_t>(_day);
        probe.hour = static_cast<uint8_t>(_has_time ? _hour : 0);
        probe.minute = static_cast<uint8_t>(_has_time ? _minute : 0);
        probe.has_time = _has_time;
        probe.repeat_days = static_cast<uint16_t>(_repeat);
        reminder::due_text(probe, due, sizeof(due));

        char line[192];
        reminder::Moment current{};
        if (now(&current) && reminder::date_valid(_year, _month, _day) &&
            (!_has_time || reminder::time_valid(_hour, _minute))) {
            long days_left = 0;
            long minutes_left = 0;
            char state[72];
            const reminder::State st = reminder::state_on(probe, current, &days_left, &minutes_left);
            reminder::state_text(probe, st, days_left, minutes_left, state, sizeof(state));
            snprintf(line, sizeof(line), "Получится: %s · %s", due, state);
        } else {
            snprintf(line, sizeof(line), "Получится: %s", due);
        }
        ui::text(line, kMargin, y, kColorDim);
    }

    if (_error[0] != '\0') {
        ui::text(ui::fit_width(_error, M5.Display.width() - 2 * kMargin, _scratch, sizeof(_scratch)), kMargin,
            error_y(), _notice_ok ? kColorDim : kColorBad);
    }
}

void RemindersScreen::draw_footer()
{
    ui::soft_clear(footer_y());

    if (_mode != Mode::List) return;

    if (_error[0] != '\0') {
        ui::text(ui::fit_width(_error, M5.Display.width() - 2 * kMargin, _scratch, sizeof(_scratch)), kMargin,
            error_y(), _notice_ok ? kColorDim : kColorBad);
    }
}

void RemindersScreen::draw_hints()
{
    ui::soft_clear_hints();

    if (_mode == Mode::CreateText) {
        const ui::SoftAction a[] = {ui::soft_action_special("Дальше", keymap::Special::Enter),
            ui::soft_action_special("Отмена", keymap::Special::Escape)};
        if (!ui::soft_hints(a, 2)) return;
        ui::text("Наберите текст · Enter — к сроку · Esc — отмена", kMargin, ui::kHintY, kColorFaint);
        return;
    }

    if (_mode == Mode::CreateDue || _mode == Mode::DueEdit) {
        const ui::SoftAction a[] = {ui::soft_action_special("Сохранить", keymap::Special::Enter),
            ui::soft_action_special("Отмена", keymap::Special::Escape)};
        if (!ui::soft_hints(a, 2)) return;
        ui::text("← → — поле · ↑ ↓ — значение или «весь день/время» · Enter — сохранить · Esc — отмена", kMargin,
            ui::kHintY, kColorFaint);
        return;
    }

    const ui::SoftAction a[] = {ui::soft_action_special("Сделано", keymap::Special::Enter),
        ui::soft_action_ctrl("Новое", 'n'), ui::soft_action_ctrl("Срок", 'e'),
        ui::soft_action_ctrl_special("Удалить", keymap::Special::Delete),
        ui::soft_action_special("Позже", keymap::Special::Delete),
        ui::soft_action_special("В чат", keymap::Special::Escape)};
    if (!ui::soft_hints(a, 6, false)) return;
    ui::text(
        "↑↓ — выбор · Enter — сделано · Ctrl+N — новое · Ctrl+E — срок · Del — +1 день · Ctrl+Del — удалить · Esc — в "
        "чат",
        kMargin, ui::kHintY, kColorFaint);
}

}  // namespace ui
