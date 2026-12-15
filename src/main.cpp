/*
 * M5Stack TAB5 AI Assistant — точка входа прошивки.
 *
 * Основной экран — чат: лента сообщений, поле ввода, стриминг ответа модели
 * через OpenAI-совместимый API (v0.2.0). Треды лежат на SD в JSONL, ключ API —
 * в NVS.
 *
 * Маршрутизация: Ctrl+M — меню со всеми разделами и справкой, Ctrl+W — Wi-Fi,
 * Ctrl+A — настройки API, Ctrl+T — треды, Ctrl+O — документы, Ctrl+D —
 * диагностика; Esc с любого экрана возвращает в чат (а из меню — туда, откуда
 * его открыли). Диагностика — наследство этапа v0.1.0 (матрица клавиатуры 5x14,
 * покрытие клавиш, калибровочные мишени тача); она больше не стартовый экран,
 * но осталась инструментом проверки железа.
 */

#include <M5Unified.h>
#include <SD_MMC.h>
#include <esp_heap_caps.h>
#include <esp_ota_ops.h>
#include <stdarg.h>
#include <string.h>
#include <time.h>

#include "app_config.h"
#include "hw/api_client.h"
#include "hw/audio_in.h"
#include "hw/audio_out.h"
#include "hw/c6_updater.h"
#include "hw/chat_store.h"
#include "hw/clock.h"
#include "hw/doc_store.h"
#include "hw/file_receiver.h"
#include "hw/keyboard.h"
#include "hw/ota.h"
#include "hw/ota_verify.h"
#include "hw/release_client.h"
#include "hw/reminder_store.h"
#include "hw/settings_store.h"
#include "hw/speech_client.h"
#include "hw/wifi.h"
#include "ui/about_screen.h"
#include "ui/api_settings_screen.h"
#include "ui/chat_screen.h"
#include "ui/device_settings_screen.h"
#include "ui/draw.h"
#include "ui/help_screen.h"
#include "ui/notes_screen.h"
#include "ui/ota_screen.h"
#include "ui/reminders_screen.h"
#include "ui/softkeyboard.h"
#include "ui/splash.h"
#include "ui/theme.h"
#include "ui/threads_screen.h"
#include "ui/tray.h"
#include "ui/wifi_screen.h"
#include "util/about_info.h"
#include "util/backlight.h"
#include "util/device_settings.h"
#include "util/format.h"
#include "util/ota_guard.h"
#include "util/power_guard.h"
#include "util/releases.h"
#include "util/serial_cmd.h"
#include "util/stt_hallucination.h"
#include "util/tray_state.h"
#include "version.h"

hw::Keyboard g_keyboard;
hw::SettingsStore g_settings;
hw::WifiManager g_wifi;
hw::ApiClient g_api;
hw::ChatStore g_chat_store;
hw::DocStore g_doc_store;
/// Напоминания на карте (/reminders.json). Живут отдельно от настроек: это
/// данные человека, а не параметры устройства.
hw::ReminderStore g_reminder_store;
hw::AudioIn g_mic;
hw::AudioOut g_speaker;
hw::SpeechClient g_speech;
ui::WifiScreen g_wifi_screen;
ui::ChatScreen g_chat_screen;
ui::ApiSettingsScreen g_api_screen;
ui::DeviceSettingsScreen g_device_screen;
ui::ThreadsScreen g_threads_screen;
ui::NotesScreen g_notes_screen;
ui::HelpScreen g_help_screen;
ui::AboutScreen g_about_screen;
ui::OtaScreen g_ota_screen;
ui::RemindersScreen g_reminders_screen;
hw::OtaVerify g_ota_verify;
hw::OtaUpdater g_ota_updater;
/// Прошивка сопроцессора C6: без неё расхождение версий роняет запись OTA
/// ассертом в драйвере SDIO (Р-083).
hw::C6Updater g_c6_updater;

// Синтетическая клавиша из Serial (`key …`). Очередь из одного события:
/// `poll_serial_command` кладёт событие, а цикл клавиатуры в следующем кадре
/// забирает его и прогоняет по той же маршрутизации, что и настоящее нажатие.
/// Так проверка клавиш идёт настоящей веткой `onKey`, а не её копией, но не
/// трогает I2C и матрицу — плата остаётся без человека у клавиатуры.
hw::KeyEvent g_synth_key;
bool g_synth_key_pending = false;

/// Событие от экранной клавиатуры, ждущее разбора.
///
/// Отдельный слот, а не прямой вызов: разбор клавиши (глобальные команды,
/// ветки экранов) живёт в одном месте цикла, и второй его экземпляр разошёлся бы
/// с первым при первой правке. Тап по клавише кладёт событие сюда, а цикл
/// разбирает его на следующем кадре — это 10 мс, глазом не видно.
///
/// Синтетическая клавиша из Serial (`key ctrl+e`) идёт своим слотом: обе
/// очереди — по одному событию, и смешивать их незачем.
hw::KeyEvent g_soft_key;
bool g_soft_key_pending = false;

/// Режим экранной клавиатуры в прошлом кадре.
///
/// Смена режима (полоса ↔ клавиши) меняет высоту рабочей области, и экран
/// обязан перерисоваться: иначе лента чата осталась бы посчитанной под прежнюю
/// высоту, а полоса от панели — висеть поверх новой.
ui::SoftMode g_soft_mode_drawn = ui::SoftMode::Hidden;

/// Подтверждение, что событие от экранной панели разобрано экраном.
///
/// `soft press` по Serial отдаёт событие в очередь, а разбирается она на
/// следующем кадре. Без этой пометки отчёт команды печатал бы состояние «до»
/// нажатия — то есть проверка «нажал „Ст“ — в поле появилось» лгала бы сама
/// себе.
bool g_soft_key_report = false;

/// Приём файла на карту по Serial (`put`). Нужен приёмке OTA: карта внутри
/// устройства, и положить на неё образ иначе нечем.
hw::FileReceiver g_receiver;

/// Какой экран сейчас на дисплее.
///
/// Диагностический экран bring-up остаётся инструментом проверки железа,
/// остальные — настоящими экранами. Чат — основной; Ctrl+W и Ctrl+A уводят в
/// настройки, Esc возвращает в чат.
enum class Screen : uint8_t {
    Diagnostic,
    Chat,
    Threads,
    Notes,
    Wifi,
    ApiSettings,
    DeviceSettings,
    Help,
    About,
    Ota,
    Reminders,
};
Screen g_screen = Screen::Chat;

/// Откуда открыли меню помощи: Esc и Ctrl+M возвращают туда, а не в чат.
/// Из архива возврат в чат читался бы как потеря места, где ты был.
Screen g_help_return = Screen::Chat;

/// Откуда открыли «О программе». Нужна отдельно от g_help_return: экран
/// открывается и из меню, и по Ctrl+I. Из меню Esc должен вернуть в меню (как
/// у остальных его пунктов), а по Ctrl+I — туда, где человек работал.
Screen g_about_return = Screen::Chat;

/// Откуда открыли «Обновление» (Ctrl+U). Esc возвращает туда, где человек
/// работал, а не всегда в чат: из архива возврат в чат читался бы как потеря
/// места.
Screen g_ota_return = Screen::Chat;

/// Файл или адрес, выбранный для обновления.
///
/// Живёт в main, а не в экране: экран не знает ни про SD, ни про сеть, и
/// выбирает источник не он. Сейчас выбирается `ota check`/`ota start` по
/// Serial; на экране — последний выбранный, а если ничего не выбирали, то имя
/// по умолчанию `/firmware.bin` (самое частое: файл кладут в корень карты).
char g_ota_path[200] = "/firmware.bin";

/// Чем кончилась последняя проверка: нужен ли вердикт для разрешения записи.
bool g_ota_verdict_ok = false;

/// Список релизов с GitHub.
///
/// Живёт в main: `ui::OtaScreen::View` держит на него указатель, а не копию
/// (~21 КБ). Переживает смену фаз и нажатия, пока список не перечитают.
github::List g_releases;

/// Список загружен хотя бы раз — чтобы не перезапрашивать при каждом входе
/// на экран. Обновление — по Ctrl+H, осознанно: лимит GitHub без ключа —
/// 60 запросов в час, и «сам обновлюсь» съело бы его за час висевшего экрана.
bool g_releases_loaded = false;

/// Список надо прочитать в ближайшем кадре.
///
/// Отдельный флаг, а не вызов из `switch_screen`: чтение идёт по сети и
/// занимает секунды, а `switch_screen` не должен останавливать кадр на середине
/// перехода — экран успел бы показать пустые строки, клавиатура не отвечала бы,
/// и это выглядело бы как зависание.
bool g_releases_wanted = false;

/// Скачиваемый релиз: адрес и хеш из ответа API.
///
/// Адрес копируется, потому что `github::List` может быть перезаписан
/// следующим запросом, пока идёт запись.
char g_release_url[github::kMaxUrlLen] = {};
char g_release_sha256[github::kHashLen + 1] = {};
char g_release_tag[github::kMaxTagLen] = {};

/// Момент, когда образ можно подтверждать. 0 — не ждём.
unsigned long g_ota_confirm_at_ms = 0;

/// Образ уже подтверждён в этой загрузке (чтобы не подтверждать дважды).
bool g_ota_confirm_done = false;

namespace {

/// Шрифт интерфейса: efontJA (Efont Biwidth), 16 px.
///
/// Почему не lgfxJapanGothic_16, который стоит по умолчанию в примерах M5GFX:
/// в нём два дефекта, критичных для редактора текста.
///   1. Обратный слэш (U+005C) нарисован как иена `¥` - шрифт следует JIS X 0201,
///      где 0x5C это знак иены, а не обратный слэш.
///   2. Подчёркивание (U+005F) - пустой глиф (w=0, h=0), то есть не рисуется
///      вообще. Проверено разбором таблицы глифов, не на глаз.
/// У efontJA_16 оба знака корректны, есть кириллица, «», №, стрелки, тире и
/// многоточие. Покрытие нужного набора - 171 символ из 172 (пустой только
/// пробел, так и должно быть).
///
/// Заголовок диагностики рисуется крупным шрифтом из ui::draw.h (efontJA_24):
/// кегль даёт иерархию без жирного начертания, которое стоило бы сотни
/// килобайт флеша.
const lgfx::IFont* kUiFont = &lgfx::fonts::efontJA_16;

// --- Геометрия экрана 1280x720 ----------------------------------------------
constexpr int kMargin = 10;
constexpr int kCellW = 90;
constexpr int kCellH = 42;
constexpr int kGridX = kMargin;
constexpr int kGridY = 60;
constexpr int kGridBottom = kGridY + keymap::kRows * kCellH;  // 270

constexpr int kStatusY = 6;
constexpr int kTitleY = 28;
constexpr int kLastY = kGridBottom + 8;  // 278
constexpr int kCoverY = kLastY + 26;     // 304
constexpr int kMissedY = kCoverY + 24;   // 328
/// Сколько строк отводим списку ненажатых позиций. При 70 ненажатых нужно
/// четыре строки, но они налезают на мишени тача: показываем три и «...».
constexpr int kMissedLines = 3;
constexpr int kTargetsY = 396;
constexpr int kTouchTextY = 654;
constexpr int kHintY = 708;

/// Сколько символов влезает в строку. Измерено по факту: при 16 px ширина
/// глифа ~13 px, то есть около 96 символов на 1280 px.
constexpr int kCharsPerLine = 96;

// --- Состояние проверки -----------------------------------------------------
/// Позиции, которые хотя бы раз нажали. Индекс - row * 14 + col.
bool g_seen[keymap::kRows * keymap::kCols] = {};

/// Покрытие на момент последней отрисовки - чтобы не перерисовывать зря.
int g_drawn_seen = -1;

/// Раскладка на момент последней отрисовки заголовка.
///
/// Счётчик покрытия при Ctrl+Space не меняется, поэтому заголовок с названием
/// раскладки оставался старым — «ENG» в строке и русская буква в поле ввода.
/// Отслеживаем раскладку отдельно.
keymap::Layout g_drawn_layout = keymap::Layout::Latin;

/// Последнее нажатие клавиши.
char g_last_text[128] = {};

/// Последнее касание экрана.
char g_touch_text[128] = "тач: коснитесь мишени";
bool g_has_touch = false;

/// Строка состояния, собирается в setup().
char g_status[192] = "диагностика…";

/// Сведения о запуске для экрана «О программе». Заполняются в setup(): SD и
/// клавиатура проверяются там один раз, а экран открывают позже, когда местные
/// переменные давно не существуют. Хранить их в глобалах дешевле, чем
/// перепроверять SD на каждый вход в экран (карта читается сотни миллисекунд).
char g_sd_size[16] = "-";
bool g_sd_ok = false;
bool g_kbd_ok = false;
uint16_t g_kbd_version = 0;

/// Текущая раскладка для экрана.
const char* layoutName()
{
    return g_keyboard.layout() == keymap::Layout::Russian ? "РУС" : "ENG";
}

/// Рисует строку с явно заданным выравниванием.
///
/// Выравнивание НЕ наследуется между вызовами намеренно: drawCell() внутри
/// сетки переключает datum на middle_center, и если после этого не задать его
/// заново, строка уезжает и обрезается слева.
void drawText(const char* text, int x, int y, uint16_t color, const lgfx::IFont* font = nullptr)
{
    M5.Display.setFont(font ? font : kUiFont);
    M5.Display.setTextDatum(textdatum_t::top_left);
    M5.Display.setTextColor(color, ui::theme::kBg);
    M5.Display.drawString(text, x, y);
}

/// Печатает строку в Serial. На экран выводится отдельно - длинные сообщения
/// не должны лезть в сетку клавиш.
void logLine(const char* fmt, ...)
{
    char buf[192];
    va_list args;
    va_start(args, fmt);
    vsnprintf(buf, sizeof(buf), fmt, args);
    va_end(args);
    Serial.println(buf);
}

/// Словесное описание состояния питания.
///
/// Аппаратного признака «есть ли аккумулятор» у Tab5 нет:
/// M5.Power.getBatteryPresence() возвращает unsupported. Напряжение тоже не
/// признак - без батареи INA226 показывает напряжение холостого хода зарядного
/// узла (наблюдали и 4.34 В, и 8.37 В при пустом отсеке). Достоверно судить
/// можно только по току: он течёт лишь когда батарея есть.
const char* chargeStateName(m5::charge_state_t state)
{
    switch (state) {
    case m5::charge_state_t::charging: return "заряд идёт";
    case m5::charge_state_t::discharging: return "разряд";
    case m5::charge_state_t::full: return "полный";
    case m5::charge_state_t::idle: return "покой (АКБ нет либо заряжен)";
    case m5::charge_state_t::not_charging: return "не заряжается";
    case m5::charge_state_t::disabled: return "заряд отключён";
    case m5::charge_state_t::io_error: return "ошибка I2C";
    case m5::charge_state_t::not_initialized: return "не инициализировано";
    default: return "не определяется";
    }
}

/// Строка состояния питания.
///
/// Проценты показываем **только на разряде**: на Tab5 `getBatteryLevel()`
/// считает их по напряжению на ячейку, а зарядник держит 8.4 В — верхнюю
/// границу формулы. Поэтому при кабеле там всегда 100 % при любом реальном
/// заряде, и выводить это число значит врать в самой диагностике, которая
/// нужна как раз для того, чтобы понять настоящее состояние.
void formatPowerStatus(char* out, size_t out_len)
{
    const int mv = M5.Power.getBatteryVoltage();
    const int ma = M5.Power.getBatteryCurrent();
    const auto state = M5.Power.getChargeState();

    if (state == m5::charge_state_t::discharging) {
        snprintf(out, out_len, "%d%% %.2fВ %+dмА", M5.Power.getBatteryLevel(), mv / 1000.0f, ma);
    } else if (state == m5::charge_state_t::charging) {
        // «заряд» вместо числа — по той же причине, что и в трее: во время
        // заряда показание вольтметра упирается в потолок формулы, и процент
        // оттуда был бы нарисован, а не измерен.
        snprintf(out, out_len, "заряд %.2fВ %+dмА", mv / 1000.0f, ma);
    } else {
        snprintf(out, out_len, "%.2fВ %+dмА", mv / 1000.0f, ma);
    }
}

/// Калибровочные мишени. Координаты в системе экрана (после поворота).
struct Target {
    int x;
    int y;
    char name;
};
constexpr Target kTargets[] = {
    {60, 460, 'A'},
    {1220, 460, 'B'},
    {640, 545, 'C'},
    {60, 620, 'D'},
    {1220, 620, 'E'},
};

/// Подпись клавиши для ячейки матрицы: «q/й», «Esc», «↑».
void cellLabel(uint8_t row, uint8_t col, char* out, size_t out_len)
{
    out[0] = '\0';

    switch (keymap::special(row, col)) {
    case keymap::Special::Escape: strlcpy(out, "Esc", out_len); return;
    case keymap::Special::Tab: strlcpy(out, "Tab", out_len); return;
    case keymap::Special::Backspace: strlcpy(out, "BS", out_len); return;
    case keymap::Special::Enter: strlcpy(out, "Ent", out_len); return;
    case keymap::Special::Space: strlcpy(out, "Spc", out_len); return;
    case keymap::Special::Delete: strlcpy(out, "Del", out_len); return;
    case keymap::Special::Up: strlcpy(out, "\u2191", out_len); return;
    case keymap::Special::Down: strlcpy(out, "\u2193", out_len); return;
    case keymap::Special::Left: strlcpy(out, "\u2190", out_len); return;
    case keymap::Special::Right: strlcpy(out, "\u2192", out_len); return;
    case keymap::Special::Sym: strlcpy(out, "Sym", out_len); return;
    case keymap::Special::Aa: strlcpy(out, "Aa", out_len); return;
    case keymap::Special::Ctrl: strlcpy(out, "Ctl", out_len); return;
    case keymap::Special::Alt: strlcpy(out, "Alt", out_len); return;
    case keymap::Special::None: break;
    }

    // Печатная клавиша: латиница и кириллица в одной ячейке.
    char latin[8] = {};
    char russian[8] = {};
    keymap::utf8_encode(keymap::codepoint(row, col, keymap::Layout::Latin, false, false), latin, sizeof(latin));
    keymap::utf8_encode(keymap::codepoint(row, col, keymap::Layout::Russian, false, false), russian, sizeof(russian));

    if (latin[0] && russian[0] && strcmp(latin, russian) != 0) {
        snprintf(out, out_len, "%s/%s", latin, russian);
    } else if (latin[0]) {
        strlcpy(out, latin, out_len);
    } else {
        strlcpy(out, russian, out_len);
    }
}

/// Цвет ячейки: янтарный — зажата сейчас, индиго — уже нажимали, тёмная
/// рамка — ещё нет.
uint16_t cellColor(uint8_t row, uint8_t col, bool pressed_now)
{
    if (pressed_now) return ui::theme::kWarn;
    if (g_seen[row * keymap::kCols + col]) return ui::theme::kAccentSoft;
    return ui::theme::kBorder;
}

void drawCell(uint8_t row, uint8_t col, bool pressed_now)
{
    const int x = kGridX + col * kCellW + 2;
    const int y = kGridY + row * kCellH + 2;
    const int w = kCellW - 4;
    const int h = kCellH - 4;

    const uint16_t fill = cellColor(row, col, pressed_now);
    const uint16_t edge =
        pressed_now ? ui::theme::kWarn : (g_seen[row * keymap::kCols + col] ? ui::theme::kAccent : ui::theme::kBorder);
    // Ячейки — скруглённые клавиши; текст без фона под глифами, чтобы
    // поверхность оставалась ровной.
    M5.Display.fillRoundRect(x, y, w, h, 5, fill);
    M5.Display.drawRoundRect(x, y, w, h, 5, edge);

    char label[16];
    cellLabel(row, col, label, sizeof(label));

    M5.Display.setFont(kUiFont);
    M5.Display.setTextDatum(textdatum_t::middle_center);
    M5.Display.setTextColor(pressed_now ? ui::theme::kBg : ui::theme::kText);
    M5.Display.drawString(label, x + w / 2, y + h / 2);
    M5.Display.setTextDatum(textdatum_t::top_left);
}

int seenCount()
{
    int n = 0;
    for (int i = 0; i < keymap::kRows * keymap::kCols; ++i) {
        if (g_seen[i]) ++n;
    }
    return n;
}

/// Перерисовка подсветки сетки: зажатые сейчас и уже проверенные.
void drawGrid()
{
    for (uint8_t row = 0; row < keymap::kRows; ++row) {
        for (uint8_t col = 0; col < keymap::kCols; ++col) {
            drawCell(row, col, g_keyboard.isPressed(row, col));
        }
    }
    g_drawn_seen = seenCount();
}

/// Перерисовывает только те ячейки, чьё состояние изменилось.
///
/// Полная перерисовка 70 ячеек на каждое нажатие/отпускание давала заметное
/// мерцание. Здесь сравниваем текущее состояние с предыдущим и трогаем лишь
/// изменившиеся прямоугольники.
void updateGrid()
{
    static bool prev_pressed[keymap::kRows * keymap::kCols] = {};

    for (uint8_t row = 0; row < keymap::kRows; ++row) {
        for (uint8_t col = 0; col < keymap::kCols; ++col) {
            const uint8_t idx = row * keymap::kCols + col;
            const bool down = g_keyboard.isPressed(row, col);
            if (down == prev_pressed[idx]) continue;

            prev_pressed[idx] = down;
            drawCell(row, col, down);
        }
    }
    g_drawn_seen = seenCount();
}

/// Строка «Последняя: r2 c1 → "й"».
void drawLast()
{
    M5.Display.fillRect(0, kLastY, M5.Display.width(), 24, ui::theme::kBg);
    drawText(g_last_text[0] ? g_last_text : "Последняя: -", kMargin, kLastY, ui::theme::kText);
}

/// Счётчик покрытия.
void drawCoverage()
{
    M5.Display.fillRect(0, kCoverY, M5.Display.width(), 22, ui::theme::kBg);

    const int total = keymap::kRows * keymap::kCols;
    const int done = seenCount();

    char head[96];
    snprintf(head, sizeof(head), "Проверено %d из %d, раскладка %s", done, total, layoutName());
    drawText(head, kMargin, kCoverY, done == total ? ui::theme::kSuccess : ui::theme::kText);

    g_drawn_layout = g_keyboard.layout();
}

/// Список ненажатых позиций, по несколько строк.
void drawMissed()
{
    M5.Display.fillRect(0, kMissedY, M5.Display.width(), kTargetsY - kMissedY - 4, ui::theme::kBg);

    const int total = keymap::kRows * keymap::kCols;
    if (seenCount() == total) {
        drawText("Все клавиши нажимались.", kMargin, kMissedY, ui::theme::kSuccess);
        return;
    }

    drawText("Не нажимались:", kMargin, kMissedY, ui::theme::kTextDim);

    char line[kCharsPerLine + 1] = {};
    size_t used = 0;
    int line_no = 0;
    bool clipped = false;

    for (int i = 0; i < total; ++i) {
        if (g_seen[i]) continue;

        char item[12];
        const int n = snprintf(item, sizeof(item), "%d,%d ", i / keymap::kCols, i % keymap::kCols);
        if (used + static_cast<size_t>(n) >= sizeof(line)) {
            line[used] = '\0';
            drawText(line, kMargin, kMissedY + 22 + line_no * 22, ui::theme::kTextDim);
            ++line_no;
            used = 0;
            line[0] = '\0';
            // Строки кончились: дальше только многоточие, чтобы не налезать
            // на раздел тача. Полный список всё равно есть в сетке выше.
            if (line_no >= kMissedLines) {
                clipped = true;
                break;
            }
        }
        memcpy(line + used, item, static_cast<size_t>(n));
        used += static_cast<size_t>(n);
    }
    if (used > 0) {
        line[used] = '\0';
        drawText(line, kMargin, kMissedY + 22 + line_no * 22, ui::theme::kTextDim);
    } else if (clipped) {
        drawText("…", kMargin, kMissedY + 22 + line_no * 22, ui::theme::kTextDim);
    }
}

/// Калибровочные мишени: крестик и буква.
void drawTargets()
{
    drawText("Тач: коснитесь мишени - покажу координату и отклонение", kMargin, kTargetsY, ui::theme::kTextFaint);

    for (const Target& t : kTargets) {
        M5.Display.drawFastHLine(t.x - 14, t.y, 29, ui::theme::kCyan);
        M5.Display.drawFastVLine(t.x, t.y - 14, 29, ui::theme::kCyan);
        M5.Display.drawCircle(t.x, t.y, 3, ui::theme::kCyan);

        char name[2] = {t.name, '\0'};
        drawText(name, t.x + 18, t.y - 8, ui::theme::kCyan);
    }
}

/// Результат последнего касания: координата, ближайшая мишень и отклонение.
void drawTouchText()
{
    M5.Display.fillRect(0, kTouchTextY, M5.Display.width(), 26, ui::theme::kBg);
    drawText(g_touch_text, kMargin, kTouchTextY, g_has_touch ? ui::theme::kCyan : ui::theme::kTextFaint);
}

/// Крестик в точке касания. Нужен именно визуально: без него нельзя глазами
/// сверить, где палец и где драйвер сообщил координату.
void drawTouchMarker(int x, int y)
{
    constexpr int kArm = 18;
    M5.Display.drawCircle(x, y, 14, ui::theme::kWarn);
    M5.Display.drawCircle(x, y, 2, ui::theme::kWarn);
    M5.Display.drawFastHLine(x - kArm, y, 2 * kArm + 1, ui::theme::kWarn);
    M5.Display.drawFastVLine(x, y - kArm, 2 * kArm + 1, ui::theme::kWarn);
}

/// Область под крестиком, сохранённая перед его отрисовкой.
constexpr int kMarkerArm = 22;
uint16_t g_marker_backup[(2 * kMarkerArm + 1) * (2 * kMarkerArm + 1)];
int g_marker_x = -1;
int g_marker_y = -1;

/// Рисует крестик, предварительно запомнив то, что под ним.
///
/// Полная перерисовка экрана на каждое касание выглядела как мерцание -
/// fillScreen + 70 ячеек + текст дают заметную вспышку. Здесь трогаются только
/// пиксели под крестиком.
void saveAndDrawTouchMarker(int x, int y)
{
    constexpr int kSize = 2 * kMarkerArm + 1;
    int bx = x - kMarkerArm;
    int by = y - kMarkerArm;

    // У края экрана область обрезается - запоминаем фактические границы.
    if (bx < 0) bx = 0;
    if (by < 0) by = 0;
    if (bx + kSize > M5.Display.width()) bx = M5.Display.width() - kSize;
    if (by + kSize > M5.Display.height()) by = M5.Display.height() - kSize;

    M5.Display.readRect(bx, by, kSize, kSize, g_marker_backup);
    g_marker_x = bx;
    g_marker_y = by;

    drawTouchMarker(x, y);
}

/// Возвращает сохранённую область на место - крестик исчезает без перерисовки.
void restoreUnderTouchMarker()
{
    if (g_marker_x < 0) return;

    constexpr int kSize = 2 * kMarkerArm + 1;
    M5.Display.pushImage(g_marker_x, g_marker_y, kSize, kSize, g_marker_backup);
    g_marker_x = -1;
    g_marker_y = -1;
}

/// Собирает текст о касании: ищем ближайшую мишень и считаем отклонение.
void updateTouchText(int x, int y)
{
    const Target* best = &kTargets[0];
    long best_d2 = -1;
    for (const Target& t : kTargets) {
        const long dx = x - t.x;
        const long dy = y - t.y;
        const long d2 = dx * dx + dy * dy;
        if (best_d2 < 0 || d2 < best_d2) {
            best_d2 = d2;
            best = &t;
        }
    }

    const int dx = x - best->x;
    const int dy = y - best->y;
    snprintf(g_touch_text, sizeof(g_touch_text), "тач: %d,%d · мишень %c (%d,%d) · откл. %+d,%+d", x, y, best->name,
        best->x, best->y, dx, dy);
    logLine("Тач: %d,%d мишень %c отклонение %+d,%+d", x, y, best->name, dx, dy);
}

/// Полная отрисовка экрана.
void drawAll()
{
    M5.Display.fillScreen(ui::theme::kBg);

    drawText(g_status, kMargin, kStatusY, ui::theme::kCyan);

    // Заголовок и тестовая строка кириллицы: строчные, заглавные, Ё,
    // типографские кавычки, знак номера. Сдвинута на 600, а не на 620: трей с
    // часами начинается с 952 px, и прежнее место кончалось на 948 — зазор
    // был в четыре пикселя.
    // Заголовок диагностики крупным шрифтом с акцентной полоской — тот же
    // стилем, что на остальных экранах; тестовая строка кириллицы остаётся
    // мелкой и сдвинута правее.
    M5.Display.fillRoundRect(kMargin, kTitleY + 3, 4, 22, 2, ui::theme::kAccent);
    drawText("TAB5 AI Assistant " APP_VERSION, kMargin + 14, kTitleY, ui::theme::kText, ui::font_big());
    drawText("Съешь же ещё этих мягких булок — «Ёж» №5…", 600, kTitleY + 4, ui::theme::kTextDim);

    drawGrid();
    drawLast();
    drawCoverage();
    drawMissed();
    drawTargets();
    drawTouchText();

    // Без A164 уйти с диагностики нечем: её подсказка обещает Ctrl+D и Ctrl+M,
    // а пальцем их не нажать. Поэтому здесь та же полоса, что и на остальных
    // экранах, с двумя действиями — в чат и в меню. С клавиатурой A164 панель
    // скрыта (`soft_ui_enabled`), и подсказка печатается как раньше.
    //
    // Кнопки раскладки нет намеренно: печатать здесь нечего, а буквы на этом
    // экране не разворачиваются, так что и язык переключать незачем.
    const ui::SoftAction a[] = {ui::soft_action_ctrl("Чат", 'd'), ui::soft_action_ctrl("Меню", 'm')};
    if (ui::soft_hints(a, 2, false)) {
        drawText("Ctrl+Space — раскладка · Ctrl+L — сброс покрытия · Ctrl+D — чат · Ctrl+M — меню", kMargin,
            kHintY - 16, ui::theme::kTextFaint);
    }

    // Трей и здесь: экран диагностики — тоже экран устройства, а заряд и сеть
    // нужны на нём не меньше. Тестовая строка кириллицы кончается на 948 px,
    // трей начинается с 952 — они не пересекаются, но запас в 4 px тонкий:
    // если строка подрастёт, её надо будет укоротить или сдвинуть влево.
    ui::draw_tray(M5.Display.width());
}

}  // namespace

namespace {

/// Собрать снимок для экрана «О программе».
///
/// Объявлено здесь, а определено ниже рядом с остальными сборщиками снимков:
/// switch_screen() входит в экран и сразу передаёт ему снимок, чтобы первую
/// секунду не показывать пустые строки.
ui::AboutScreen::Info build_about_info();

/// Собрать снимок для экрана обновления. Объявлено по той же причине: вход в
/// экран сразу передаёт ему состояние, а не оставляет пустые строки.
ui::OtaScreen::View build_ota_view();

/// Собрать строку состояния списка релизов. Объявлено до switch_screen: вход
/// на экран обновления сразу передаёт снимок, а не оставляет пустую строку.
void set_release_note(ui::OtaScreen::View& v);

/// Прочитать список релизов с GitHub и показать его. Объявлено до
/// `switch_screen` и `loop`: флаг «прочитать» ставится при входе на экран, а
/// читается в кадре.
void load_releases();

/// Применить параметры устройства к железу. Объявлено до switch_screen:
/// выход с экрана «Параметры» без сохранения зовёт её же, чтобы вернуть
/// яркость и раскладку к тому, что лежит в файле.
void apply_device_settings();

/// Перерисовать текущий экран целиком.
///
/// Нужно, когда меняется высота рабочей области (развернули или свернули
/// клавиши): экран об этом не знает, и его частичная перерисовка стёрла бы
/// только свои области, а полоса от панели осталась бы висеть.
void force_redraw_screen()
{
    switch (g_screen) {
    case Screen::Chat: g_chat_screen.force_redraw(); break;
    case Screen::Wifi: g_wifi_screen.force_redraw(); break;
    case Screen::ApiSettings: g_api_screen.force_redraw(); break;
    case Screen::DeviceSettings: g_device_screen.force_redraw(); break;
    case Screen::Threads: g_threads_screen.force_redraw(); break;
    case Screen::Notes: g_notes_screen.force_redraw(); break;
    case Screen::About: g_about_screen.force_redraw(); break;
    case Screen::Help: g_help_screen.force_redraw(); break;
    case Screen::Ota: g_ota_screen.invalidate(); break;
    case Screen::Reminders: g_reminders_screen.force_redraw(); break;
    // У диагностики нет ни полей ввода, ни кнопок — только полоса внизу, и та
    // живёт отдельно (см. switch_screen). Перерисовывать ей нечего: букв нет.
    case Screen::Diagnostic: drawAll(); break;
    }
}

/// Что сейчас с панелью — одной строкой в Serial (команда `soft`).
///
/// Печатает и набранное в поле вопроса: без A164 «нажал клавишу — буква в
/// поле» иначе проверяется только глазами у экрана.
void report_soft_state()
{
    ui::SoftKeyboard& k = ui::soft_keyboard();
    Serial.printf("Serial: панель %s, язык %s, слой %s, кнопок %u",
        k.mode() == ui::SoftMode::Full ? "буквы" : (k.mode() == ui::SoftMode::Bar ? "полоса" : "нет"),
        k.layout() == keymap::Layout::Russian ? "ЙЦУКЕН" : "латиница",
        k.layer() == softkey::Layer::Symbols ? "знаки" : "буквы", static_cast<unsigned>(k.action_count()));
    if (k.visible()) Serial.printf(", верх %d", k.top(M5.Display.height()));
    if (g_screen == Screen::Chat) {
        Serial.printf(
            ", ввод «%s» (%u байт)", g_chat_screen.input_text(), static_cast<unsigned>(g_chat_screen.input_length()));
    }
    Serial.println();
}

/// Конец кадра: панель экранной клавиатуры и пауза.
///
/// Панель рисуется ПОСЛЕ экрана, а не до: экран при полной перерисовке заливает
/// свою область и стирает её. Порядок «сначала экран, потом панель» — то же
/// правило, что и у трея.
void draw_soft_panel()
{
    ui::SoftKeyboard& k = ui::soft_keyboard();
    const ui::SoftMode mode = k.mode();

    if (mode != g_soft_mode_drawn) {
        const ui::SoftMode prev = g_soft_mode_drawn;
        g_soft_mode_drawn = mode;
        k.invalidate();

        // Полоса и «панели нет» высоту рабочей области не меняют: экран
        // перерисовывать незачем, достаточно нарисовать или стереть полосу.
        const bool height_changed = (prev == ui::SoftMode::Full) != (mode == ui::SoftMode::Full);
        if (!height_changed) return;

        // Высота изменилась — экран посчитан под прежнюю. Сначала стираем
        // область клавиш сами: экран заливает только свои области, а хвост
        // панели под новой границей остался бы висеть.
        if (prev == ui::SoftMode::Full) {
            M5.Display.fillRect(0, M5.Display.height() - ui::SoftKeyboard::kHeight, M5.Display.width(),
                ui::SoftKeyboard::kHeight, ui::theme::kBg);
        }
        force_redraw_screen();
        // Экран перерисуется в следующем кадре — значит и панель надо нарисовать
        // после него, а не поверх старого кадра сейчас.
        return;
    }

    if (k.take_dirty()) k.draw(M5.Display.height());
}

/// Переключить экран. Сначала выгружаем текущий, потом входим в новый: у
/// каждого экрана есть onExit, и пропустить его значит оставить недописанное
/// или нестёртый пароль.
void switch_screen(Screen next)
{
    if (g_screen == next) return;

    switch (g_screen) {
    case Screen::Chat: g_chat_screen.onExit(); break;
    case Screen::Threads: g_threads_screen.onExit(); break;
    case Screen::Notes: g_notes_screen.onExit(); break;
    case Screen::Wifi: g_wifi_screen.onExit(); break;
    case Screen::ApiSettings: g_api_screen.onExit(); break;
    // Выход из параметров без сохранения возвращает прежнюю яркость: она
    // применялась сразу, иначе правка была бы невидимой.
    case Screen::DeviceSettings: {
        // Правки не сохранены — предупреждаем ДО onExit(): после него черновик
        // уже равен файлу, и признать потерю будет не по чему. Экран при этом
        // закрывается: спрашивать подтверждение стрелками неудобно, а Esc
        // здесь и так значит «выйти». Молча терять правку хуже, чем сказать.
        const bool lost = g_device_screen.unsaved();
        g_device_screen.onExit();
        if (lost) {
            g_chat_screen.notice("Параметры не сохранены — Ctrl+G, затем Ctrl+S");
        }
        // Яркость и раскладка применялись сразу, чтобы правка была видна:
        // иначе «убавить яркость» было бы невидимым действием, а экран
        // продолжал бы слепить. onExit() вернул черновик к сохранённым
        // значениям, и apply_device_settings() берёт именно его — то есть файл.
        apply_device_settings();
        break;
    }
    case Screen::Reminders: g_reminders_screen.onExit(); break;
    case Screen::Help: break;
    case Screen::Diagnostic: break;
    case Screen::About: break;
    case Screen::Ota: break;
    }

    g_screen = next;

    // Панель ввода возвращается к полосе: буквы нужны только тем экранам,
    // которые сами попросят их при входе в режим правки. Иначе развёрнутые в
    // архиве клавиши остались бы висеть поверх меню.
    //
    // Кнопки прежнего экрана снимаются: они отдают ЕГО события, и оставленная
    // «Сохранить» из параметров сохранила бы чужие настройки с нового экрана.
    ui::soft_keyboard().set_actions(nullptr, 0);
    ui::soft_keyboard().set_status(nullptr);
    // Полоса нужна и диагностике: без A164 её подсказка «Ctrl+D — чат,
    // Ctrl+M — меню» пальцем не выполняется, и с экрана было бы не уйти.
    // С A164 `show_bar()` ничего не делает — панель не включается.
    ui::soft_keyboard().show_bar();

    switch (g_screen) {
    case Screen::Chat: g_chat_screen.onEnter(); break;
    case Screen::Threads: g_threads_screen.onEnter(); break;
    case Screen::Notes: g_notes_screen.onEnter(); break;
    case Screen::Wifi: g_wifi_screen.onEnter(); break;
    case Screen::ApiSettings: g_api_screen.onEnter(); break;
    case Screen::DeviceSettings: g_device_screen.onEnter(); break;
    case Screen::Reminders:
        // Список перечитывается при каждом входе: напоминание могло появиться
        // от агента, пока экран был закрыт.
        g_reminders_screen.onEnter();
        break;
    // Помощь возвращает туда, откуда её открыли: Esc из меню, открытого в
    // архиве, должен вернуть в архив, а не в чат. Это делает main, а не экран:
    // экран не знает, кто его позвал.
    case Screen::Help: g_help_screen.onEnter(); break;
    case Screen::Diagnostic: drawAll(); break;
    case Screen::About:
        // Снимок собираем сразу: иначе первую секунду экран показывал бы
        // пустые строки, а «—» на месте версии читается как поломка.
        g_about_screen.set_info(build_about_info());
        g_about_screen.onEnter();
        break;
    case Screen::Ota: {
        // Экран открывается на вкладке «С GitHub»: выбор версии — то, ради
        // чего на него заходят, а «с карты» остаётся для особых случаев.
        // Список читается при первом входе, дальше — по Ctrl+H.
        ui::OtaScreen::View v = build_ota_view();
        v.tab = ui::OtaScreen::Tab::Github;
        v.releases = &g_releases;
        if (g_releases_loaded) {
            v.phase = ui::OtaScreen::Phase::List;
            set_release_note(v);
        } else {
            v.phase = ui::OtaScreen::Phase::Idle;
            snprintf(v.list_note, sizeof(v.list_note), "%s", "читаю список с GitHub…");
            // Сеть — не здесь: см. `g_releases_wanted`. Флаг ставится при входе
            // на экран, читается в `loop()`.
            g_releases_wanted = true;
        }
        g_ota_screen.set_view(v);
        g_ota_screen.onEnter();
        break;
    }
    }
}

/// Открыть тред, выбранный в списке, и вернуться в чат.
///
/// Требование экрана списка выполняется здесь, а не в самом экране: смена
/// экрана — работа main, и только он знает, что открытие треда означает ещё и
/// переход в чат. Если открыть не удалось (идёт ответ, файл не прочитался),
/// остаёмся в списке и показываем причину там же.
/// Открытый тред удалили в списке — чат должен это увидеть.
///
/// Без этого лента, поле ввода и измерения относились бы к разговору, которого
/// больше нет на карте, а файл создался бы заново при следующем вопросе.
void sync_after_thread_delete()
{
    if (!g_threads_screen.take_open_removed()) return;
    g_chat_screen.new_thread();
}

bool open_thread_from_list()
{
    const char* slug = g_threads_screen.take_selected_slug();
    if (slug == nullptr || slug[0] == '\0') return false;

    // Копия: clear_request() обнулит буфер, а slug нужен и после перехода.
    char wanted[48];
    snprintf(wanted, sizeof(wanted), "%s", slug);
    g_threads_screen.clear_request();

    if (!g_chat_screen.open_thread(wanted)) {
        g_threads_screen.notice(g_chat_screen.last_error());
        return true;  // запрос был, но открыть не удалось — причина уже на экране
    }

    switch_screen(Screen::Chat);
    g_chat_screen.draw();
    return true;
}

/// Последнее прочитанное состояние питания.
///
/// Читается раз в секунду в update_power(): состояние заряда приходит по I2C с
/// INA226, а кадров при delay(10) около сотни в секунду. Заряд и разряд не
/// меняются за десять миллисекунд, а шина нужна клавиатуре.
///
/// Хранится не внутри функции, потому что нужен в двух местах: светодиоды
/// клавиатуры и трей. Два независимых опроса давали бы расхождение — правый
/// светодиод зелёный, а трей показывает «садится».
///
/// Напряжения здесь нет намеренно: в трее оно не показывается (при пустом
/// отсеке INA226 видит холостой ход зарядного узла, а тот скачет — см.
/// include/util/tray_state.h), а диагностика читает его сама при старте.
struct PowerSnapshot {
    m5::charge_state_t state{m5::charge_state_t::not_initialized};
    int level{-1};
    /// Аккумулятора нет. См. tray::next_presence: единственное доказательство
    /// наличия — ток, единственное доказательство отсутствия — напряжение ниже
    /// физически возможного для 2S-сборки.
    bool absent{false};
};

PowerSnapshot g_power;
unsigned long g_power_at_ms = 0;

/// Подмена процента заряда по Serial (`batt <процент>`), -1 — подмены нет.
///
/// Зачем. Пороги разряда 20/10/5 % годами числились техдолгом: чтобы увидеть
/// предупреждение на живой плате, аккумулятор надо разряжать часами. Хуже:
/// пороги в настройках ограничены сверху 60 % (`devsettings::kMaxBattery`),
/// поэтому на заряженной плате предупреждение не вызвать никак — включая
/// правило отказа от записи прошивки, которое проверяется тем же способом.
///
/// Подмена подставляется в то же поле `g_power.level`, что читают все
/// потребители, поэтому проверяется вся цепочка: баннер, трей, светодиоды,
/// аварийное выключение и запрет записи. Действует по времени, а не до отмены:
/// забытая подмена сделала бы плату «заряженной» навсегда, и аварийное
/// выключение не сработало бы. Настоящее значение не теряется — `batt auto`
/// возвращает его сразу.
int g_battery_override = -1;
unsigned long g_battery_override_at_ms = 0;

/// Подменить процент заряда или вернуть настоящее измерение.
///
/// @param percent 0..100 или отрицательное — вернуть настоящее
void set_battery_override(int percent)
{
    if (percent < 0) {
        g_battery_override = -1;
        g_battery_override_at_ms = 0;
        Serial.println("Serial: подмена заряда снята, процент снова с INA226");
        return;
    }

    g_battery_override = percent;
    g_battery_override_at_ms = millis();
    Serial.printf(
        "Serial: заряд подменён на %d %% на %lu с (проверка порогов)\n", percent, serialcmd::kBatteryOverrideMs / 1000);
}

/// Обновить состояние питания, если прошла секунда.
void update_power()
{
    const unsigned long now = millis();
    if (g_power_at_ms != 0 && now - g_power_at_ms < 1000) return;
    g_power_at_ms = now;

    g_power.state = M5.Power.getChargeState();

    // Наличие аккумулятора выводится отдельно от состояния заряда: M5Unified на
    // Tab5 видит только направление тока, а «тока нет» — это и «заряжен», и
    // «аккумулятора нет» (Р-016). Отсутствие доказывается напряжением, которое
    // в пустом отсеке «дышит» между 4.34 и 8.37 В (холостой ход IP2326).
    static tray::Presence presence;
    presence = tray::next_presence(presence, M5.Power.getBatteryCurrent() != 0, M5.Power.getBatteryVoltage());
    g_power.absent = presence.absent;

    // Проценты достоверны только на разряде: при заряде напряжение подпёрто
    // до верхней границы формулы `getBatteryLevel()`, а на пустом отсеке она
    // и вовсе гуляет между 0 и 100 % вместе с «дыханием» зарядного узла.
    // Правило одно на трей, светодиоды и строку диагностики, поэтому
    // считается здесь, а не в каждом потребителе.
    g_power.level =
        (g_power.state == m5::charge_state_t::discharging && !g_power.absent) ? M5.Power.getBatteryLevel() : -1;

    // Подмена по Serial — ПОСЛЕ настоящего измерения и поверх него. Она
    // действует и на заряде, и без аккумулятора: иначе проверка порогов на
    // заряженной плате (а она почти всегда заряжена) осталась бы невозможной.
    // Наличие аккумулятора подмена не трогает — это отдельное измерение, и
    // врать про него значило бы менять правила Р-034.
    if (g_battery_override >= 0) {
        const long age = static_cast<long>(now - g_battery_override_at_ms);
        if (age >= static_cast<long>(serialcmd::kBatteryOverrideMs)) {
            Serial.printf("Serial: подмена заряда (%d %%) истекла, снова с INA226\n", g_battery_override);
            g_battery_override = -1;
            g_battery_override_at_ms = 0;
        } else {
            g_power.level = g_battery_override;
        }
    }
}

/// Отметить активность человека: любая клавиша или тап.
///
/// Время последней активности ведёт main, а не каждый экран: экранов семь, и
/// забыть обновить его в одном из них значило бы получить экран, который гаснет
/// во время работы.
///
/// Заодно поднимает подсветку, если она погашена: клавиша и тап должны зажигать
/// экран сразу, а не через кадр — иначе первое нажатие «потерялось» бы в темноте.
unsigned long g_activity_at_ms = 0;
bool g_backlight_on = true;

uint8_t backlight_brightness()
{
    return backlight::brightness(g_settings.config().brightness, g_backlight_on);
}

void apply_backlight()
{
    M5.Display.setBrightness(backlight_brightness());
}

/// Применить к железу сохранённые (или только что изменённые) параметры
/// устройства.
///
/// Нужна, потому что экран «Параметры» правит только файл: яркость живёт в
/// подсветке, раскладка — в клавиатуре, таймзона — в часах. Вызывается после
/// Ctrl+S на экране и после смены значения, которое должно быть видно сразу
/// (яркость, раскладка, пояс).
void apply_device_settings()
{
    // Берём ЧЕРНОВИК экрана, если экран открыт: яркость и раскладка
    // применяются сразу, чтобы правка была видна, а в файл уйдут только по
    // Ctrl+S. После выхода с экрана берём файл — onExit уже сбросил черновик.
    const settings::Config& c = g_screen == Screen::DeviceSettings ? g_device_screen.draft() : g_settings.config();

    // Яркость — через общее правило (0 в настройках означает «всегда темно»,
    // а не «не гасить»), а не сырым значением: одно правило на весь код.
    M5.Display.setBrightness(backlight::brightness(c.brightness, g_backlight_on));
    g_keyboard.setLayout(c.layout_russian ? keymap::Layout::Russian : keymap::Layout::Latin);
    hw::clock_sync::begin(c);

    // В журнал — счётом, а не глазами: приёмка «стрелка яркости сработала»
    // иначе требует человека у платы (Р-046).
    logLine("Параметры: яркость %u, раскладка %s, таймаут %u мин, пояс %s, пороги %u/%u/%u, озвучка %s %u%%",
        c.brightness, c.layout_russian ? "ЙЦУКЕН" : "латиница", c.screen_timeout_min, c.timezone,
        c.battery_warn_percent, c.battery_critical_percent, c.battery_shutdown_percent, c.tts_enabled ? "вкл" : "выкл",
        static_cast<unsigned>(c.tts_volume_percent));
}

void mark_activity()
{
    g_activity_at_ms = millis();
}

void mark_activity_from_key()
{
    mark_activity();
    if (!g_backlight_on) {
        g_backlight_on = true;
        apply_backlight();
    }
}

/// @return true, если экран был погашен — тогда тап был «разбудить», и отдавать
///         его экрану нельзя
bool mark_activity_from_touch()
{
    const bool was_off = !g_backlight_on;
    mark_activity();
    if (was_off) {
        g_backlight_on = true;
        apply_backlight();
    }
    return was_off;
}

/// Погасить подсветку по таймауту бездействия.
///
/// Вызывается в начале каждого кадра, до маршрутизации по экранам: в loop()
/// много ранних return, и проверка в конце не срабатывала бы на половине
/// экранов.
void update_backlight()
{
    static unsigned long at_ms = 0;

    const unsigned long now = millis();
    if (at_ms != 0 && now - at_ms < 200) return;
    at_ms = now;

    // Подсветку гасим только по бездействию: поднимают её mark_activity_*()
    // в момент события, иначе первое нажатие терялось бы.
    const uint32_t timeout = backlight::timeout_ms(g_settings.config().screen_timeout_min);
    if (timeout == 0 || !g_backlight_on) return;
    if (now - g_activity_at_ms < timeout) return;

    // Идёт ответ модели — это не бездействие: человек смотрит на приходящий
    // текст (правило в util/backlight).
    backlight::Activity a;
    a.busy = g_chat_screen.busy();
    if (backlight::decide(g_backlight_on, true, a) != backlight::Action::Off) return;

    g_backlight_on = false;
    apply_backlight();
    logLine("Подсветка: экран погас после %u мин бездействия", g_settings.config().screen_timeout_min);
}

/// Слежение за разрядом: предупреждения и аварийное выключение.
///
/// Правила уровня — в util/power_guard (тесты на хосте), здесь только действие:
/// что показать и когда выключаться. Опрос питания уже идёт раз в секунду в
/// update_power(), поэтому и проверка идёт с той же частотой, а не по кадрам:
/// за десять миллисекунд заряд не меняется.
///
/// @param force посчитать прямо сейчас, не дожидаясь секунды. Нужно команде
///              `batt` по Serial (Р-064): она меняет процент, и без этого
///              эффект был бы виден только в следующем кадре — а скрипт
///              приёмки уже печатает журнал и решил бы, что команда не сработала.
void update_power_guard(bool force = false)
{
    static power::Level shown = power::Level::Ok;
    static unsigned long at_ms = 0;
    /// Сколько раз подряд надо увидеть «выключаться», чтобы поверить.
    ///
    /// Один замер ничего не доказывает: при снятии аккумулятора ток скачет, и
    /// напряжение «дышит» — одиночный выброс ниже 5 % был бы ложной тревогой,
    /// а выключение посреди работы необратимо. Три секунды подряд — уже факт.
    static int shutdown_streak = 0;
    constexpr int kShutdownStreak = 3;

    const unsigned long now = millis();
    if (!force && at_ms != 0 && now - at_ms < 1000) return;
    at_ms = now;

    power::Thresholds t;
    t.warn = g_settings.config().battery_warn_percent;
    t.critical = g_settings.config().battery_critical_percent;
    t.shutdown = g_settings.config().battery_shutdown_percent;

    // Процент достоверен только на разряде: при заряде и на пустом отсеке он
    // врёт (см. update_power), поэтому предупреждений там нет вовсе.
    const bool known = g_power.level >= 0;
    const power::Level now_level = power::level(known, g_power.level, t);

    if (now_level == power::Level::Shutdown) {
        ++shutdown_streak;
    } else {
        shutdown_streak = 0;
    }

    if (now_level == power::Level::Ok && shown == power::Level::Ok) return;

    const power::Level next = power::next_shown(shown, now_level);
    if (next != shown) {
        shown = next;
        const char* msg = power::message(shown);
        if (msg[0] != '\0') {
            logLine("Питание: %s (%d %%)", msg, g_power.level);
            g_chat_screen.notice(msg);
        } else if (g_screen == Screen::Chat) {
            // Кабель воткнули — снимаем баннер. notice("") очищает строку и
            // сбрасывает ошибку; на других экранах она не видна, и трогать
            // чужую строку незачем.
            g_chat_screen.notice("");
        }
    }

    if (shutdown_streak < kShutdownStreak) return;

    // Аварийное выключение. Порядок важен: сначала сохранить тред, потом
    // погасить экран — иначе на карте остался бы оборванный ответ.
    logLine("Питание: разряд, выключаюсь");
    M5.Display.fillScreen(ui::theme::kBg);
    ui::text_center("Батарея разряжена — выключаюсь", M5.Display.width() / 2, 320, ui::theme::kWarn);
    ui::text_center("Сохраняю разговор…", M5.Display.width() / 2, 352, ui::theme::kTextFaint);

    g_chat_screen.shutdown_save();
    g_notes_screen.flush_pending_save();
    // Голосовые буферы (3.4 МБ PSRAM) освобождаем: выключение должно быть
    // чистым, а `AudioOut` держит ещё и I2S-порт.
    g_speech.release();
    g_mic.release();
    g_speaker.release();

    Serial.println("Питание: выключение через PMS150G");
    Serial.flush();
    M5.Power.powerOff();
    // Если powerOff() не сработал (нет питания по шине управления), дальше
    // работать нельзя: разряд ниже порога — предупреждать больше некого.
    for (;;)
        delay(1000);
}

/// Собрать снимок для экрана «О программе».
///
/// Только чтение: ничего не меняет и ничего не кэширует, кроме строк, которые
/// показывает. Вызывается раз в секунду из update_about(), поэтому в нём нет
/// ни чтения SD, ни обращений к драйверам за пределами дешёвых геттеров.
ui::AboutScreen::Info build_about_info()
{
    ui::AboutScreen::Info info;

    snprintf(info.version, sizeof(info.version), "v%s", APP_VERSION);
    snprintf(info.model, sizeof(info.model), "%s", g_settings.config().api_model);
    snprintf(info.api_url, sizeof(info.api_url), "%s", g_settings.config().api_base_url);
    snprintf(info.timezone, sizeof(info.timezone), "%s", g_settings.config().timezone);

    // Время — местное, то же, что в трее. Пока оно не выставлено, строки нет:
    // «01 янв. 1970» рядом с версией читалось бы как сломанные часы, а не как
    // «сеть ещё не подключилась».
    if (hw::clock_sync::valid()) {
        const time_t now = time(nullptr);
        struct tm t{};
        localtime_r(&now, &t);
        snprintf(info.local_time, sizeof(info.local_time), "%02d.%02d.%04d %02d:%02d", t.tm_mday, t.tm_mon + 1,
            t.tm_year + 1900, t.tm_hour, t.tm_min);
    }

    about::uptime_label(static_cast<uint32_t>(millis()), info.uptime, sizeof(info.uptime));

    snprintf(info.heap, sizeof(info.heap), "%u КБ свободно", static_cast<unsigned>(ESP.getFreeHeap() / 1024));
    snprintf(info.psram, sizeof(info.psram), "%u КБ свободно", static_cast<unsigned>(ESP.getFreePsram() / 1024));

    if (g_sd_ok) {
        snprintf(info.sd_card, sizeof(info.sd_card), "%s, запись есть", g_sd_size);
    } else if (g_sd_size[0] != '\0' && strcmp(g_sd_size, "-") != 0) {
        snprintf(info.sd_card, sizeof(info.sd_card), "%s, только чтение", g_sd_size);
    } else {
        snprintf(info.sd_card, sizeof(info.sd_card), "%s", "нет карты");
    }

    if (g_kbd_ok) {
        snprintf(info.keyboard, sizeof(info.keyboard), "A164, прошивка v%u", static_cast<unsigned>(g_kbd_version));
    } else {
        // Не «не найдена»: без A164 устройство работает, и человек должен
        // узнать отсюда, чем набирать, а не искать причину в поломке.
        snprintf(info.keyboard, sizeof(info.keyboard), "%s", "A164 нет, экранная (низ экрана)");
    }

    // Версию C6 спрашиваем у хоста ESP-Hosted: это чтение его статического
    // снимка версий, а не обмен по SDIO. Пока Wi-Fi не поднят, там нули —
    // строка честно скажет «неизвестно». Расхождение major.minor с хостом
    // показывается рядом: именно оно роняло запись OTA (Р-083).
    hw::C6Updater::Version c6, c6_host;
    g_c6_updater.versions(c6, c6_host);
    about::c6_version_label(
        c6.major, c6.minor, c6.patch, c6_host.major, c6_host.minor, c6_host.patch, info.c6, sizeof(info.c6));

    if (g_wifi.connected()) {
        const char* ip = g_wifi.ip_text();
        snprintf(info.wifi, sizeof(info.wifi), "%s, %s, %d дБм", g_wifi.ssid(),
            (ip != nullptr && ip[0] != '\0') ? ip : "адрес неизвестен", g_wifi.rssi());
    } else if (g_wifi.connecting()) {
        snprintf(info.wifi, sizeof(info.wifi), "%s", "подключение…");
    } else if (!g_wifi.radio_on()) {
        snprintf(info.wifi, sizeof(info.wifi), "%s", "радио выключено");
    } else {
        snprintf(info.wifi, sizeof(info.wifi), "%s", "нет");
    }

    return info;
}

/// Собрать снимок для экрана обновления.
///
/// Фаза и тексты собираются из состояния main: экран не знает, идёт ли запись
/// и что сказал `hw::OtaUpdater`.
ui::OtaScreen::View build_ota_view()
{
    ui::OtaScreen::View v;
    // Вкладку и список сохраняем из текущего состояния: снимок собирается при
    // каждой смене фазы, а не только при входе на экран, и сброс вкладки в
    // «С карты» выкинул бы человека из списка после каждой проверки.
    const ui::OtaScreen::View& cur = g_ota_screen.view();
    v.tab = cur.tab;
    v.releases = cur.releases != nullptr ? cur.releases : &g_releases;
    v.selected = cur.selected;
    v.scroll = cur.scroll;
    if (cur.list_note[0] != '\0') snprintf(v.list_note, sizeof(v.list_note), "%s", cur.list_note);

    snprintf(v.current_version, sizeof(v.current_version), "v%s", APP_VERSION);
    snprintf(v.source, sizeof(v.source), "%s", g_ota_path);
    // Слот записи берём у SDK: он сам знает, какой из двух сейчас свободен.
    const esp_partition_t* next = esp_ota_get_next_update_partition(nullptr);
    if (next != nullptr) {
        snprintf(v.target, sizeof(v.target), "%s @ 0x%06X", next->label, static_cast<unsigned>(next->address));
    } else {
        snprintf(v.target, sizeof(v.target), "%s", "нет свободного слота");
    }
    return v;
}

/// Выполнить просьбу экрана обновления.
///
/// Проверка и запись — здесь, а не в экране: экран не знает ни про SD, ни про
/// сеть, ни про флеш. Он только сообщает, что человек нажал.
///
/// Запись блокирующая и может идти минуты. Это осознанно: во время записи
/// нельзя ни отвечать в чат, ни сохранять тред — а неблокирующая запись во
/// флеш потребовала бы держать открытыми источник, `Update` и состояние между
/// кадрами, то есть намного больше кода и памяти, чем стоит удобство. Экран
/// показывает прогресс до и после, но кадры между порциями не рисуются.
/// Печать прогресса записи по Serial.
///
/// Каждые 5 % вместо каждой порции: 4 КБ — это ~700 сообщений на образ
/// 2.96 МиБ, и порт захлебнулся бы строками, среди которых не видно итога.
void ota_progress_to_serial(size_t written, size_t total, void* user)
{
    (void)user;

    // Экран — на каждой порции: полоса должна двигаться, иначе трёхминутная
    // запись выглядит зависшей. Это дешёвая операция: перерисовывается только
    // сама полоса (`OtaScreen::draw`), а не кадр целиком.
    if (g_screen == Screen::Ota) {
        ui::OtaScreen::View v = g_ota_screen.view();
        if (v.phase == ui::OtaScreen::Phase::Writing || v.phase == ui::OtaScreen::Phase::Downloading) {
            v.written = written;
            if (total > 0) v.total = total;
            g_ota_screen.set_view(v);
            g_ota_screen.draw();
        }
    }

    if (total == 0) return;
    const size_t pct = (written * 100) / total;
    if (pct % 5 != 0) return;
    // Повтор на том же проценте — не печатаем: порции не всегда делятся так,
    // чтобы 5 % приходились на одну.
    static size_t last_pct = 101;
    if (pct == last_pct) return;
    last_pct = pct;
    if (pct == 100) last_pct = 101;  // следующая запись начнёт заново
    Serial.printf("Serial: записано %u %%\n", static_cast<unsigned>(pct));
}

/// Печать прогресса прошивки C6 по Serial.
///
/// Каждые 10 %, а не 5: образ C6 — 1,2 МБ, порций вдвое меньше, чем у P4, и
/// 5 % дали бы строку на каждые две порции. Экран при этом не трогаем: команда
/// приёмочная, запускается по Serial, и на дисплее в это время может быть что
/// угодно.
void c6_progress_to_serial(size_t written, size_t total, void* user)
{
    (void)user;
    if (total == 0) return;
    const size_t pct = (written * 100) / total;
    if (pct % 10 != 0) return;
    static size_t last_pct = 101;
    if (pct == last_pct) return;
    last_pct = pct;
    if (pct == 100) last_pct = 101;
    Serial.printf("Serial: C6 записано %u %%\n", static_cast<unsigned>(pct));
}

/// Собрать строку состояния списка релизов.
///
/// Числа, а не «есть обновления»: человек с платой в руках видит, что список
/// дошёл целиком, и отличает «один пригодный» от «список не разобрался».
///
/// Сама сборка — в `github::list_note`: подпись несёт причину отказа целиком, и
/// её обрезку надо видеть в тесте, а не глазами на плате (там она уже была —
/// «не для обновления с устро»). Здесь только вывод.
void set_release_note(ui::OtaScreen::View& v)
{
    bool truncated = false;
    github::list_note(g_releases, v.list_note, sizeof(v.list_note), &truncated);
    // Обрезка значит, что буфер экрана меньше, чем нужно подписи. Молчать об
    // этом нельзя: человек прочитает обрубок как обычную фразу.
    if (truncated) Serial.println("Serial: подпись списка не влезла в буфер — увеличьте View::list_note");
}

/// Запросить список релизов с GitHub и показать его.
///
/// Отдельная функция, а не ветка в `handle_ota_request`: список читается и с
/// экрана, и по Serial, и это заметно больше кода, чем остальные запросы.
void load_releases()
{
    ui::OtaScreen::View v = build_ota_view();
    v.tab = ui::OtaScreen::Tab::Github;
    v.phase = ui::OtaScreen::Phase::Loading;
    v.source[0] = '\0';
    v.verdict[0] = '\0';
    v.warning[0] = '\0';
    snprintf(v.list_note, sizeof(v.list_note), "%s", "читаю список с GitHub…");
    v.releases = &g_releases;
    g_ota_screen.set_view(v);
    g_ota_screen.invalidate();
    g_ota_screen.draw();

    Serial.printf("Serial: запрашиваю список релизов…\n");

    hw::ReleaseClient client;
    char err[160] = {};
    // Токена нет: репозиторий публичный, а ключ в NVS ради списка релизов —
    // лишний секрет, который придётся вводить с клавиатуры. 60 запросов в час
    // хватает с запасом: список читается один раз и по Ctrl+H.
    const bool ok = client.fetch(cfg::kReleasesUrl, nullptr, g_releases, err, sizeof(err), nullptr, nullptr);

    v = build_ota_view();
    v.tab = ui::OtaScreen::Tab::Github;
    v.releases = &g_releases;
    v.selected = 0;
    v.scroll = 0;
    v.source[0] = '\0';

    if (!ok) {
        v.phase = ui::OtaScreen::Phase::Failed;
        snprintf(v.verdict, sizeof(v.verdict), "%s", err);
        snprintf(v.list_note, sizeof(v.list_note), "%s", "список не получен");
        g_releases = github::List{};
        g_ota_screen.set_view(v);
        g_ota_screen.invalidate();
        g_ota_screen.draw();
        Serial.printf("Serial: список релизов не получен — %s\n", err);
        return;
    }

    g_releases_loaded = true;
    v.phase = ui::OtaScreen::Phase::List;
    set_release_note(v);

    // Выбор — первая строка: список уже содержит только пригодные релизы, и
    // порядок в нём — от новых к старым, то есть первая и есть самая свежая.
    v.selected = 0;
    v.scroll = 0;

    g_ota_screen.set_view(v);
    g_ota_screen.invalidate();
    g_ota_screen.draw();

    Serial.printf("Serial: версий для записи %u%s\n", static_cast<unsigned>(g_releases.count),
        g_releases.dropped > 0 ? ", список урезан" : "");
    // Подпись печатаем целиком: вся история с обрезкой была про неё, и глазами
    // на экране «строка кончилась» не отличить от «строка не влезла в буфер».
    Serial.printf("Serial: подпись списка: %s\n", v.list_note);
    if (g_releases.skipped > 0) {
        Serial.printf("Serial: отброшено непригодных %u, самый свежий %s — %s\n",
            static_cast<unsigned>(g_releases.skipped), g_releases.latest_tag, g_releases.latest_reason);
    }
    for (size_t i = 0; i < g_releases.count; ++i) {
        const github::Release& r = g_releases.items[i];
        Serial.printf("Serial:   %s %s · %u байт · %s\n", r.tag, r.date, static_cast<unsigned>(r.size),
            r.sha256[0] != '\0' ? "sha256 есть" : "без sha256");
    }
}

/// Можно ли начинать запись прошивки при текущем питании.
///
/// Правило записано в плане v1.2.0 как работающее, а в коде его не было до
/// 30.11.2026 — нашлось чтением кода, не тестами: правило живёт здесь, в
/// `main`, а `env:native` этот файл не собирает. Отсюда отдельный модуль
/// `util/ota_guard` с тестами: решение считается там, а здесь только
/// перевод «что известно о питании» в его форму.
///
/// Вызывается на всех трёх путях записи (`Ctrl+U`, `ota start`, `ota gh`):
/// три копии правила разошлись бы так же, как когда-то разошлись два пути к
/// `Update` (Р-052).
///
/// @param where что именно пишется — для журнала: `ota start` или `ota gh`
/// @return true, если писать можно; при отказе экран и Serial уже сказали
bool ota_power_allows_write(const char* where)
{
    otaguard::PowerState p;
    p.level = g_power.level;
    p.charging = g_power.state == m5::charge_state_t::charging;
    p.battery_absent = g_power.absent;

    const uint8_t warn = g_settings.config().battery_warn_percent;
    const otaguard::Verdict verdict = otaguard::check(p, warn);

    char why[160];
    otaguard::reason(verdict, p, warn, why, sizeof(why));

    // Печатаем ВСЕГДА, включая разрешение: при приёмочном прогоне «отказ» без
    // причины неотличим от «правило сработало по мусору», а «разрешено»
    // непонятно, чем именно. Одна строка в журнале стоит дешевле, чем
    // повторный прогон с догадками.
    Serial.printf("Serial: %s — питание: %s\n", where, why);

    if (verdict != otaguard::Verdict::BatteryLow) return true;

    // Отказ виден так же, как отказ проверки образа: на экране в строке
    // вердикта и в журнале. Иначе `Ctrl+S` после `Ctrl+H` молчал бы, а
    // скрипт приёмки прочитал бы тишину как «запись идёт».
    const char* text = otaguard::message(verdict);
    ui::OtaScreen::View v = build_ota_view();
    v.phase = ui::OtaScreen::Phase::Failed;
    snprintf(v.verdict, sizeof(v.verdict), "%s", text);
    g_ota_screen.set_view(v);
    g_ota_screen.invalidate();
    g_ota_screen.draw();

    Serial.printf("Serial: запись не начата — %s\n", text);
    return false;
}

/// Скачать выбранный релиз прямо в неактивный слот.
///
/// Хеш берётся из ответа API (`digest`), а не из файла рядом: GitHub отдаёт
/// SHA-256 до скачивания, поэтому `Update.setSHA256` получает его ещё до
/// первой записи — и битый образ отвергается на `end()`, не переключив раздел.
void download_selected_release()
{
    const ui::OtaScreen::View& cur = g_ota_screen.view();
    if (cur.releases == nullptr || cur.selected >= cur.releases->count) return;

    const github::Release& r = cur.releases->items[cur.selected];
    // В списке только пригодные релизы, поэтому проверка выглядит лишней. Она
    // здесь не зря: список приходит из `github::parse`, а правило «что годится»
    // там меняется вместе с `kMinVersion`. Строка, проскочившая мимо правила,
    // должна упереться здесь, а не уйти в запись.
    if (!r.usable) {
        Serial.printf("Serial: %s не годится — %s\n", r.tag, r.reason);
        return;
    }

    // Питание до скачивания, а не после: скачать три мегабайта и только потом
    // узнать, что писать нельзя, — это минута трафика и лимита GitHub впустую.
    if (!ota_power_allows_write("ota gh")) return;

    snprintf(g_release_url, sizeof(g_release_url), "%s", r.url);
    snprintf(g_release_sha256, sizeof(g_release_sha256), "%s", r.sha256);
    snprintf(g_release_tag, sizeof(g_release_tag), "%s", r.tag);

    ui::OtaScreen::View v = build_ota_view();
    v.tab = ui::OtaScreen::Tab::Github;
    v.phase = ui::OtaScreen::Phase::Downloading;
    v.releases = &g_releases;
    v.selected = cur.selected;
    v.scroll = cur.scroll;
    snprintf(v.source, sizeof(v.source), "%s", g_release_tag);
    snprintf(v.verdict, sizeof(v.verdict), "%s", "скачиваю и пишу в свободный слот");
    v.written = 0;
    v.total = r.size;
    g_ota_screen.set_view(v);
    g_ota_screen.invalidate();
    g_ota_screen.draw();

    Serial.printf("Serial: скачиваю %s (%u байт, sha256 %s)\n", g_release_tag, static_cast<unsigned>(r.size),
        g_release_sha256[0] != '\0' ? "есть" : "нет");

    hw::OtaReport report;
    const bool ok = g_ota_updater.write(hw::OtaSource::Http, g_release_url,
        g_release_sha256[0] != '\0' ? g_release_sha256 : nullptr, report, ota_progress_to_serial, nullptr);

    v = build_ota_view();
    v.tab = ui::OtaScreen::Tab::Github;
    v.phase = ok ? ui::OtaScreen::Phase::Written : ui::OtaScreen::Phase::Failed;
    v.releases = &g_releases;
    v.selected = cur.selected;
    v.scroll = cur.scroll;
    snprintf(v.source, sizeof(v.source), "%s", g_release_tag);
    snprintf(v.verdict, sizeof(v.verdict), "%s", report.text);
    v.written = report.written;
    v.total = report.total;
    g_ota_screen.set_view(v);
    g_ota_screen.invalidate();
    g_ota_screen.draw();

    Serial.printf("Serial: ota download — %s (%s), %u байт\n", ok ? "записан" : "отказ", report.text,
        static_cast<unsigned>(report.written));
    if (ok) Serial.println("Serial: R — перезагрузиться в записанную прошивку");
}

void handle_ota_request(ui::OtaScreen::Request req)
{
    if (req == ui::OtaScreen::Request::None) return;

    if (req == ui::OtaScreen::Request::Close) {
        switch_screen(g_ota_return);
        return;
    }

    if (req == ui::OtaScreen::Request::Reboot) {
        Serial.println("Serial: перезагрузка в записанную прошивку");
        Serial.flush();
        ESP.restart();
        return;
    }

    // Список релизов и работа с ним — до выбора источника: у списка источник
    // не «путь на карте или адрес», а ответ API, и общий разбор схемы ниже к
    // нему не относится.
    if (req == ui::OtaScreen::Request::LoadReleases) {
        g_releases_wanted = false;
        load_releases();
        return;
    }

    if (req == ui::OtaScreen::Request::SelectRelease) {
        // Строку выбрали — показать её источник в списке. Вердикт сбрасывается:
        // он относился к другому образу, и оставлять его значило бы показывать
        // «проверен» над файлом, который не проверяли.
        ui::OtaScreen::View v = g_ota_screen.view();
        if (v.releases != nullptr && v.selected < v.releases->count) {
            snprintf(v.source, sizeof(v.source), "%s", v.releases->items[v.selected].tag);
        }
        v.verdict[0] = '\0';
        v.warning[0] = '\0';
        set_release_note(v);
        g_ota_screen.set_view(v);
        // Без `invalidate()`: экран сам перекрасит две строки, между которыми
        // переехал выбор. Полная отрисовка здесь заливала экран чёрным на
        // каждую стрелку — это и было мерцание при `↑↓` (29.11.2026).
        g_ota_screen.draw();
        return;
    }

    if (req == ui::OtaScreen::Request::DownloadRelease) {
        download_selected_release();
        return;
    }

    if (req == ui::OtaScreen::Request::SwitchTab) {
        ui::OtaScreen::View v = g_ota_screen.view();
        v.tab = v.tab == ui::OtaScreen::Tab::Github ? ui::OtaScreen::Tab::Local : ui::OtaScreen::Tab::Github;
        v.verdict[0] = '\0';
        v.warning[0] = '\0';
        v.source[0] = '\0';
        if (v.tab == ui::OtaScreen::Tab::Github) {
            v.releases = &g_releases;
            v.phase = g_releases_loaded ? ui::OtaScreen::Phase::List : ui::OtaScreen::Phase::Idle;
            if (g_releases_loaded) {
                set_release_note(v);
            } else {
                // Возврат на вкладку GitHub до первого чтения — это тоже
                // «покажи список»: иначе человек видел бы пустоту с прошлой
                // строкой состояния.
                snprintf(v.list_note, sizeof(v.list_note), "%s", "читаю список с GitHub…");
                g_releases_wanted = true;
            }
        } else {
            v.phase = ui::OtaScreen::Phase::Idle;
        }
        g_ota_screen.set_view(v);
        g_ota_screen.invalidate();
        g_ota_screen.draw();
        return;
    }

    // Источник определяем по схеме, а не только по `https://`: адрес с
    // `http://` — тоже сеть, и отказ «обновление только по HTTPS» должен
    // приходить от сетевого пути, а не «файл не найден» от SD. Найдено на
    // плате 29.11.2026: `ota check http://…` искал файл на карте.
    const bool net = strncmp(g_ota_path, "https://", 8) == 0 || strncmp(g_ota_path, "http://", 7) == 0;
    const hw::OtaSource source = net ? hw::OtaSource::Http : hw::OtaSource::Sd;

    if (req == ui::OtaScreen::Request::Check) {
        Serial.printf("Serial: проверяю образ %s…\n", g_ota_path);

        ui::OtaScreen::View v = build_ota_view();
        v.phase = ui::OtaScreen::Phase::Checking;
        g_ota_screen.set_view(v);
        g_ota_screen.draw();

        hw::OtaReport report;
        const bool ok = g_ota_updater.check(source, g_ota_path, report);

        v = build_ota_view();
        v.phase = ok ? ui::OtaScreen::Phase::Verdict : ui::OtaScreen::Phase::Failed;
        snprintf(v.verdict, sizeof(v.verdict), "%s", report.text);
        if (ok) {
            // «Не новее» — не отказ, но и не то, что стоит проглатывать:
            // запись той же версии перезагрузит плату ради ничего.
            //
            // Оговорка о хеше — в конец очереди: версия решает, писать ли
            // вообще, а хеш — как именно проверять. Две оговорки в одну строку
            // не влезают, поэтому показывается более важная; полная картина
            // уходит в Serial.
            if (report.version_unknown) {
                snprintf(v.warning, sizeof(v.warning), "%s", "версию сравнить не удалось — решайте сами");
            } else if (!report.newer) {
                snprintf(v.warning, sizeof(v.warning), "%s", "версия не новее установленной");
            } else if (!report.hash_found) {
                snprintf(v.warning, sizeof(v.warning), "%s", "рядом нет .sha256 — целостность не проверить");
            }
        }
        g_ota_screen.set_view(v);
        g_ota_screen.invalidate();
        g_ota_screen.draw();

        g_ota_verdict_ok = ok;
        // Предупреждение печатается и в Serial: `ota check` подаёт скрипт
        // приёмки, и «принят» без оговорки о версии он прочитал бы как
        // «новее установленной». На экране эта строка есть, а по Serial её
        // не было — и С11 часть 1 на образе старой версии прошла бы молча.
        //
        // Хеш печатается отдельно и всегда: по нему видно, будет ли проверка
        // целостности, а короткая строка предупреждения о хеше уступает место
        // более важной оговорке о версии.
        Serial.printf("Serial: ota check — %s (%s)%s%s\n", ok ? "принят" : "отказ", report.text,
            v.warning[0] != '\0' ? " — " : "", v.warning);
        if (ok) {
            Serial.printf("Serial: ota hash — %s\n", report.hash_found
                                                         ? "есть .sha256, целостность будет проверена"
                                                         : "рядом нет .sha256: целостность проверять нечем");
        }
        return;
    }

    if (req == ui::OtaScreen::Request::Write) {
        // Второе подтверждение — уже на уровне экрана: Ctrl+S нажимается из
        // вердикта, а вердикт есть только после проверки.
        if (!g_ota_verdict_ok) {
            // Отказ виден и на экране, и в Serial: команду по Serial подаёт
            // скрипт приёмки, и молчание он прочитал бы как «запись идёт».
            const char* text = "сначала проверьте образ (Enter или ota check)";
            g_ota_screen.set_view([&] {
                ui::OtaScreen::View v = build_ota_view();
                v.phase = ui::OtaScreen::Phase::Failed;
                snprintf(v.verdict, sizeof(v.verdict), "%s", text);
                return v;
            }());
            g_ota_screen.invalidate();
            g_ota_screen.draw();
            Serial.printf("Serial: запись не начата — %s\n", text);
            return;
        }

        // Питание — после проверки образа, но до записи: смотреть его на
        // образе, который всё равно будет отвергнут, значит показать отказ не
        // по той причине. Правило живёт в util/ota_guard (тесты на хосте).
        if (!ota_power_allows_write("ota start")) return;

        Serial.printf("Serial: записываю образ %s…\n", g_ota_path);

        ui::OtaScreen::View v = build_ota_view();
        v.phase = ui::OtaScreen::Phase::Writing;
        snprintf(v.verdict, sizeof(v.verdict), "%s", "проверен, пишу в свободный слот");
        g_ota_screen.set_view(v);
        g_ota_screen.invalidate();
        g_ota_screen.draw();

        hw::OtaReport report;
        // SHA-256 берётся из файла `.sha256` рядом с образом — его `hw::ota`
        // ищет сам. Так `Ctrl+U` и команда по Serial проверяют целостность
        // без отдельного поля: владелец кладёт два файла, и этого достаточно.
        //
        // Прогресс идёт и в Serial: запись занимает минуты, и скрипт приёмки
        // должен видеть, что плата жива, а не гадать по тишине.
        const bool ok = g_ota_updater.write(source, g_ota_path, nullptr, report, ota_progress_to_serial, nullptr);

        v = build_ota_view();
        v.phase = ok ? ui::OtaScreen::Phase::Written : ui::OtaScreen::Phase::Failed;
        snprintf(v.verdict, sizeof(v.verdict), "%s", report.text);
        v.written = report.written;
        v.total = report.total;
        g_ota_screen.set_view(v);
        g_ota_screen.invalidate();
        g_ota_screen.draw();

        Serial.printf("Serial: ota write — %s (%s), %u байт\n", ok ? "записан" : "отказ", report.text,
            static_cast<unsigned>(report.written));
        return;
    }
}

/// Обновить снимок экрана «О программе» раз в секунду.
///
/// Отдельно от update_tray(), хотя частота та же: снимок нужен, только когда
/// экран открыт, и собирать его на остальных экранах значило бы дёргать Wi-Fi
/// ради строки, которую никто не видит. Часы и трей обновляются сами.
void update_about()
{
    static unsigned long at_ms = 0;

    if (g_screen != Screen::About) return;

    const unsigned long now = millis();
    if (at_ms != 0 && now - at_ms < 1000) return;
    at_ms = now;

    g_about_screen.set_info(build_about_info());
}

/// Собрать снимок для трея.
tray::Info build_tray_info()
{
    tray::Info info;

    if (g_wifi.connected()) {
        info.wifi_connected = true;
        info.wifi_level = tray::wifi_level(true, g_wifi.rssi());
    } else if (g_wifi.connecting()) {
        info.wifi_connecting = true;
    }
    tray::wifi_label(info.wifi_connected, info.wifi_connecting, info.wifi_text, sizeof(info.wifi_text));

    // Состояние заряда с памятью: M5Unified на Tab5 различает только
    // направление тока, а «тока нет» — это и «заряжен», и «аккумулятора нет».
    // Вывод «заряжено» делается лишь потому, что заряд в этой сессии уже шёл,
    // и лишь пока известно, что аккумулятор на месте.
    static tray::Charge charge = tray::Charge::Unknown;
    charge = tray::next_charge(charge, g_power.state == m5::charge_state_t::charging,
        g_power.state == m5::charge_state_t::discharging, g_power.absent);
    info.charge = charge;

    // Процент достоверен только на разряде. Пока идёт заряд,
    // `getBatteryLevel()` показывает 100 % при любом реальном уровне (см.
    // include/util/tray_state.h).
    info.battery_known = charge == tray::Charge::Discharging && g_power.level >= 0;
    info.battery_percent = g_power.level;
    tray::battery_label(charge, info.battery_known, info.battery_percent, info.battery_text, sizeof(info.battery_text));

    // Часы. Берём системное время, а не RTC: на незаряженном суперконденсаторе
    // RTC отдаёт мусор, а системные часы выставляет clock_sync (NTP или RTC при
    // старте). Пока время не осмысленное, поле остаётся пустым — «01 янв.
    // 00:00» в трее выглядело бы как сломанные часы, а пустое место честно
    // говорит «времени ещё нет».
    if (hw::clock_sync::valid()) {
        const time_t now = time(nullptr);
        struct tm t{};
        localtime_r(&now, &t);
        tray::clock_label(
            t.tm_wday, t.tm_mday, t.tm_mon + 1, t.tm_hour, t.tm_min, info.clock_text, sizeof(info.clock_text));
    }

    return info;
}

/// Обновить светодиоды клавиатуры.
///
/// Вызывается раз в кадр: драйвер сам не трогает I2C, если ни цвет, ни яркость
/// не изменились, — а меняются они редко. Вызов дешёвый и на каждом кадре
/// нужен, потому что состояние берётся из разных мест (экран чата, INA226),
/// и собирать его «по событию» значило бы забыть про половину переходов.
void update_leds()
{
    led::Status s;
    g_chat_screen.fill_model_status(s);

    s.charging = g_power.state == m5::charge_state_t::charging;
    s.discharging = g_power.state == m5::charge_state_t::discharging;

    // Аккумулятора нет — гасим правый светодиод. Без этого одиночный выброс
    // тока при снятии батареи (направление определяется по току, а он в этот
    // момент скачет) мог показать зелёный «всё в порядке» на пустом отсеке —
    // то есть соврать ровно так же, как врал трей.
    if (g_power.absent) {
        s.charging = false;
        s.discharging = false;
    }

    s.battery_level = g_power.level;

    const led::Colors c = led::compute(s);
    g_keyboard.setLeds(c.model, c.power);
}

/// Показать трей на текущем экране, если снимок изменился.
///
/// Отдельно от update_leds(), хотя снимок тот же: светодиоды обновляются
/// каждый кадр (драйвер сам отсекает повторы по I2C), а трей — только при
/// изменении. Иначе сорок строк с фоном перерисовывались бы сто раз в секунду.
///
/// Снимок берётся раз в секунду, как и питание. Причина — RSSI: он меняется от
/// помех на единицы дБм, и опрос каждый кадр заставлял бы перерисовывать
/// значок почти непрерывно. Глазами это читается как мерцание, а пользы в
/// уровне сигнала с точностью до кадра нет.
void update_tray()
{
    static tray::Info drawn;
    static bool first = true;
    static unsigned long at_ms = 0;

    const unsigned long now = millis();
    if (!first && now - at_ms < 1000) return;
    at_ms = now;

    const tray::Info info = build_tray_info();
    ui::set_live_info(info);

    if (!first && info == drawn) return;
    first = false;
    drawn = info;

    // Рисуем на любом экране, включая диагностику: drawAll() рисует трей при
    // входе, но показания меняются и после — заряд садится, сеть пропадает.
    ui::draw_tray(M5.Display.width());
}

}  // namespace

void setup()
{
    auto m5cfg = M5.config();
    M5.begin(m5cfg);

    // Буфер приёма больше стандартных 256 байт: при `put` по линии идут
    // строки по ~970 байт, и с малым буфером драйвер терял бы хвост, пока
    // loop() занят отрисовкой. 8 КБ — запас на несколько строк.
    Serial.setRxBufferSize(8192);
    Serial.begin(115200);
    delay(200);

    Serial.println();
    Serial.println("=== TAB5 AI Assistant " APP_VERSION " ===");
    // Слот печатаем в шапке: при приёмке OTA без него «какая прошивка
    // работает» и «из какого слота» неразличимы, а после отката это первое,
    // что нужно знать. Стоит ничего не стоит: `esp_ota_get_running_partition`
    // уже вызывается в `g_ota_verify.begin()`.
    if (const esp_partition_t* running = esp_ota_get_running_partition(); running != nullptr) {
        esp_ota_img_states_t st = ESP_OTA_IMG_UNDEFINED;
        const char* state_name = "?";
        if (esp_ota_get_state_partition(running, &st) == ESP_OK) {
            switch (st) {
            case ESP_OTA_IMG_NEW: state_name = "NEW"; break;
            case ESP_OTA_IMG_PENDING_VERIFY: state_name = "PENDING_VERIFY"; break;
            case ESP_OTA_IMG_VALID: state_name = "VALID"; break;
            case ESP_OTA_IMG_INVALID: state_name = "INVALID"; break;
            case ESP_OTA_IMG_ABORTED: state_name = "ABORTED"; break;
            default: state_name = "UNDEFINED"; break;
            }
        }
        Serial.printf("Слот: %s @ 0x%06lX, состояние %s\n", running->label,
            static_cast<unsigned long>(running->address), state_name);
    }

    // --- Годность прошивки после OTA (Р-054) ---------------------------------
    // До всего остального: если новая прошивка уже дважды не подтвердилась,
    // откатываться надо раньше, чем поднимать SD и Wi-Fi. Иначе человек ждёт
    // загрузку, потом видит откат — и не понимает, что произошло.
    //
    // `begin()` читает счётчик из RTC-памяти: она единственное место, доступное
    // до `nvs_flash_init()` (см. hw/ota_verify.h).
    const otaverify::BootAction boot_action = g_ota_verify.begin();
    switch (boot_action) {
    case otaverify::BootAction::PendingVerify:
        Serial.println("OTA: прошивка ждёт подтверждения (первый запуск после обновления)");
        // Подтверждаем не сразу, а когда экран проживёт N секунд: «образ
        // загрузился» и «образ работает» — разные вещи, и паника в первые
        // секунды после старта — обычное дело у нерабочей сборки.
        g_ota_confirm_at_ms = millis() + otaverify::kVerifyDelayMs;
        break;
    case otaverify::BootAction::LastChance: {
        // Прошлый старт этой версии не подтвердился. Это последняя попытка;
        // счётчик уже увеличен, и если и она не кончится подтверждением,
        // следующий старт откатит.
        Serial.printf("OTA: прошлый запуск не подтвердился — попытка %u из %u\n",
            static_cast<unsigned>(g_ota_verify.state().boots), static_cast<unsigned>(otaverify::kMaxUnconfirmedBoots));
        g_ota_confirm_at_ms = millis() + otaverify::kVerifyDelayMs;
        break;
    }
    case otaverify::BootAction::Rollback: {
        char reason[128];
        otaverify::rollback_reason(g_ota_verify.state(), reason, sizeof(reason));
        Serial.printf("OTA: %s\n", reason);

        // На экране — короткая строка перед откатом: перезагрузка происходит
        // за доли секунды, и без неё человек видит «мигнуло и стало по-старому».
        M5.Display.fillScreen(ui::theme::kBg);
        M5.Display.setFont(ui::font());
        M5.Display.setTextColor(ui::theme::kWarn, ui::theme::kBg);
        M5.Display.setTextDatum(textdatum_t::top_left);
        M5.Display.drawString("Прошивка не запустилась — возвращаю прежнюю", 16, 40);
        M5.Display.drawString(reason, 16, 72);
        delay(700);

        char err[128];
        if (!g_ota_verify.rollback_now(err, sizeof(err))) {
            // Откат не удался — об этом надо сказать честно: дальше только
            // кабель. Молчать значило бы оставить человека с «ничего не
            // произошло».
            Serial.printf("OTA: %s\n", err);
            M5.Display.setTextColor(ui::theme::kDanger, ui::theme::kBg);
            M5.Display.drawString(err, 16, 112);
            delay(4000);
        }
        break;
    }
    case otaverify::BootAction::Normal: break;
    }

    // Панель физически 720x1280 (портрет), поэтому ландшафт - это поворот
    // 1 или 3, и они отличаются на 180 градусов. Поворот 1 даёт картинку
    // вверх ногами, правильный - 3.
    M5.Display.setRotation(3);
    M5.Display.setBrightness(128);
    M5.Display.fillScreen(ui::theme::kBg);

    // Заставка как только есть куда рисовать. Дальше каждый этап инициализации
    // отмечается в ней же: экран не остаётся чёрным на несколько секунд, и
    // видно, на чём именно устройство остановилось, если что-то не поднимется.
    ui::splash_begin(M5.Display.width(), M5.Display.height());

    logLine("Экран: %dx%d, поворот %d", M5.Display.width(), M5.Display.height(), M5.Display.getRotation());
    logLine("PSRAM: %u КБ, flash: %u МБ", (unsigned)(ESP.getPsramSize() / 1024),
        (unsigned)(ESP.getFlashChipSize() / (1024 * 1024)));
    logLine("Свободно: heap %u КБ, PSRAM %u КБ", (unsigned)(ESP.getFreeHeap() / 1024),
        (unsigned)(ESP.getFreePsram() / 1024));
    logLine("CPU: %u МГц", (unsigned)getCpuFrequencyMhz());

    ui::splash_step(ui::SplashStep::Display, "1280×720");

    // --- Питание ------------------------------------------------------------
    // Напряжение и ток INA226 печатаем как есть, без вывода «есть батарея»:
    // пустой отсек даёт такое же напряжение, как заряженный аккумулятор.
    // Состояние заряда M5Unified определяет по току - оно и показывается.
    const int millivolts = M5.Power.getBatteryVoltage();
    const int current = M5.Power.getBatteryCurrent();
    const auto charge_state = M5.Power.getChargeState();
    logLine("Питание: %.2f В, %+d мА, %s", millivolts / 1000.0f, current, chargeStateName(charge_state));
    logLine("Наличие АКБ: %s", M5.Power.getBatteryPresence() == m5::battery_presence_t::present
                                   ? "есть"
                                   : "не определяется (нет аппаратного признака)");
    logLine("Проценты (считаются от напряжения, при заряде недостоверны): %d %%", M5.Power.getBatteryLevel());

    char power_status[48];
    formatPowerStatus(power_status, sizeof(power_status));

    // Первое чтение состояния питания для трея и светодиодов. Дальше loop()
    // обновляет его раз в секунду; без этого до первой секунды трей собирался
    // бы из нулей и показывал «0.00 В».
    update_power();

    // --- SD -----------------------------------------------------------------
    // Вариант платы m5stack_tab5 не задаёт BOARD_SDMMC_POWER_CHANNEL, поэтому
    // Arduino не включает LDO4 - питание карты. Без этого mount падает
    // в send_op_cond timeout (0x107). esp-bsp делает это явно.
    SD_MMC.setPowerChannel(4);
    if (SD_MMC.begin(cfg::kMountPoint, false) && SD_MMC.cardType() != CARD_NONE) {
        format_bytes(SD_MMC.totalBytes(), g_sd_size, sizeof(g_sd_size));
        File probe = SD_MMC.open("/.probe", FILE_WRITE);
        if (probe) {
            probe.print("ok");
            probe.close();
            SD_MMC.remove("/.probe");
            g_sd_ok = true;
        }
        logLine("SD: %s, запись %s", g_sd_size, g_sd_ok ? "работает" : "НЕ работает");
    } else {
        logLine("SD: НЕ смонтирована");
    }

    ui::splash_step(ui::SplashStep::Storage, g_sd_ok ? g_sd_size : "нет карты");

    // --- Настройки ----------------------------------------------------------
    // Секреты читаются из NVS в любом случае, файл — только если SD доступна.
    const bool settings_ok = g_settings.begin();
    logLine("Настройки: %s, модель %s, таймзона %s", settings_ok ? "из файла" : "по умолчанию",
        g_settings.config().api_model, g_settings.config().timezone);

    ui::splash_step(ui::SplashStep::Settings, g_settings.config().api_model);

    // --- Клавиатура ---------------------------------------------------------
    g_kbd_ok = g_keyboard.begin();
    g_kbd_version = g_kbd_ok ? g_keyboard.firmwareVersion() : 0;
    if (g_kbd_ok) {
        logLine("Клавиатура: OK, прошивка v%u", g_kbd_version);
        // Заводская яркость светодиодов — 20; в тёмной комнате это заметно
        // слепит, а смысла в яркой индикации нет: светодиоды тут для
        // «взглянул и понял», а не для освещения. Половина от заводской.
        g_keyboard.setLedBrightness(10);
    } else {
        logLine("Клавиатура: НЕ отвечает на адресе 0x%02X", cfg::kKeyboardAddr);
    }

    // «Нет» вместо «не найдена»: A164 снимают штатно, и слово «не найдена»
    // звучит как поломка. Человек должен понять, что набирать можно и так, —
    // это и написано в строке ниже.
    ui::splash_step(ui::SplashStep::Keyboard, g_kbd_ok ? "A164" : "нет, экранная");

    // Экранная клавиатура: без A164 она обязательна — иначе не набрать ни
    // вопроса, ни пароля, ни ключа. С клавиатурой панель не показывается
    // вовсе: под рукой настоящие клавиши, и лишняя полоса только отнимала бы
    // место. Решение принимается здесь один раз, по факту ответа драйвера.
    ui::soft_ui_set_keyboard_present(g_kbd_ok);
    logLine("Ввод: %s", g_kbd_ok ? "клавиатура A164" : "экранная клавиатура (A164 не найдена)");

    // Настройки, которые видны сразу: яркость и раскладка. Читались они и
    // раньше, но не применялись — config.json существовал, а экран и
    // клавиатура жили на значениях по умолчанию. Это как раз то расхождение
    // документации с кодом, которое находят глазами, а не тестами.
    // Яркость 0 в настройках — это «всегда темно», а не «не гасить». Правило
    // одно на весь код (util/backlight), поэтому применяется оно здесь, а не
    // сырое значение из файла.
    apply_backlight();
    g_keyboard.setLayout(g_settings.config().layout_russian ? keymap::Layout::Russian : keymap::Layout::Latin);
    logLine("Яркость %u, раскладка %s, таймаут подсветки %u мин", g_settings.config().brightness, layoutName(),
        g_settings.config().screen_timeout_min);

    // --- Часы ---------------------------------------------------------------
    // Таймзона нужна до первого треда: по ней чат формирует метки времени в
    // файле. Синхронизация по NTP пойдёт в loop(), когда поднимется Wi-Fi.
    hw::clock_sync::begin(g_settings.config());

    // --- Wi-Fi --------------------------------------------------------------
    // Подключение к сохранённой сети запускаем в фоне: неблокирующий start
    // и tick() в цикле, иначе первый экран замирал бы до 20 секунд.
    //
    // Сам `begin()` при этом блокирующий: на живой плате он занимает 2.3 с
    // (первый WiFi.mode поднимает SDIO к сопроцессору C6). Именно поэтому шаг
    // помечается ДО вызова, а не после: иначе полоса стояла бы 2.3 с без
    // объяснения, и заставка выглядела бы разыгранной. Здесь же на экране
    // видно «Сеть ● поднимаю радио…» — то есть что именно происходит.
    //
    // Блокирующее ожидание оставлено в заставке намеренно. Унести его в loop()
    // можно, но тогда на 2.3 с замирал бы уже рабочий экран с меню, где любое
    // нажатие проглатывается, — а заставка для того и нужна, чтобы старт
    // пережидался на экране, который этого и ожидает.
    ui::splash_step(ui::SplashStep::Network, "поднимаю радио…");

    const bool wifi_ok = g_wifi.begin();
    if (wifi_ok) {
        g_wifi.auto_connect(g_settings.secrets());
        // Подпись меняется на настоящую: радио уже поднято, а DHCP идёт в фоне.
        ui::splash_step(ui::SplashStep::Network, "подключаюсь в фоне");
    } else {
        logLine("Wi-Fi: радио не поднялось");
        // Отдельный вызов, потому что при отказе подпись должна измениться:
        // «поднимаю радио…» на неудавшемся шаге было бы неправдой.
        ui::splash_step(ui::SplashStep::Network, "радио нет");
    }

    // Экран Wi-Fi привязываем к драйверам здесь: его tick() работает с этого
    // момента, даже если экран ни разу не открывали.
    g_wifi_screen.init(g_wifi, g_settings);

    // --- Чат -----------------------------------------------------------------
    // Хранилище тредов и экран чата. Каталог /chats создаётся здесь же; без SD
    // чат работать не сможет, и это видно по логу, а не по «пустому экрану».
    const bool chats_ok = g_chat_store.begin();
    if (!chats_ok) logLine("Чат: хранилище тредов недоступно (SD?)");

    // Архив документов. Без него инструменты агента отвечают модели «архив
    // недоступен» — это лучше, чем отключить инструменты целиком: модель
    // скажет пользователю, в чём дело.
    const bool notes_ok = g_doc_store.begin();
    logLine("Архив: %s", notes_ok ? "готов" : "недоступен (SD?)");

    // Напоминания. Без карты они не сохранятся, поэтому экран говорит это
    // словами, а инструменты агента отвечают модели «недоступны» — обещать
    // «поставил» без файла нельзя.
    const bool reminders_ok = g_reminder_store.begin();
    if (!reminders_ok) {
        logLine("Напоминания: %s", g_reminder_store.card_ok() ? "файл не разобран" : "недоступны (SD?)");
    } else {
        logLine("Напоминания: прочитаны");
    }

    g_chat_screen.init(g_api, g_chat_store, g_settings, g_wifi, g_doc_store, g_mic, g_speaker, g_speech);
    // Баннер «пора» и инструменты set_reminder: указатель, а не копия —
    // экран напоминаний и агент правят одно и то же хранилище. Указатель
    // передаётся всегда, даже если файл не разобран: `ready()` проверяется в
    // каждом вызове, и агент скажет причину, а не пообещает сохранить.
    g_chat_screen.set_reminders(&g_reminder_store);
    g_api_screen.init(g_settings, g_wifi);
    g_device_screen.init(g_settings);
    g_threads_screen.init(g_chat_store);
    // Экран заметок получает ссылку на хранилище всегда, даже если архив не
    // поднялся: ready() проверяется внутри, и экран покажет причину, а не
    // пустоту вместо неё.
    g_notes_screen.init(g_doc_store, g_settings);
    g_reminders_screen.init(g_reminder_store);
    g_help_screen.init();

    // Компактная строка состояния: подробности остались в Serial.
    snprintf(g_status, sizeof(g_status), "%s · SD %s%s · Wi-Fi %s · клав %s", power_status, g_sd_size,
        g_sd_ok ? " RW" : " RO", wifi_ok ? "OK" : "нет", g_kbd_ok ? "v1" : "нет");
    logLine("Статус: %s", g_status);

    // Стартуем в меню, а не в чате. При включении человек ещё не знает, зачем
    // взял устройство: меню показывает разом, что оно умеет и по какой
    // клавише, — это дешевле, чем вспоминать команды. Из меню в чат ведёт
    // Enter по первому пункту, а Esc возвращает в чат по умолчанию
    // (g_help_return = Chat).
    //
    // Чат всё равно готовим в фоне: onEnter() в меню не вызывается, поэтому
    // тред подгружаем здесь же. Иначе первый вход в чат начинался бы с пустой
    // ленты и чтения SD прямо на глазах.
    //
    // Снимок трея собираем до первой отрисовки: шапка рисует трей из
    // ui::live_info(), и без этого до первого прохода loop() на экране был бы
    // пустой трей — рамка батареи без подписи и палочки без уровня.
    ui::set_live_info(build_tray_info());

    g_chat_screen.onEnter();  // подготовить тред, но не показывать

    // Заставка досматривается здесь, а не раньше: к этому моменту всё уже
    // готово, и «Готово» с полной полосой — правда, а не обещание.
    ui::splash_finish();

    g_help_return = Screen::Chat;
    g_screen = Screen::Help;
    g_help_screen.onEnter();
    g_help_screen.draw();
}

/// Строка из Serial: вопрос в чат или подсказка.
///
/// Читаем неблокирующе: за проход забираем только то, что уже пришло, и
/// копим до перевода строки. Иначе ожидание конца строки замирало бы весь
/// интерфейс, как было бы с Serial.readStringUntil().
///
/// Буфер небольшой намеренно: вопрос длиннее — это не команда, а вставленный
/// случайно лог, и молча отправлять его в модель (за деньги) нельзя.
void poll_serial_command()
{
    static char line[1024];
    static size_t len = 0;
    static bool overflow = false;

    while (Serial.available() > 0) {
        const int ch = Serial.read();
        if (ch < 0) break;

        if (ch == '\n' || ch == '\r') {
            if (overflow) {
                Serial.println("Serial: строка слишком длинная — пропущена");
            } else if (len > 0) {
                const char* text = nullptr;
                size_t text_len = 0;
                switch (serialcmd::parse(line, len, &text, &text_len)) {
                case serialcmd::Kind::Ask:
                    // Вопрос уходит в текущий тред: команда не должна молча
                    // создавать новый — иначе история разговора выглядела бы
                    // потерянной.
                    if (!g_chat_screen.ask(text, text_len)) {
                        Serial.printf("Serial: вопрос не отправлен — %s\n", g_chat_screen.last_error());
                    }
                    break;
                case serialcmd::Kind::Help: Serial.println(serialcmd::help_text()); break;
                case serialcmd::Kind::Thread: g_chat_screen.print_thread(); break;
                case serialcmd::Kind::WifiOff:
                    // Выключение посреди хода оборвёт запрос — но именно это
                    // и проверяется приёмкой «что будет без интернета». Не
                    // запрещаем, а предупреждаем: команда диагностическая и
                    // набирается намеренно.
                    if (g_chat_screen.busy()) {
                        Serial.println("Serial: идёт ход — он оборвётся, модель ответит, что данные не проверены");
                    }
                    if (g_wifi.power_off()) {
                        Serial.println("Serial: Wi-Fi выключен (wifi on — вернуть)");
                    } else {
                        Serial.println("Serial: радио не поднималось, выключать нечего");
                    }
                    break;
                case serialcmd::Kind::WifiOn: {
                    if (g_wifi.radio_on() && g_wifi.connected()) {
                        Serial.println("Serial: Wi-Fi уже подключён");
                        break;
                    }
                    uint32_t elapsed = 0;
                    if (!g_wifi.power_on(&elapsed)) {
                        Serial.println("Serial: радио не включилось");
                        break;
                    }
                    Serial.printf("Serial: радио включено за %lu мс\n", static_cast<unsigned long>(elapsed));
                    // Драйвер поднят, но учётных данных у него нет — подключение
                    // по сохранённой сети запускаем сами.
                    g_wifi.auto_connect(g_settings.secrets());
                    Serial.println("Serial: Wi-Fi включён, подключаюсь по сохранённой сети");
                    break;
                }
                case serialcmd::Kind::Api: {
                    // Подмена адреса API — только для проверки на своём
                    // сервере. Полный адрес не печатаем: в нём может быть
                    // чужой хост, а лог Serial читается и без ключа.
                    if (g_chat_screen.busy()) {
                        Serial.println("Serial: идёт ход — адрес не меняю, дождитесь ответа или нажмите Esc");
                        break;
                    }
                    settings::Config next = g_settings.config();
                    if (text_len >= sizeof(next.api_base_url)) {
                        Serial.println("Serial: адрес длиннее 191 символа — не помещается");
                        break;
                    }
                    memcpy(next.api_base_url, text, text_len);
                    next.api_base_url[text_len] = '\0';

                    char err[128];
                    if (!g_settings.set_api_settings(next, err, sizeof(err))) {
                        Serial.printf("Serial: адрес не принят — %s\n", err);
                        break;
                    }
                    // Схемы инструментов и тело запроса читают конфиг при
                    // отправке, так что пересборка не нужна: следующий вопрос
                    // уже пойдёт на новый адрес.
                    Serial.println("Serial: адрес API изменён и сохранён в config.json");
                    break;
                }
                case serialcmd::Kind::Tz: {
                    // Смена таймзоны на месте: «я в Уфе, а часы по Москве» —
                    // обычная жалоба, и вынимать карту ради одной строки в
                    // config.json незачем.
                    char tz[settings::kMaxTimezone];
                    if (text_len >= sizeof(tz)) {
                        Serial.println("Serial: таймзона длиннее 31 символа — не помещается");
                        break;
                    }
                    memcpy(tz, text, text_len);
                    tz[text_len] = '\0';

                    char err[128];
                    if (!g_settings.set_timezone(tz, err, sizeof(err))) {
                        Serial.printf("Serial: таймзона не принята — %s\n", err);
                        break;
                    }
                    // Экран параметров держит черновик: без синхронизации
                    // Ctrl+S вернул бы прежний пояс.
                    if (g_screen == Screen::DeviceSettings) g_device_screen.sync_timezone(tz);

                    // TZ применяется сразу: часы в трее и метки в треде начнут
                    // считаться по новому поясу без перезагрузки. NTP уже сверен,
                    // системные часы хранят UTC — пересчёт делает localtime_r.
                    hw::clock_sync::begin(g_settings.config());
                    Serial.printf("Serial: таймзона %s сохранена и применена\n", tz);
                    update_tray();
                    break;
                }
                case serialcmd::Kind::NewThread: {
                    // То же, что Ctrl+N. Нужно ровно потому, что тред упирается
                    // в предел 200 сообщений: выйти из этого состояния можно
                    // только новым тредом, а клавишу скриптом не нажать.
                    if (g_chat_screen.busy()) {
                        Serial.println("Serial: идёт ход — новый тред не начинаю, дождитесь ответа или нажмите Esc");
                        break;
                    }
                    g_chat_screen.new_thread();
                    break;
                }
                case serialcmd::Kind::SaveAnswer: {
                    // То же, что Ctrl+S в чате. Скриптом клавишу не нажать, а
                    // приёмка «ответ сохранён в архив» иначе ждёт человека.
                    if (g_chat_screen.busy()) {
                        Serial.println("Serial: идёт ход — сохранять нечего, дождитесь ответа");
                        break;
                    }
                    Serial.println(
                        g_chat_screen.save_answer() ? "Serial: ответ сохранён в архив" : "Serial: ответ не сохранён");
                    break;
                }
                case serialcmd::Kind::DevStep: {
                    // То же, что стрелка на экране параметров: приёмка яркости и
                    // порогов разряда иначе требует человека у клавиатуры.
                    if (g_screen != Screen::DeviceSettings) {
                        Serial.println("Serial: сначала откройте экран параметров: screen settings");
                        break;
                    }
                    const devsettings::Step step = devsettings::parse_step(text, text_len);
                    if (step.param == devsettings::Param::None) {
                        Serial.println(
                            "Serial: шаг не распознан. Примеры: bright+1, timeout-1, layout, warn+1, tz+1, save");
                        break;
                    }
                    if (g_device_screen.apply_step(step.param, step.delta)) {
                        // Значение — в журнал: «шаг принят» не отвечает на вопрос
                        // «а на сколько?», и приёмка громкости на слух иначе
                        // требует человека у платы.
                        const settings::Config& d = g_device_screen.draft();
                        switch (step.param) {
                        case devsettings::Param::Tts:
                            Serial.printf("Serial: автоозвучка %s\n", d.tts_enabled ? "включена" : "выключена");
                            break;
                        case devsettings::Param::TtsVolume:
                            Serial.printf(
                                "Serial: громкость озвучки %u %%\n", static_cast<unsigned>(d.tts_volume_percent));
                            break;
                        default: Serial.println("Serial: шаг принят"); break;
                        }
                    } else {
                        Serial.println("Serial: шаг не изменил значение (граница или порядок порогов)");
                    }
                    if (g_device_screen.take_applied()) apply_device_settings();
                    break;
                }
                case serialcmd::Kind::Screen: {
                    // Открыть экран по имени — то же, что нажать Ctrl+…, но из
                    // скрипта. Приёмка «О программе» и меню иначе требует
                    // человека у клавиатуры, и прогон не повторяется.
                    char name[24];
                    if (text_len >= sizeof(name)) {
                        Serial.println("Serial: имя экрана слишком длинное");
                        break;
                    }
                    memcpy(name, text, text_len);
                    name[text_len] = '\0';

                    const serialcmd::Screen target = serialcmd::parse_screen(name, text_len);
                    if (target == serialcmd::Screen::None) {
                        Serial.printf("Serial: экрана «%s» нет — %s\n", name, serialcmd::help_text());
                        break;
                    }

                    // Из редактора заметки — та же блокировка, что у Ctrl+…:
                    // уход молча выбросил бы правку.
                    if (g_screen == Screen::Notes && g_notes_screen.has_unsaved_edits()) {
                        g_notes_screen.notice("Есть несохранённые правки — Ctrl+S сохранить · Esc выйти");
                        Serial.println("Serial: экран не открыт, в заметке есть несохранённые правки");
                        break;
                    }

                    switch (target) {
                    case serialcmd::Screen::Chat: switch_screen(Screen::Chat); break;
                    case serialcmd::Screen::Threads: switch_screen(Screen::Threads); break;
                    case serialcmd::Screen::Notes: switch_screen(Screen::Notes); break;
                    case serialcmd::Screen::Wifi: switch_screen(Screen::Wifi); break;
                    case serialcmd::Screen::Api: switch_screen(Screen::ApiSettings); break;
                    case serialcmd::Screen::Help:
                        // Как Ctrl+M: запоминаем, откуда пришли, чтобы Esc
                        // вернул туда же. Только не из самого меню: иначе Esc
                        // повёл бы в меню же, и выйти было бы нечем.
                        if (g_screen != Screen::Help) g_help_return = g_screen;
                        switch_screen(Screen::Help);
                        break;
                    case serialcmd::Screen::Diag: switch_screen(Screen::Diagnostic); break;
                    case serialcmd::Screen::Reminders: switch_screen(Screen::Reminders); break;
                    case serialcmd::Screen::About:
                        // Та же оговорка: `screen about` на самом экране
                        // «О программе» не должен делать возврат в него же.
                        if (g_screen != Screen::About) g_about_return = g_screen;
                        switch_screen(Screen::About);
                        break;
                    case serialcmd::Screen::Settings: switch_screen(Screen::DeviceSettings); break;
                    case serialcmd::Screen::Ota:
                        if (g_screen != Screen::Ota) g_ota_return = g_screen;
                        switch_screen(Screen::Ota);
                        break;
                    case serialcmd::Screen::None: break;
                    }
                    Serial.printf("Serial: экран %s открыт\n", name);
                    break;
                }
                case serialcmd::Kind::PutBegin: {
                    const serialcmd::PutArgs args = serialcmd::parse_put(line, len);
                    if (!args.valid || args.path == nullptr) {
                        Serial.printf("Serial: %s\n", serialcmd::help_text());
                        break;
                    }
                    if (g_receiver.active()) {
                        // Тихая замена начатого приёма потеряла бы уже
                        // принятые байты, и хеш в конце не сошёлся бы без
                        // объяснения. Говорим прямо.
                        Serial.println("Serial: приём уже идёт — put end или отмена");
                        break;
                    }
                    char put_path[160];
                    if (args.path_len >= sizeof(put_path)) {
                        Serial.println("Serial: путь слишком длинный");
                        break;
                    }
                    memcpy(put_path, args.path, args.path_len);
                    put_path[args.path_len] = '\0';

                    char sha[65];
                    memcpy(sha, args.sha256, args.sha256_len);
                    sha[args.sha256_len] = '\0';

                    char err[160];
                    const hw::PutResult r = g_receiver.begin(put_path, args.total, sha, err, sizeof(err));
                    if (r != hw::PutResult::Ok) {
                        Serial.printf("Serial: приём не начат — %s\n", err);
                        break;
                    }
                    Serial.printf("Serial: приём начат — %s, %u байт\n", g_receiver.path(),
                        static_cast<unsigned>(g_receiver.total()));
                    break;
                }
                case serialcmd::Kind::PutData: {
                    const serialcmd::PutArgs args = serialcmd::parse_put(line, len);
                    if (!args.valid || args.data == nullptr) break;

                    char err[160];
                    const hw::PutResult r = g_receiver.data(args.data, args.data_len, err, sizeof(err));
                    if (r != hw::PutResult::Ok) {
                        // На ошибке приём прекращаем целиком: продолжать после
                        // битой порции — значит гарантированно получить файл,
                        // который не сойдётся по хешу.
                        Serial.printf("Serial: приём прерван — %s\n", err);
                        g_receiver.abort();
                        break;
                    }
                    // Ответ на каждую порцию — это и есть управление потоком:
                    // скрипт шлёт следующую, только увидев «ok». Без него
                    // 256-байтный буфер UART терял бы байты на 3 МиБ.
                    Serial.printf("Serial: put ok %u/%u\n", static_cast<unsigned>(g_receiver.received()),
                        static_cast<unsigned>(g_receiver.total()));
                    break;
                }
                case serialcmd::Kind::PutEnd: {
                    char err[200];
                    const hw::PutResult r = g_receiver.end(err, sizeof(err));
                    if (r != hw::PutResult::Ok) {
                        Serial.printf("Serial: приём не удался — %s\n", err);
                        break;
                    }
                    // Файл лёг; заодно выбираем его как источник обновления,
                    // чтобы `screen ota` и `ota check` работали без лишней
                    // команды.
                    snprintf(g_ota_path, sizeof(g_ota_path), "%s", g_receiver.path());
                    Serial.printf("Serial: приём закончен — %s\n", err);
                    break;
                }
                case serialcmd::Kind::SttBegin: {
                    // Начать запись голосом: то же, что Ctrl+E. Экран должен
                    // быть чатом — запись пишется в поле ввода именно его, а
                    // второе нажатие на экране параметров не нашло бы, куда
                    // положить распознанное.
                    if (g_screen != Screen::Chat) switch_screen(Screen::Chat);
                    if (!g_chat_screen.begin_voice()) {
                        Serial.printf("Serial: запись не началась — %s\n", g_chat_screen.last_error());
                    } else {
                        Serial.println("Serial: пишу, \"stt end\" — остановить и распознать");
                    }
                    break;
                }
                case serialcmd::Kind::SttEnd: {
                    if (!g_chat_screen.recording()) {
                        Serial.println("Serial: запись не идёт");
                        break;
                    }
                    g_chat_screen.end_voice();
                    // Дальше запись либо ушла на распознавание, либо осталась
                    // здесь (тишина, слишком короткая) — решает экран, и
                    // выдавать «идёт распознавание» за факт нельзя: приёмка
                    // скриптом поверила бы строке.
                    if (g_chat_screen.transcribing()) {
                        Serial.println("Serial: запись остановлена, идёт распознавание");
                    } else {
                        Serial.printf("Serial: запись не отправлена — %s\n", g_chat_screen.last_error());
                    }
                    break;
                }
                case serialcmd::Kind::SayAnswer: {
                    if (g_screen != Screen::Chat) switch_screen(Screen::Chat);
                    if (!g_chat_screen.speak_answer()) {
                        Serial.printf("Serial: озвучка не началась — %s\n", g_chat_screen.last_error());
                    } else {
                        Serial.println("Serial: синтез ответа запущен");
                    }
                    break;
                }
                case serialcmd::Kind::SayText: {
                    if (g_screen != Screen::Chat) switch_screen(Screen::Chat);
                    if (!g_chat_screen.speak_text(text, text_len)) {
                        Serial.printf("Serial: озвучка не началась — %s\n", g_chat_screen.last_error());
                    } else {
                        Serial.printf("Serial: синтез %u байт текста\n", static_cast<unsigned>(text_len));
                    }
                    break;
                }
                case serialcmd::Kind::Halluc: {
                    // Чистка галлюцинаций на плате: печатаем вход и результат.
                    // Нужна потому, что нужную фразу (титры на тишине) нельзя
                    // гарантированно сказать в микрофон, а ветка чистки должна
                    // быть проверена не только на хосте.
                    static char buf[512];
                    const size_t cap = sizeof(buf) - 1;
                    const size_t n = text_len < cap ? text_len : cap;
                    memcpy(buf, text, n);
                    buf[n] = '\0';
                    // Половина кириллицы на границе обрезки — не наш случай
                    // (Serial шлёт целые строки), но отступить к началу
                    // символа всё равно дешевле, чем печатать мусор.
                    const size_t out_len = stthalluc::clean(buf, n);
                    Serial.printf("Serial: было %u байт: %s\n", static_cast<unsigned>(n), buf);
                    Serial.printf("Serial: стало %u байт", static_cast<unsigned>(out_len));
                    if (out_len == 0) Serial.print(" (только пометка из субтитров)");
                    Serial.println();
                    break;
                }
                case serialcmd::Kind::VoiceStatus: {
                    const settings::Config& c = g_settings.config();
                    Serial.printf("Serial: голос — распознавание %s, язык %s; синтез %s, голос %s; автоозвучка %s\n",
                        c.stt_model, c.stt_language[0] != '\0' ? c.stt_language : "(авто)", c.tts_model, c.tts_voice,
                        c.tts_enabled ? "вкл" : "выкл");
                    Serial.printf("Serial: ключ API %s, Wi-Fi %s, голосовая работа %s\n",
                        g_settings.secrets().api_key[0] != '\0' ? "задан" : "не задан",
                        g_wifi.connected() ? "есть" : "нет", g_chat_screen.voice_busy() ? "идёт" : "нет");
                    break;
                }
                case serialcmd::Kind::C6Status: {
                    // Ничего не меняет: только докладывает версии. Нужно
                    // приёмке — «обновилось ли» иначе видно лишь в журнале
                    // загрузки, который прокручивается.
                    hw::C6Updater::Version slave, host;
                    g_c6_updater.versions(slave, host);
                    Serial.printf("Serial: C6 %lu.%lu.%lu, хост %lu.%lu.%lu — %s\n", (unsigned long)slave.major,
                        (unsigned long)slave.minor, (unsigned long)slave.patch, (unsigned long)host.major,
                        (unsigned long)host.minor, (unsigned long)host.patch,
                        g_c6_updater.update_needed(slave, host) ? "версии расходятся" : "версии совпадают");
                    if (g_c6_updater.update_needed(slave, host)) {
                        Serial.println(
                            "Serial: расходятся по major.minor — нужен образ "
                            "https://espressif.github.io/arduino-esp32/hosted/esp32c6-v2.13.1.bin");
                    }
                    // Свободная внутренняя DMA-память — прямой признак того,
                    // что предвыделение приёмного буфера включилось: славе
                    // 2.13.1 сообщает хосту число TX-буферов, и хост забирает
                    // их из этой же кучи на старте (Р-083).
                    Serial.printf("Serial: внутренняя DMA-память свободна %u байт, минимум за сеанс %u\n",
                        static_cast<unsigned>(heap_caps_get_free_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_DMA)),
                        static_cast<unsigned>(heap_caps_get_minimum_free_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_DMA)));
                    break;
                }
                case serialcmd::Kind::C6Update: {
                    const serialcmd::C6Args args = serialcmd::parse_c6(line, len);
                    if (!args.valid || args.path == nullptr) {
                        Serial.println(serialcmd::c6_help_text());
                        break;
                    }
                    if (!args.confirmed) {
                        // Прошивка сопроцессора — операция, после которой
                        // Wi-Fi пропадает до перезагрузки, а при неудаче —
                        // до перепрошивки проводом. Случайно набранная строка
                        // этого делать не должна.
                        Serial.println("Serial: без \"yes\" не пишу — добавьте yes, если это тот образ");
                        break;
                    }
                    char c6_path[200];
                    if (args.path_len >= sizeof(c6_path)) {
                        Serial.println("Serial: путь слишком длинный");
                        break;
                    }
                    memcpy(c6_path, args.path, args.path_len);
                    c6_path[args.path_len] = '\0';
                    if (!g_wifi.connected()) {
                        // Wi-Fi нужен не для скачивания, а потому что по SDIO
                        // он и поднят: без него нет драйвера, которому отдаём
                        // образ.
                        Serial.println("Serial: Wi-Fi не подключён — C6 недоступен");
                        break;
                    }

                    Serial.printf("Serial: прошиваю C6 из %s\n", c6_path);
                    hw::C6Report report;
                    const bool ok = g_c6_updater.write(c6_path, c6_progress_to_serial, nullptr, report);
                    Serial.printf("Serial: C6 — %s (%u из %u байт, sha256 %.16s…)\n", report.text,
                        static_cast<unsigned>(report.written), static_cast<unsigned>(report.total), report.sha256);
                    if (ok) Serial.println("Serial: перезагрузите плату — версия C6 проверяется при старте");
                    break;
                }
                case serialcmd::Kind::Rm: {
                    const serialcmd::RmArgs args = serialcmd::parse_rm(line, len);
                    if (!args.valid || args.path == nullptr) {
                        Serial.println(serialcmd::rm_help_text());
                        break;
                    }
                    if (!args.confirmed) {
                        // Удаление необратимо: без карты в руках вернуть файл
                        // нечем. Случайно набранная строка этого делать не
                        // должна.
                        Serial.println("Serial: без \"yes\" не удаляю — добавьте yes, если это тот файл");
                        break;
                    }
                    char rm_path[200];
                    if (args.path_len >= sizeof(rm_path)) {
                        Serial.println("Serial: путь слишком длинный");
                        break;
                    }
                    memcpy(rm_path, args.path, args.path_len);
                    rm_path[args.path_len] = '\0';

                    // Путь — от корня карты, и наружу выходить некуда: `..`
                    // здесь означал бы файл вне карты, а `rm` подаётся рукой.
                    if (rm_path[0] != '/' || strstr(rm_path, "..") != nullptr) {
                        Serial.println("Serial: путь должен начинаться с / и не содержать ..");
                        break;
                    }

                    // Служебные файлы не удаляются НИКОГДА — даже с `yes`.
                    // «Введите yes» не защищает: человек может подтвердить не
                    // глядя, а цена — настройки или весь архив с тредами.
                    // Проверка в чистой функции: без учёта регистра (FAT32) и с
                    // границей сегмента, чтобы `/notes2` не попал под `/notes`.
                    if (serialcmd::rm_is_protected(rm_path)) {
                        Serial.printf("Serial: %s не удаляю — это настройки, архив или треды\n", rm_path);
                        break;
                    }

                    if (!SD_MMC.exists(rm_path)) {
                        Serial.printf("Serial: %s не найден\n", rm_path);
                        break;
                    }
                    if (!SD_MMC.remove(rm_path)) {
                        // Карта может быть только для чтения или занята: молчать
                        // об этом нельзя, иначе «удалил» окажется неправдой.
                        Serial.printf("Serial: %s удалить не удалось (карта?)\n", rm_path);
                        break;
                    }
                    Serial.printf("Serial: %s удалён\n", rm_path);

                    // Файл `.part` — огрызок прерванного приёма того же имени.
                    // Оставлять его после удаления цели незачем: следующий
                    // `put` всё равно начнёт заново.
                    char part[208];
                    if (snprintf(part, sizeof(part), "%s.part", rm_path) < static_cast<int>(sizeof(part)) &&
                        SD_MMC.exists(part)) {
                        SD_MMC.remove(part);
                        Serial.printf("Serial: %s удалён\n", part);
                    }
                    break;
                }
                case serialcmd::Kind::Key: {
                    // Синтетическое нажатие: собираем тот же KeyEvent, что отдал
                    // бы драйвер, и кладём в очередь, которую читает основной
                    // цикл клавиатуры. Зачем: Ctrl+E и Ctrl+P живут только в
                    // обработчике клавиш, и без этого их приёмка требовала бы
                    // человека у платы.
                    const serialcmd::KeyArgs k = serialcmd::parse_key(line, len);
                    if (!k.valid) {
                        Serial.println(serialcmd::key_help_text());
                        break;
                    }
                    hw::KeyEvent key;
                    if (k.text != nullptr) {
                        key.type = hw::KeyEvent::Type::Char;
                        memcpy(key.utf8, k.text, k.text_len);
                        key.utf8[k.text_len] = '\0';
                    } else {
                        key.type = hw::KeyEvent::Type::Special;
                        key.special = k.special;
                    }
                    key.ctrl = k.ctrl;
                    key.alt = k.alt;
                    key.shift = k.shift;
                    Serial.printf("Serial: нажатие %s%s%s%s\n", k.ctrl ? "Ctrl+" : "", k.alt ? "Alt+" : "",
                        k.shift ? "Shift+" : "",
                        k.text != nullptr ? key.utf8 : (k.special == keymap::Special::Escape ? "Esc" : "спец"));
                    g_synth_key = key;
                    g_synth_key_pending = true;
                    break;
                }
                case serialcmd::Kind::Soft: {
                    // Экранная клавиатура: состояние, режим и нажатия.
                    // `ui::` не собирается в env:native, поэтому единственный
                    // способ проверить панель скриптом — эта ветвь. Все
                    // подкоманды, кроме `soft` и режимов, идут через настоящий
                    // `onTouch` с центром клавиши: проверяется попадание
                    // пальцем, а не копия правил.
                    const serialcmd::SoftArgs a = serialcmd::parse_soft(line, len);
                    if (!a.valid) {
                        Serial.println(serialcmd::soft_help_text());
                        break;
                    }
                    ui::SoftKeyboard& k = ui::soft_keyboard();
                    const int h = M5.Display.height();
                    const auto report = []() { report_soft_state(); };

                    if (a.step == serialcmd::SoftArgs::Step::State) {
                        report();
                        break;
                    }
                    if (a.step == serialcmd::SoftArgs::Step::UiOn || a.step == serialcmd::SoftArgs::Step::UiOff ||
                        a.step == serialcmd::SoftArgs::Step::UiAuto) {
                        // Подмена наличия A164: включить панель на столе, где
                        // клавиатура стоит. Настоящее состояние помнит
                        // g_kbd_ok, поэтому `auto` возвращает его честно.
                        const bool present = a.step == serialcmd::SoftArgs::Step::UiOn
                                                 ? false
                                                 : (a.step == serialcmd::SoftArgs::Step::UiOff ? true : g_kbd_ok);
                        ui::soft_ui_set_keyboard_present(present);
                        // Экран посчитан под прежнюю высоту: сначала даём панели
                        // встать, потом перерисовываем его целиком.
                        g_soft_mode_drawn = ui::SoftMode::Hidden;
                        force_redraw_screen();
                        draw_soft_panel();
                        Serial.printf("Serial: панель %s (A164 %s)\n", ui::soft_ui_enabled() ? "включена" : "выключена",
                            present ? "есть" : "нет");
                        report();
                        break;
                    }
                    if (a.step == serialcmd::SoftArgs::Step::Pixels) {
                        // Считаем непустые пиксели в области панели: так
                        // проверяется, что она НАРИСОВАНА, а не только что
                        // реагирует на нажатия. Читаем полосами по строке:
                        // readRect на весь экран занял бы 1.8 МБ.
                        const int hpx = M5.Display.height();
                        const int top_y = k.top(hpx);
                        const int hgt = k.visible() ? (k.mode() == ui::SoftMode::Full ? ui::SoftKeyboard::kHeight
                                                                                      : ui::SoftKeyboard::kBarH)
                                                    : 0;
                        int nonblack = 0;
                        if (hgt > 0) {
                            static uint16_t row_buf[1280];
                            for (int y = top_y; y < top_y + hgt && y < hpx; ++y) {
                                M5.Display.readRect(0, y, M5.Display.width(), 1, row_buf);
                                for (int x = 0; x < M5.Display.width(); ++x) {
                                    if (row_buf[x] != 0) ++nonblack;
                                }
                            }
                        }
                        Serial.printf("Serial: пикселей панели %d из %d (верх %d, высота %d)\n", nonblack,
                            M5.Display.width() * hgt, top_y, hgt);
                        break;
                    }

                    if (a.step == serialcmd::SoftArgs::Step::Mode) {
                        int tx = 0, ty = 0;
                        if (!k.mode_center(h, tx, ty)) {
                            Serial.println(
                                "Serial: переключателя режима нет (панель скрыта или экран только для чтения)");
                            break;
                        }
                        hw::KeyEvent kev;
                        const ui::TouchResult r = k.onTouch(tx, ty, h, kev);
                        Serial.printf("Serial: переключатель (%d, %d) — %s\n", tx, ty,
                            k.mode() == ui::SoftMode::Full ? "буквы" : "полоса");
                        (void)r;
                        draw_soft_panel();
                        report();
                        break;
                    }

                    if (a.step == serialcmd::SoftArgs::Step::Bar) {
                        k.show_bar();
                        draw_soft_panel();
                        report();
                        break;
                    }
                    if (a.step == serialcmd::SoftArgs::Step::Full) {
                        k.show_full();
                        draw_soft_panel();
                        report();
                        break;
                    }

                    // Дальше — нажатия. Общий путь: точка → onTouch → очередь
                    // событий, то есть ровно то, что делает палец.
                    int tx = 0;
                    int ty = 0;
                    bool found = false;
                    if (a.step == serialcmd::SoftArgs::Step::Tap) {
                        tx = a.x;
                        ty = a.y;
                        found = true;
                    } else if (a.step == serialcmd::SoftArgs::Step::Press) {
                        char label[32];
                        const size_t n = a.label_len < sizeof(label) - 1 ? a.label_len : sizeof(label) - 1;
                        memcpy(label, a.label, n);
                        label[n] = '\0';
                        found = k.key_center(label, h, tx, ty);
                        if (!found) Serial.printf("Serial: клавиши «%s» на панели нет\n", label);
                    } else if (a.step == serialcmd::SoftArgs::Step::Action) {
                        found = k.action_center(static_cast<uint8_t>(a.index), h, tx, ty);
                        if (!found)
                            Serial.printf(
                                "Serial: кнопки %d нет — их %u\n", a.index, static_cast<unsigned>(k.action_count()));
                    } else if (a.step == serialcmd::SoftArgs::Step::Arrow) {
                        found = k.arrow_center(static_cast<uint8_t>(a.arrow), h, tx, ty);
                    }
                    if (!found) break;

                    hw::KeyEvent kev;
                    const ui::TouchResult r = k.onTouch(tx, ty, h, kev);
                    if (r == ui::TouchResult::Event) {
                        g_soft_key = kev;
                        g_soft_key_pending = true;
                        g_soft_key_report = true;
                        Serial.printf("Serial: панель нажата (%d, %d) — событие отдано\n", tx, ty);
                    } else {
                        Serial.printf("Serial: панель нажата (%d, %d) — %s\n", tx, ty,
                            r == ui::TouchResult::Consumed ? "поглощено" : "мимо панели");
                    }
                    draw_soft_panel();
                    break;
                }
                case serialcmd::Kind::Battery: {
                    // Подмена процента заряда: проверка порогов разряда и
                    // правила отказа от записи без часов разрядки АКБ.
                    const serialcmd::BattArgs args = serialcmd::parse_batt(line, len);
                    if (!args.valid) {
                        Serial.println(serialcmd::batt_help_text());
                        break;
                    }
                    set_battery_override(args.auto_restore ? -1 : args.percent);
                    // Пересчитываем состояние сразу, не дожидаясь секунды:
                    // иначе команда «не сработала» — эффект виден только в
                    // следующем кадре, а скрипт уже читает журнал.
                    g_power_at_ms = 0;
                    update_power();
                    update_power_guard(true);
                    Serial.printf("Serial: заряд %d %%, пороги %u/%u/%u\n", g_power.level,
                        static_cast<unsigned>(g_settings.config().battery_warn_percent),
                        static_cast<unsigned>(g_settings.config().battery_critical_percent),
                        static_cast<unsigned>(g_settings.config().battery_shutdown_percent));
                    break;
                }
                case serialcmd::Kind::OtaReleases: {
                    // Список открывается на экране и печатается в Serial:
                    // приёмка идёт скриптом, и «список есть» должно быть видно
                    // в логе, а не только на панели.
                    if (g_screen != Screen::Ota) {
                        g_ota_return = g_screen;
                        switch_screen(Screen::Ota);
                    }
                    // Вход на экран поставил флаг «прочитать в кадре» — снимаем
                    // его: читаем прямо сейчас, и второй такой же запрос съел бы
                    // лимит GitHub впустую (и удвоил бы лог приёмки).
                    g_releases_wanted = false;
                    load_releases();
                    break;
                }

                case serialcmd::Kind::OtaGh: {
                    char gh_line[160] = {};
                    if (len >= sizeof(gh_line)) {
                        Serial.println("Serial: команда слишком длинная");
                        break;
                    }
                    memcpy(gh_line, line, len);
                    gh_line[len] = '\0';

                    const serialcmd::OtaArgs a = serialcmd::parse_ota(gh_line, len);
                    if (!a.valid || !a.github || a.path == nullptr) {
                        Serial.println("Serial: формат: ota gh <тег> yes");
                        break;
                    }
                    if (!a.confirmed) {
                        Serial.println("Serial: запись не начата — повторите с подтверждением: ota gh <тег> yes");
                        break;
                    }

                    if (g_screen != Screen::Ota) {
                        g_ota_return = g_screen;
                        switch_screen(Screen::Ota);
                    }

                    // Список нужен, чтобы найти адрес и хеш по тегу: сам тег
                    // не говорит, где лежит файл и какой у него SHA-256.
                    if (!g_releases_loaded) {
                        g_releases_wanted = false;
                        load_releases();
                    }

                    size_t found = g_releases.count;
                    for (size_t i = 0; i < g_releases.count; ++i) {
                        if (g_releases.items[i].tag[0] != '\0' &&
                            strncmp(g_releases.items[i].tag, a.path, a.path_len) == 0 &&
                            g_releases.items[i].tag[a.path_len] == '\0') {
                            found = i;
                            break;
                        }
                    }
                    if (found >= g_releases.count) {
                        // Тег мог быть отброшен как непригодный — тогда «не
                        // найден» соврёт: он найден, просто записать нельзя.
                        if (g_releases.latest_tag[0] != '\0' && strlen(g_releases.latest_tag) == a.path_len &&
                            strncmp(g_releases.latest_tag, a.path, a.path_len) == 0) {
                            Serial.printf(
                                "Serial: %s записать нельзя — %s\n", g_releases.latest_tag, g_releases.latest_reason);
                        } else {
                            Serial.printf(
                                "Serial: релиз «%.*s» в списке не найден\n", static_cast<int>(a.path_len), a.path);
                        }
                        break;
                    }

                    ui::OtaScreen::View v = g_ota_screen.view();
                    v.tab = ui::OtaScreen::Tab::Github;
                    v.releases = &g_releases;
                    v.selected = found;
                    v.scroll = found >= v.visible_rows ? found - v.visible_rows + 1 : 0;
                    g_ota_screen.set_view(v);
                    download_selected_release();
                    break;
                }

                case serialcmd::Kind::OtaStatus: {
                    // Ничего не меняет: только докладывает. Нужен, чтобы
                    // приёмочный скрипт мог спросить «что известно», не заходя
                    // на экран.
                    Serial.printf("Serial: ota — файл %s\n", g_ota_path);
                    Serial.printf(
                        "Serial: установлена v%s, слот для записи: %s\n", APP_VERSION, build_ota_view().target);
                    if (g_ota_confirm_at_ms != 0) {
                        Serial.println("Serial: прошивка ждёт подтверждения");
                    } else if (g_ota_confirm_done) {
                        Serial.println("Serial: прошивка подтверждена");
                    }
                    break;
                }
                case serialcmd::Kind::OtaCheck:
                case serialcmd::Kind::OtaStart: {
                    char ota_line[256];
                    if (len >= sizeof(ota_line)) {
                        Serial.println("Serial: команда ota слишком длинная");
                        break;
                    }
                    memcpy(ota_line, line, len);
                    ota_line[len] = '\0';

                    const serialcmd::OtaArgs args = serialcmd::parse_ota(ota_line, len);
                    if (!args.valid || args.path == nullptr) {
                        Serial.printf("Serial: %s\n", serialcmd::help_text());
                        break;
                    }
                    if (args.start && !args.confirmed) {
                        // Второе подтверждение обязательно: обновление с
                        // неверным образом оставляет плату без экрана, и
                        // случайно набранная строка не должна этого делать.
                        Serial.println("Serial: запись не начата — повторите с подтверждением: ota start <файл> yes");
                        break;
                    }

                    // Запоминаем выбор: экран обновления покажет его же, и
                    // `screen ota` после команды не выглядит пустым.
                    if (args.path_len >= sizeof(g_ota_path)) {
                        Serial.println("Serial: путь слишком длинный");
                        break;
                    }
                    memcpy(g_ota_path, args.path, args.path_len);
                    g_ota_path[args.path_len] = '\0';

                    // Дальше — обычный путь экрана: одна реализация проверки и
                    // записи, чтобы поведение по Serial и по Ctrl+U не
                    // разошлось. Если экран не открыт, всё равно открываем:
                    // иначе прогресс и вердикт некуда показать.
                    if (g_screen != Screen::Ota) {
                        g_ota_return = g_screen;
                        switch_screen(Screen::Ota);
                    }
                    g_ota_screen.set_view(build_ota_view());
                    g_ota_screen.invalidate();

                    // `ota start` сначала проверяет образ, и только принятый
                    // пишет. Так же ведёт себя экран: запись без вердикта
                    // запрещена. Иначе команда `ota start /мусор yes` стирала
                    // бы слот ради файла, который проверка отвергла бы за
                    // миллисекунду.
                    g_ota_verdict_ok = false;
                    handle_ota_request(ui::OtaScreen::Request::Check);

                    if (!args.start) break;
                    if (!g_ota_verdict_ok) {
                        Serial.println("Serial: запись не начата — образ не прошёл проверку");
                        break;
                    }
                    handle_ota_request(ui::OtaScreen::Request::Write);
                    break;
                }
                case serialcmd::Kind::Unknown: Serial.println(serialcmd::help_text()); break;
                case serialcmd::Kind::None: break;
                }
            }
            len = 0;
            overflow = false;
            continue;
        }

        if (len + 1 >= sizeof(line)) {
            overflow = true;
            continue;
        }
        line[len++] = static_cast<char>(ch);
    }
}

void loop()
{
    M5.update();

    poll_serial_command();

    // --- Подтверждение прошивки после OTA (Р-054) ---------------------------
    // Подтверждаем, когда экран прожил N секунд: это и есть признак живой
    // прошивки, а не «загрузилось и повисло». Сеть и API в проверку не входят
    // намеренно — исправная прошивка может оказаться без сети, и откат
    // сработал бы на хорошей версии.
    if (g_ota_confirm_at_ms != 0 && !g_ota_confirm_done && static_cast<long>(millis() - g_ota_confirm_at_ms) >= 0) {
        g_ota_confirm_done = true;
        g_ota_confirm_at_ms = 0;
#if defined(TAB5_NO_CONFIRM)
        // Сборка для С11 части 2: образ стартует и НЕ подтверждается сам.
        // Без этого откат не наступает никогда, и главное обещание этапа
        // осталось бы непроверенным. В `env:tab5` этого кода нет вовсе.
        Serial.println("OTA: [tab5_noconfirm] подтверждение отключено — ждём отката");
#else
        g_ota_verify.confirm();
        if (g_ota_verify.confirmed()) {
            Serial.println("OTA: прошивка подтверждена");
        } else {
            // Не подтвердили: счётчик в RTC останется, и после перезагрузки
            // плата попробует откатиться. Это лучше, чем сделать вид, что всё
            // хорошо, — но в журнал надо сказать прямо.
            Serial.println("OTA: подтвердить не удалось, после перезагрузки будет откат");
        }
#endif
    }

    // --- Подсветка ----------------------------------------------------------
    // До всего остального: экран мог погаснуть по таймауту, и первое нажатие
    // должно разбудить его, а не потеряться.
    update_backlight();

    // --- Клавиатура ---------------------------------------------------------
    hw::KeyEvent ev;
    bool last_changed = false;

    // Источник события — клавиатура или очередь синтетических нажатий из
    // Serial (`key …`). Обе ветки идут в одну и ту же маршрутизацию ниже:
    // синтетическая клавиша проверяет настоящий `onKey`, а не его копию.
    while (true) {
        bool ev_from_soft = false;
        if (g_synth_key_pending) {
            g_synth_key_pending = false;
            ev = g_synth_key;
        } else if (g_soft_key_pending) {
            // Экранная клавиатура: событие собрано тапом и разбирается тем же
            // кодом, что и настоящая клавиша. Иначе экранные кнопки
            // «Сохранить»/«Голос» пришлось бы обрабатывать отдельной ветвью, и
            // она разошлась бы с клавиатурной при первой правке.
            g_soft_key_pending = false;
            ev = g_soft_key;
            ev_from_soft = true;
        } else if (!g_keyboard.poll(ev)) {
            break;
        }
        // Любая клавиша — активность человека: экран просыпается, таймаут
        // бездействия начинается заново. Ставится до разбора события, потому
        // что «проснуться» должно и от клавиши, которую экран не обработает.
        mark_activity_from_key();

        // Переключение раскладки обрабатывается на любом экране: драйвер уже
        // сменил её внутри poll(), а здесь мы её запоминаем. Раньше это делал
        // только диагностический экран, и из чата раскладка переключалась, но
        // в config.json не сохранялась — после перезагрузки возвращалась
        // латиница, хотя выбор пользователя должен жить дольше сеанса.
        if (ev.special == keymap::Special::LayoutToggle) {
            char err[96];
            // Язык клавиш — общий для A164 и экранной панели. Экранная
            // переключила язык у себя внутри onTouch и прислала это событие;
            // драйвер A164 при этом не трогался, поэтому раскладку берём у неё,
            // а не у `g_keyboard` (там осталась прежняя).
            if (ev_from_soft) g_keyboard.setLayout(ui::soft_keyboard().layout());
            const bool russian = g_keyboard.layout() == keymap::Layout::Russian;
            // У экранной панели язык мог остаться прежним (событие пришло от
            // A164) — подтягиваем его тоже, иначе следующие буквы были бы из
            // чужой раскладки.
            ui::soft_keyboard().set_layout(g_keyboard.layout());
            g_settings.set_layout_russian(russian, err, sizeof(err));

            // Экран параметров держит черновик: без синхронизации Ctrl+S
            // вернул бы прежнюю раскладку, и только что сделанное
            // переключение пропало бы молча.
            if (g_screen == Screen::DeviceSettings) g_device_screen.sync_layout(russian);

            if (g_screen == Screen::Diagnostic) {
                g_seen[ev.row * keymap::kCols + ev.col] = true;
                drawCell(ev.row, ev.col, true);
                snprintf(g_last_text, sizeof(g_last_text), "Последняя: раскладка → %s", layoutName());
                // Метку пишем после переключения: драйвер уже сменил раскладку,
                // поэтому здесь верное значение, а не прежнее. Позицию указываем,
                // чтобы check_keylog.py засчитал клавишу как нажатую — это
                // Ctrl+Space, то есть физически Space.
                logLine("r%u c%u → Ctrl+Space, раскладка %s", ev.row, ev.col, layoutName());
                last_changed = true;
            }
            continue;
        }

        // Общие команды проверяются до маршрутизации: они работают на любом
        // экране. Ctrl+W — Wi-Fi, Ctrl+A — настройки API, Ctrl+D — диагностика.
        if (ev.ctrl && ev.type == hw::KeyEvent::Type::Char) {
            // Из редактора заметки уходить глобальными командами нельзя, пока
            // есть несохранённый текст: уход молча выбросил бы правку (onExit
            // её забывает), а пользователь ждал переключения экрана, а не
            // потери работы. Esc в редакторе спрашивает подтверждение — он и
            // остаётся способом выйти.
            //
            // Блокируются только команды СМЕНЫ ЭКРАНА. Проверять здесь любой
            // Ctrl нельзя: сюда же приходят Ctrl+S и Ctrl+Z, и редактор не
            // увидел бы их вовсе — сохранить заметку стало бы невозможно.
            const bool nav = strcmp(ev.utf8, "w") == 0 || strcmp(ev.utf8, "ц") == 0 || strcmp(ev.utf8, "a") == 0 ||
                             strcmp(ev.utf8, "ф") == 0 || strcmp(ev.utf8, "t") == 0 || strcmp(ev.utf8, "е") == 0 ||
                             strcmp(ev.utf8, "o") == 0 || strcmp(ev.utf8, "щ") == 0 || strcmp(ev.utf8, "d") == 0 ||
                             strcmp(ev.utf8, "в") == 0 || strcmp(ev.utf8, "m") == 0 || strcmp(ev.utf8, "ь") == 0 ||
                             strcmp(ev.utf8, "i") == 0 || strcmp(ev.utf8, "ш") == 0 || strcmp(ev.utf8, "g") == 0 ||
                             strcmp(ev.utf8, "п") == 0 || strcmp(ev.utf8, "u") == 0 || strcmp(ev.utf8, "г") == 0 ||
                             strcmp(ev.utf8, "b") == 0 || strcmp(ev.utf8, "и") == 0;
            if (nav && g_screen == Screen::Notes && g_notes_screen.has_unsaved_edits()) {
                g_notes_screen.notice("Есть несохранённые правки — Ctrl+S сохранить · Esc выйти");
                continue;
            }

            if (strcmp(ev.utf8, "w") == 0 || strcmp(ev.utf8, "ц") == 0) {
                switch_screen(g_screen == Screen::Wifi ? Screen::Chat : Screen::Wifi);
                continue;
            }
            if (strcmp(ev.utf8, "a") == 0 || strcmp(ev.utf8, "ф") == 0) {
                switch_screen(g_screen == Screen::ApiSettings ? Screen::Chat : Screen::ApiSettings);
                continue;
            }
            // Ctrl+T — список тредов. «е» — та же клавиша в ЙЦУКЕН.
            if (strcmp(ev.utf8, "t") == 0 || strcmp(ev.utf8, "е") == 0) {
                switch_screen(g_screen == Screen::Threads ? Screen::Chat : Screen::Threads);
                continue;
            }
            // Ctrl+O — архив документов. «щ» — та же клавиша в ЙЦУКЕН.
            if (strcmp(ev.utf8, "o") == 0 || strcmp(ev.utf8, "щ") == 0) {
                switch_screen(g_screen == Screen::Notes ? Screen::Chat : Screen::Notes);
                continue;
            }
            if (strcmp(ev.utf8, "d") == 0 || strcmp(ev.utf8, "в") == 0) {
                switch_screen(g_screen == Screen::Diagnostic ? Screen::Chat : Screen::Diagnostic);
                continue;
            }
            // Ctrl+B — напоминания. «и» — та же клавиша в ЙЦУКЕН. «B» от bell:
            // напоминание и есть звонок, только беззвучный.
            //
            // Клавиша глобальная, как Ctrl+T и Ctrl+O: список нужен и из чата,
            // и из архива, а искать её в меню каждый раз — дольше, чем нажать.
            if (strcmp(ev.utf8, "b") == 0 || strcmp(ev.utf8, "и") == 0) {
                switch_screen(g_screen == Screen::Reminders ? Screen::Chat : Screen::Reminders);
                continue;
            }
            // Ctrl+G — параметры устройства (Р-049). «п» — та же клавиша в
            // ЙЦУКЕН. Отдельный экран, а не поля в Ctrl+A: там семь строк про
            // модель и ключ, и яркость среди них искали бы глазами.
            if (strcmp(ev.utf8, "g") == 0 || strcmp(ev.utf8, "п") == 0) {
                switch_screen(g_screen == Screen::DeviceSettings ? Screen::Chat : Screen::DeviceSettings);
                continue;
            }
            // Ctrl+I — «О программе». «ш» — та же клавиша в ЙЦУКЕН.
            if (strcmp(ev.utf8, "i") == 0 || strcmp(ev.utf8, "ш") == 0) {
                if (g_screen == Screen::About) {
                    switch_screen(g_about_return);
                } else {
                    // Как у меню: запоминаем, откуда пришли, чтобы Esc вернул
                    // туда же, а не всегда в чат.
                    g_about_return = g_screen;
                    switch_screen(Screen::About);
                }
                continue;
            }
            // Ctrl+U — обновление прошивки. «г» — та же клавиша в ЙЦУКЕН.
            // «U» от Update, и с Ctrl+G («п», параметры) не путается: в момент
            // нажатия раскладка одна.
            if (strcmp(ev.utf8, "u") == 0 || strcmp(ev.utf8, "г") == 0) {
                if (g_screen == Screen::Ota) {
                    switch_screen(g_ota_return);
                } else {
                    g_ota_return = g_screen;
                    switch_screen(Screen::Ota);
                }
                continue;
            }
            // Ctrl+M — меню и справка. «ь» — та же клавиша в ЙЦУКЕН.
            //
            // Меню помнит, откуда его открыли: Esc возвращает туда. Уходить
            // всегда в чат значило бы, что из архива после справки документ
            // приходится открывать заново.
            if (strcmp(ev.utf8, "m") == 0 || strcmp(ev.utf8, "ь") == 0) {
                if (g_screen == Screen::Help) {
                    switch_screen(g_help_return);
                } else {
                    // Из диагностики тоже: меню — отдельный экран, проверке
                    // железа оно не мешает, а вернёт обратно туда же.
                    g_help_return = g_screen;
                    switch_screen(Screen::Help);
                }
                continue;
            }
        }

        // Меню обрабатывает клавиши само: стрелки, Enter и Esc. Ctrl+M разобран
        // выше — в списке глобальных команд, потому что он и открывает меню.
        if (g_screen == Screen::Help) {
            if (g_help_screen.onKey(ev)) switch_screen(g_help_return);
            continue;
        }

        // «О программе» — только чтение: Esc закрывает, остальное не имеет
        // смысла. Возврат туда, откуда пришли (в меню после пункта Ctrl+M или
        // в рабочий экран после Ctrl+I).
        if (g_screen == Screen::About) {
            if (g_about_screen.onKey(ev)) switch_screen(g_about_return);
            continue;
        }

        // Экран обновления: сам решает, что можно нажимать в текущей фазе, а
        // выполняет просьбу main — у экрана нет ни SD, ни сети, ни флеша.
        if (g_screen == Screen::Ota) {
            handle_ota_request(g_ota_screen.onKey(ev));
            continue;
        }

        // Экраны со своим состоянием обрабатывают события сами, включая Esc.
        if (g_screen == Screen::Chat) {
            if (g_chat_screen.onKey(ev)) switch_screen(Screen::Diagnostic);
            continue;
        }
        if (g_screen == Screen::Wifi) {
            if (g_wifi_screen.onKey(ev)) switch_screen(Screen::Chat);
            continue;
        }
        if (g_screen == Screen::ApiSettings) {
            if (g_api_screen.onKey(ev)) switch_screen(Screen::Chat);
            continue;
        }
        if (g_screen == Screen::DeviceSettings) {
            // Экран правит черновик, а применяет его main: яркость живёт в
            // подсветке, раскладка — в клавиатуре, таймзона — в часах.
            const bool want_close = g_device_screen.onKey(ev);
            if (g_device_screen.take_applied()) apply_device_settings();
            if (want_close) switch_screen(Screen::Chat);
            continue;
        }
        if (g_screen == Screen::Threads) {
            // onKey() не закрывает экран сам: Enter и повторный тап оставляют
            // запрос на открытие треда, а открытие делает main — только он
            // знает, что за ним следует переход в чат.
            g_threads_screen.set_chat_busy(g_chat_screen.busy());
            const bool want_close = g_threads_screen.onKey(ev);
            sync_after_thread_delete();
            if (g_threads_screen.take_new_request()) {
                // Новый тред создаётся только на простое: если ответ ещё идёт,
                // он писался бы в чужой файл. Сообщаем причину и остаёмся в
                // списке, а не уводим в чат с пустым результатом.
                if (g_chat_screen.busy()) {
                    g_threads_screen.notice("Дождитесь ответа или нажмите Esc");
                    continue;
                }
                g_chat_screen.new_thread();
                switch_screen(Screen::Chat);
                g_chat_screen.draw();
                continue;
            }
            if (open_thread_from_list()) continue;
            if (want_close) switch_screen(Screen::Chat);
            continue;
        }
        if (g_screen == Screen::Notes) {
            // Экран правит документ сам, но не переключает себя: Esc в списке
            // означает «в чат», и это решает main.
            const bool want_close = g_notes_screen.onKey(ev);
            if (want_close) switch_screen(Screen::Chat);
            continue;
        }
        if (g_screen == Screen::Reminders) {
            if (g_reminders_screen.onKey(ev)) switch_screen(Screen::Chat);
            continue;
        }

        // Ctrl+L - сбросить покрытие, чтобы пройти заново (диагностика).
        if (ev.ctrl && ev.type == hw::KeyEvent::Type::Char && strcmp(ev.utf8, "l") == 0) {
            memset(g_seen, 0, sizeof(g_seen));
            drawGrid();
            drawCoverage();
            drawMissed();
            continue;
        }

        if (ev.row >= keymap::kRows || ev.col >= keymap::kCols) continue;

        g_seen[ev.row * keymap::kCols + ev.col] = true;
        drawCell(ev.row, ev.col, true);

        if (ev.type == hw::KeyEvent::Type::Char) {
            snprintf(g_last_text, sizeof(g_last_text), "Последняя: r%u c%u → \"%s\"%s%s", ev.row, ev.col, ev.utf8,
                ev.ctrl ? " Ctrl" : "", ev.shift ? " Shift" : "");
            // Раскладку пишем в каждую строку: иначе по логу не понять, какая
            // таблица проверялась в этот момент.
            logLine("r%u c%u → \"%s\"%s%s [%s]", ev.row, ev.col, ev.utf8, ev.ctrl ? " Ctrl" : "",
                ev.shift ? " Shift" : "", layoutName());
        } else {
            snprintf(g_last_text, sizeof(g_last_text), "Последняя: r%u c%u → спец #%u%s%s", ev.row, ev.col,
                (unsigned)ev.special, ev.ctrl ? " Ctrl" : "", ev.shift ? " Shift" : "");
            logLine("r%u c%u → спец #%u%s%s [%s]", ev.row, ev.col, (unsigned)ev.special, ev.ctrl ? " Ctrl" : "",
                ev.shift ? " Shift" : "", layoutName());
        }
        last_changed = true;
    }

    // Отчёт для `soft press`/`soft action` по Serial: событие разобрано выше,
    // и только теперь в поле ввода настоящий результат нажатия.
    if (g_soft_key_report) {
        g_soft_key_report = false;
        report_soft_state();
    }

    // --- Периодика экранов ---------------------------------------------------
    // tick() вызывается на любом экране: автоподключение к сохранённой сети
    // начинается ещё в setup(), а запрос к модели не должен замирать при
    // переключении экрана.
    g_wifi.tick();
    g_wifi_screen.tick();
    g_chat_screen.tick();
    g_api_screen.tick();
    g_device_screen.tick();
    g_reminders_screen.tick();
    hw::clock_sync::tick(g_wifi.connected());
    update_power();
    update_power_guard();
    update_tray();
    update_about();
    update_leds();

    const auto& td = M5.Touch.getDetail();

    // Тап — тоже активность. Отдельно от клавиш: сенсор есть у всех экранов, и
    // человек может разбудить устройство, не трогая клавиатуру.
    static bool swallow_release = false;
    if (td.wasPressed()) {
        // Тап, которым только что разбудили экран, экрану не отдаём: человек
        // ткнул в темноту, чтобы посмотреть, а не чтобы нажать невидимую
        // кнопку. Отпускание случится в следующем кадре, поэтому запоминаем.
        swallow_release = mark_activity_from_touch();
    }
    if (td.wasReleased() && swallow_release) {
        swallow_release = false;
        draw_soft_panel();
        delay(10);
        return;
    }

    // --- Тап по экранной клавиатуре ------------------------------------------
    // Проверяется ДО трея и ДО экранов: панель лежит поверх рабочей области, и
    // тап по ней экран обрабатывать не должен. Событие, если оно есть, кладётся
    // в очередь — его разберёт тот же код цикла, что и настоящую клавишу.
    if (td.wasReleased() && ui::soft_keyboard().visible()) {
        hw::KeyEvent kev;
        const ui::TouchResult r = ui::soft_keyboard().onTouch(td.x, td.y, M5.Display.height(), kev);
        if (r == ui::TouchResult::Event) {
            g_soft_key = kev;
            g_soft_key_pending = true;
            mark_activity_from_key();
        }
        if (r != ui::TouchResult::None) {
            draw_soft_panel();
            delay(10);
            return;
        }
    }

    // --- Тап по трею ---------------------------------------------------------
    // Проверяется ДО маршрутизации по экранам: трей есть на всех, и его
    // области не совпадают с рабочими областями экранов (шапка у всех
    // неинтерактивна). Как в macOS: значок сети ведёт к настройкам сети,
    // значок батареи — к диагностике питания.
    //
    // Блокировка несохранённых правок действует и здесь: тап по трею — такая
    // же смена экрана, как Ctrl+W, и молча выбросить правку он не должен.
    if (td.wasReleased()) {
        const ui::Rect wifi_r = ui::wifi_rect(M5.Display.width());
        const ui::Rect batt_r = ui::battery_rect(M5.Display.width());
        const bool nav_blocked = g_screen == Screen::Notes && g_notes_screen.has_unsaved_edits();

        if (wifi_r.contains(td.x, td.y)) {
            if (nav_blocked) {
                g_notes_screen.notice("Есть несохранённые правки — Ctrl+S сохранить · Esc выйти");
            } else {
                switch_screen(g_screen == Screen::Wifi ? Screen::Chat : Screen::Wifi);
            }
            draw_soft_panel();
            delay(10);
            return;
        }

        if (batt_r.contains(td.x, td.y)) {
            if (nav_blocked) {
                g_notes_screen.notice("Есть несохранённые правки — Ctrl+S сохранить · Esc выйти");
            } else {
                switch_screen(g_screen == Screen::Diagnostic ? Screen::Chat : Screen::Diagnostic);
            }
            draw_soft_panel();
            delay(10);
            return;
        }
    }

    if (g_screen == Screen::Chat) {
        if (td.wasReleased()) g_chat_screen.onTouch(td.x, td.y);
        if (g_chat_screen.dirty()) g_chat_screen.draw();

        draw_soft_panel();
        delay(10);
        return;
    }

    if (g_screen == Screen::Wifi) {
        if (td.wasReleased()) g_wifi_screen.onTouch(td.x, td.y);
        if (g_wifi_screen.dirty()) g_wifi_screen.draw();
        draw_soft_panel();
        delay(10);
        return;
    }

    if (g_screen == Screen::ApiSettings) {
        if (td.wasReleased()) g_api_screen.onTouch(td.x, td.y);
        if (g_api_screen.dirty()) g_api_screen.draw();
        draw_soft_panel();
        delay(10);
        return;
    }

    if (g_screen == Screen::DeviceSettings) {
        if (td.wasReleased()) g_device_screen.onTouch(td.x, td.y);
        if (g_device_screen.take_applied()) apply_device_settings();
        if (g_device_screen.dirty()) g_device_screen.draw();
        draw_soft_panel();
        delay(10);
        return;
    }

    if (g_screen == Screen::Threads) {
        g_threads_screen.set_chat_busy(g_chat_screen.busy());
        if (td.wasReleased()) g_threads_screen.onTouch(td.x, td.y);
        open_thread_from_list();
        if (g_threads_screen.dirty()) g_threads_screen.draw();
        draw_soft_panel();
        delay(10);
        return;
    }

    if (g_screen == Screen::Notes) {
        g_notes_screen.tick();
        if (td.wasReleased()) g_notes_screen.onTouch(td.x, td.y);
        if (g_notes_screen.dirty()) g_notes_screen.draw();
        draw_soft_panel();
        delay(10);
        return;
    }

    if (g_screen == Screen::Reminders) {
        g_reminders_screen.tick();
        if (td.wasReleased()) g_reminders_screen.onTouch(td.x, td.y);
        if (g_reminders_screen.dirty()) g_reminders_screen.draw();
        draw_soft_panel();
        delay(10);
        return;
    }

    if (g_screen == Screen::About) {
        // На экране нет кнопок: касание работает только как «назад» по нижней
        // полосе, а всё остальное проглатывается. Возврат — туда, откуда
        // открыли: из меню — в меню (как у остальных пунктов Ctrl+M), по
        // Ctrl+I — в рабочий экран.
        if (td.wasReleased() && g_about_screen.onTouch(td.x, td.y)) switch_screen(g_about_return);
        if (g_about_screen.dirty()) g_about_screen.draw();

        draw_soft_panel();
        delay(10);
        return;
    }

    if (g_screen == Screen::Ota) {
        // На экране нет кнопок: тап по нижней полосе — «назад», остальное
        // проглатывается. Обновление не то действие, которое делают пальцем
        // мимоходом.
        if (td.wasReleased()) handle_ota_request(g_ota_screen.onTouch(td.x, td.y));
        if (g_ota_screen.dirty()) g_ota_screen.draw();

        // Список релизов читается здесь, а не в `switch_screen`: сеть занимает
        // секунды, и переход на экран не должен на них останавливаться.
        if (g_releases_wanted) {
            g_releases_wanted = false;
            load_releases();
        }

        draw_soft_panel();
        delay(10);
        return;
    }

    if (g_screen == Screen::Help) {
        // Переход выполняет main: экран помощи не знает про остальные экраны.
        if (td.wasReleased()) g_help_screen.onTouch(td.x, td.y);

        const ui::HelpScreen::Target t = g_help_screen.take_target();
        if (t != ui::HelpScreen::Target::None) {
            switch (t) {
            case ui::HelpScreen::Target::Threads: switch_screen(Screen::Threads); break;
            case ui::HelpScreen::Target::Notes: switch_screen(Screen::Notes); break;
            case ui::HelpScreen::Target::ApiSettings: switch_screen(Screen::ApiSettings); break;
            case ui::HelpScreen::Target::DeviceSettings: switch_screen(Screen::DeviceSettings); break;
            case ui::HelpScreen::Target::Wifi: switch_screen(Screen::Wifi); break;
            case ui::HelpScreen::Target::Diagnostic: switch_screen(Screen::Diagnostic); break;
            case ui::HelpScreen::Target::Reminders: switch_screen(Screen::Reminders); break;
            case ui::HelpScreen::Target::Ota:
                // Из меню возврат — в меню: Esc с экрана обновления вернёт
                // туда, откуда его открыли, как у «О программе».
                g_ota_return = Screen::Help;
                switch_screen(Screen::Ota);
                break;
            case ui::HelpScreen::Target::About:
                // Из меню «О программе» Esc возвращает в меню — как у
                // остальных пунктов, где Esc ведёт обратно в список. Иначе
                // человек после справки оказывался бы в чате, а не там, где
                // выбирал пункт.
                g_about_return = Screen::Help;
                switch_screen(Screen::About);
                break;
            case ui::HelpScreen::Target::None: break;
            }
            draw_soft_panel();
            delay(10);
            return;
        }

        if (g_help_screen.dirty()) g_help_screen.draw();
        draw_soft_panel();
        delay(10);
        return;
    }

    // Подсветка зажатых клавиш: точечно, только изменившиеся ячейки.
    updateGrid();

    // Покрытие, раскладка и список ненажатых меняются редко - по факту.
    // Раскладку сравниваем отдельно: Ctrl+Space не меняет счётчик, но меняет
    // заголовок, и раньше он оставался с прежним «ENG».
    if (seenCount() != g_drawn_seen || g_keyboard.layout() != g_drawn_layout) {
        drawCoverage();
        drawMissed();
    }
    if (last_changed) drawLast();

    // --- Тач ----------------------------------------------------------------
    // Калибровочная мишень на диагностическом экране. Крестик рисуется ПОВЕРХ
    // содержимого, а перед этим область под ним сохраняется в память. При
    // отпускании сохранённое возвращается на место — никакой полной
    // перерисовки экрана, а значит нет мерцания.
    if (td.wasPressed()) {
        g_has_touch = true;
        updateTouchText(td.x, td.y);
        drawTouchText();
        saveAndDrawTouchMarker(td.x, td.y);
    } else if (td.wasReleased()) {
        restoreUnderTouchMarker();
    }

    delay(10);
    draw_soft_panel();
}
