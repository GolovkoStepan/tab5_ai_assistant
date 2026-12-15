#include "util/serial_cmd.h"

#include <string.h>

#include "app_config.h"

namespace serialcmd {
namespace {

bool starts_with_ci(const char* s, size_t len, const char* prefix)
{
    const size_t n = strlen(prefix);
    if (len < n) return false;
    for (size_t i = 0; i < n; ++i) {
        char a = s[i];
        char b = prefix[i];
        if (a >= 'A' && a <= 'Z') a = static_cast<char>(a - 'A' + 'a');
        if (a != b) return false;
    }
    return true;
}

bool is_space(char c)
{
    return c == ' ' || c == '\t' || c == '\r' || c == '\n';
}

/// Сравнить слово с образцом без учёта регистра.
///
/// Работает именно со словом целиком, а не с началом строки: `wifi off extra`
/// — не команда, и «off» в нём не должен сойти за аргумент. Вызывающий уже
/// срезал пробелы по краям, так что длина слова — до первого пробела.
bool word_is(const char* s, size_t n, const char* word)
{
    if (n != strlen(word)) return false;
    return starts_with_ci(s, n, word);
}

/// Разбор `wifi off` / `wifi on`. Остальное после слова — ошибка, а не
/// молчаливое «понял как получилось».
bool parse_wifi(const char* s, size_t n, Kind* out)
{
    if (!starts_with_ci(s, n, "wifi")) return false;
    // «wifiX» — не команда wifi.
    if (n > 4 && !is_space(s[4])) return false;

    size_t start = 4;
    while (start < n && is_space(s[start]))
        ++start;
    const size_t rest = n - start;

    if (word_is(s + start, rest, "off")) {
        if (out != nullptr) *out = Kind::WifiOff;
        return true;
    }
    if (word_is(s + start, rest, "on")) {
        if (out != nullptr) *out = Kind::WifiOn;
        return true;
    }

    // «wifi» без аргумента и «wifi что-нибудь» одинаково бесполезны: пусть
    // человек увидит подсказку, а не решит, что радио уже выключено.
    if (out != nullptr) *out = Kind::Help;
    return true;
}

}  // namespace

Kind parse(const char* line, size_t len, const char** out_text, size_t* out_len)
{
    if (out_text != nullptr) *out_text = nullptr;
    if (out_len != nullptr) *out_len = 0;
    if (line == nullptr) return Kind::None;

    // Обрезаем пробелы по краям: терминал и `printf` любят добавлять `\r`.
    size_t begin = 0;
    while (begin < len && is_space(line[begin]))
        ++begin;
    size_t end = len;
    while (end > begin && is_space(line[end - 1]))
        --end;

    const size_t n = end - begin;
    if (n == 0) return Kind::None;
    const char* s = line + begin;

    if (n == 1 && s[0] == '?') return Kind::Help;
    if (starts_with_ci(s, n, "help") && (n == 4 || is_space(s[4]))) return Kind::Help;
    if (starts_with_ci(s, n, "thread") && (n == 6 || is_space(s[6]))) return Kind::Thread;

    // `wifi off` / `wifi on` — выключатель сети для проверки «что будет без
    // интернета». Без него такой прогон требует человека у экрана Wi-Fi.
    {
        Kind wifi = Kind::Unknown;
        if (parse_wifi(s, n, &wifi)) return wifi;
    }

    // `api <адрес>` — подменить адрес API на время прогона (проверка на
    // фальшивом сервере). Как и `wifi off`, это диагностика: набирать IP
    // кареткой на устройстве ненадёжно и не повторяется скриптом.
    if (starts_with_ci(s, n, "api") && (n == 3 || is_space(s[3]))) {
        size_t start = 3;
        while (start < n && is_space(s[start]))
            ++start;
        if (start >= n) {
            // `api` без адреса — подсказка, а не «понял как получилось».
            return Kind::Help;
        }
        if (out_text != nullptr) *out_text = s + start;
        if (out_len != nullptr) *out_len = n - start;
        return Kind::Api;
    }

    // `tz <зона>` — таймзона. Живёт рядом с `api`: и то, и другое правит
    // config.json, а набирать «YEKT-5» кареткой на устройстве неудобно и не
    // повторяется скриптом. Без аргумента — подсказка, как у `api`.
    if (starts_with_ci(s, n, "tz") && (n == 2 || is_space(s[2]))) {
        size_t start = 2;
        while (start < n && is_space(s[start]))
            ++start;
        if (start >= n) return Kind::Help;
        if (out_text != nullptr) *out_text = s + start;
        if (out_len != nullptr) *out_len = n - start;
        return Kind::Tz;
    }

    // `new` — новый тред без клавиатуры. Нужен ровно потому, что тред упирается
    // в предел 200 сообщений, и выйти из этого состояния можно только Ctrl+N:
    // команда делает то же самое, и приёмочный прогон после заполнения треда
    // продолжается без человека у платы.
    if (starts_with_ci(s, n, "new") && (n == 3 || is_space(s[3]))) return Kind::NewThread;

    // `save` — сохранить последний ответ в архив. Тот же класс, что `new`:
    // Ctrl+S есть, а скриптом его не нажать, и приёмка «ответ сохранён в
    // архив» снова требовала бы человека у платы.
    if (starts_with_ci(s, n, "save") && (n == 4 || is_space(s[4]))) return Kind::SaveAnswer;

    // `dev <шаг>` — то же, что стрелка на экране параметров. Нужно потому, что
    // яркость и пороги разряда иначе проверяются только руками, а прогон
    // скриптом должен повторяться (Р-046).
    if (starts_with_ci(s, n, "dev") && (n == 3 || is_space(s[3]))) {
        size_t start = 3;
        while (start < n && is_space(s[start]))
            ++start;
        if (start >= n) return Kind::Help;
        if (out_text != nullptr) *out_text = s + start;
        if (out_len != nullptr) *out_len = n - start;
        return Kind::DevStep;
    }

    // `screen <имя>` — открыть экран без клавиатуры. Приёмочные прогоны идут
    // скриптом по Serial (`ask`, `wifi off`, `api`), а экран «О программе» или
    // меню глазами проверяются нажатием клавиши, которого в скрипте нет.
    // Проверяем имена здесь же: неизвестное — подсказка, а не молчаливый
    // переход в чат.
    if (starts_with_ci(s, n, "screen") && (n == 6 || is_space(s[6]))) {
        size_t start = 6;
        while (start < n && is_space(s[start]))
            ++start;
        if (start >= n) return Kind::Help;
        if (parse_screen(s + start, n - start) == Screen::None) return Kind::Help;
        if (out_text != nullptr) *out_text = s + start;
        if (out_len != nullptr) *out_len = n - start;
        return Kind::Screen;
    }

    // `batt <процент|auto>` — подмена процента заряда. Как и `put`, аргументы
    // разбирает отдельная функция: разбор с числом и словом `auto` в `parse()`
    // не помещается.
    if (starts_with_ci(s, n, "batt") && (n == 4 || is_space(s[4]))) return Kind::Battery;

    // `key …` — синтетическое нажатие клавиши (v2.0.0). Голосовые Ctrl+E и
    // Ctrl+P живут только в `onKey`, и без этой команды их приёмка требовала бы
    // человека у платы — то есть не была бы повторяемой. Разбор — в parse_key.
    if (starts_with_ci(s, n, "key") && (n == 3 || is_space(s[3]))) return Kind::Key;

    // `soft …` — экранная клавиатура (v2.0.0). `ui::` не собирается в env:native,
    // поэтому без команды панель проверялась бы только пальцем у экрана.
    if (starts_with_ci(s, n, "soft") && (n == 4 || is_space(s[4]))) {
        if (!parse_soft(s, n).valid) return Kind::Help;
        return Kind::Soft;
    }

    // `stt`, `stt end` — запись голосом без клавиатуры (v2.0.0). Нужны тому же
    // классу приёмки, что `ask`: у Ctrl+E нет способа нажатия из скрипта, а
    // распознавание проверяется именно полным кругом «сказал — текст в поле».
    if (starts_with_ci(s, n, "stt") && (n == 3 || is_space(s[3]))) {
        size_t start = 3;
        while (start < n && is_space(s[start]))
            ++start;
        if (start >= n) return Kind::SttBegin;
        if (word_is(s + start, n - start, "end")) return Kind::SttEnd;
        // Лишнее слово — подсказка: «stt endx» не должен молча остановить
        // запись, о которой человек думал другое.
        return Kind::Help;
    }

    // `say` и `say <текст>` — озвучка. Без текста произносится последний ответ
    // модели (как Ctrl+P), с текстом — ровно то, что написали: так проверяется
    // синтез без платного вопроса и без зависимости от того, что ответила
    // модель.
    if (starts_with_ci(s, n, "say") && (n == 3 || is_space(s[3]))) {
        size_t start = 3;
        while (start < n && is_space(s[start]))
            ++start;
        if (start >= n) return Kind::SayAnswer;
        if (out_text != nullptr) *out_text = s + start;
        if (out_len != nullptr) *out_len = n - start;
        return Kind::SayText;
    }

    // `voice` — что настроено: модель и язык распознавания, модель и голос
    // синтеза, включена ли автоозвучка. Ничего не делает и денег не стоит.
    if (starts_with_ci(s, n, "voice") && (n == 5 || is_space(s[5]))) return Kind::VoiceStatus;

    // `c6` и `c6 update <файл> yes` — прошивка сопроцессора. Как и у `ota`,
    // аргументы разбирает отдельная функция: их до трёх, и в `out_text` они не
    // помещаются.
    if (starts_with_ci(s, n, "c6") && (n == 2 || is_space(s[2]))) {
        const C6Args args = parse_c6(s, n);
        if (!args.valid) return Kind::Help;
        return args.start ? Kind::C6Update : Kind::C6Status;
    }

    // `rm <файл> yes` — удалить файл с карты. Аргументы разбирает отдельная
    // функция, как у `c6`: их два, и в `out_text` они не помещаются.
    if (starts_with_ci(s, n, "rm") && (n == 2 || is_space(s[2]))) {
        const RmArgs args = parse_rm(s, n);
        if (!args.valid) return Kind::Help;
        return Kind::Rm;
    }

    // `halluc <текст>` — чистка галлюцинаций распознавания. Проверяется без
    // микрофона и без денег: нужную фразу не всегда скажешь в тишине (а именно
    // в тишине Whisper и «вспоминает» субтитры к фильмам).
    if (starts_with_ci(s, n, "halluc") && (n == 6 || is_space(s[6]))) {
        size_t start = 6;
        while (start < n && is_space(s[start]))
            ++start;
        if (out_text != nullptr) *out_text = s + start;
        if (out_len != nullptr) *out_len = n - start;
        return Kind::Halluc;
    }

    // `put …` — приём файла по Serial. Как и у `ota`, аргументы разбирает
    // отдельная функция: их до трёх, и в `out_text` они не помещаются.
    if (starts_with_ci(s, n, "put") && (n == 3 || is_space(s[3]))) {
        const PutArgs args = parse_put(s, n);
        if (!args.valid) return Kind::Unknown;
        switch (args.step) {
        case PutArgs::Step::Begin: return Kind::PutBegin;
        case PutArgs::Step::Data: return Kind::PutData;
        case PutArgs::Step::End: return Kind::PutEnd;
        }
        return Kind::Unknown;
    }

    // `ota …` — обновление прошивки. Разбор аргументов отдельной функцией:
    // у команды два параметра, и в `parse()` они не помещаются.
    if (starts_with_ci(s, n, "ota") && (n == 3 || is_space(s[3]))) {
        const OtaArgs args = parse_ota(s, n);
        if (!args.valid) return Kind::Help;
        // `ota status` — единственное слово без пути.
        {
            size_t start = 3;
            while (start < n && is_space(s[start]))
                ++start;
            if (word_is(s + start, n - start, "status")) return Kind::OtaStatus;
            if (word_is(s + start, n - start, "releases")) return Kind::OtaReleases;
        }
        if (args.github) return Kind::OtaGh;
        return args.start ? Kind::OtaStart : Kind::OtaCheck;
    }

    // `ask <текст>` и `> <текст>`.
    size_t start = 0;
    const bool is_ask = starts_with_ci(s, n, "ask") && (n == 3 || is_space(s[3]));
    if (is_ask) {
        start = 3;
    } else if (s[0] == '>') {
        start = 1;
    } else {
        return Kind::Unknown;
    }

    // Пробелы между командой и текстом не входят в вопрос.
    while (start < n && is_space(s[start]))
        ++start;
    if (start >= n) {
        // Команда без текста — это не вопрос. Отвечаем подсказкой, а не
        // пустым запросом к модели.
        return Kind::Help;
    }

    // Хвостовые пробелы уже срезаны выше, так что текст — от start до n.
    if (out_text != nullptr) *out_text = s + start;
    if (out_len != nullptr) *out_len = n - start;
    return Kind::Ask;
}

const char* help_text()
{
    return "Serial: \"ask <вопрос>\" или \"> <вопрос>\" — отправить в чат; "
           "\"thread\" — распечатать тред; \"wifi off\"/\"wifi on\" — выключить и включить сеть; "
           "\"api <адрес>\" — подменить адрес API (проверка на своём сервере); "
           "\"tz <зона>\" — сменить таймзону, формат POSIX: \"tz YEKT-5\"; "
           "\"screen <имя>\" — открыть экран: chat, threads, notes, wifi, api, help, diag, about, settings, ota, "
           "reminders; "
           "\"dev <шаг>\" — шаг параметра: bright+1, timeout-1, layout, warn+1, crit-1, shut+1, tz+1, tts, vol+1, "
           "save; "
           "\"new\" — начать новый тред (то же, что Ctrl+N); "
           "\"save\" — сохранить последний ответ в архив (то же, что Ctrl+S); "
           "\"ota status\" — состояние обновления; \"ota check <файл>\" — вердикт образа без записи; "
           "\"ota start <файл> yes\" — записать образ (без \"yes\" откажет); "
           "\"ota releases\" — список релизов с GitHub; \"ota gh <тег> yes\" — скачать релиз и записать; "
           "\"put begin <файл> <байт> <sha256>\", \"put data <base64>\", \"put end\" — "
           "положить файл на карту по Serial; "
           "\"batt <процент>\" — подменить заряд на 10 с, \"batt auto\" — вернуть настоящее; "
           "\"stt\" — начать запись голосом, \"stt end\" — остановить и распознать; "
           "\"say\" — озвучить последний ответ, \"say <текст>\" — озвучить текст; "
           "\"voice\" — что настроено для голоса; "
           "\"c6\" — версии прошивки сопроцессора C6 и хоста, \"c6 update <файл> yes\" — прошить C6; "
           "\"rm <файл> yes\" — удалить файл с карты; "
           "\"key <клавиша>\" — синтетическое нажатие: key ctrl+e, key ctrl+p, key esc; "
           "\"soft …\" — экранная клавиатура: soft, soft full, soft press <подпись>; "
           "\"help\" — эта подсказка";
}

OtaArgs parse_ota(const char* line, size_t len)
{
    OtaArgs args;
    if (line == nullptr || len < 3) return args;
    if (!starts_with_ci(line, len, "ota")) return args;

    size_t start = 3;
    while (start < len && is_space(line[start]))
        ++start;
    const size_t rest = len - start;

    // `ota status` — без пути.
    if (word_is(line + start, rest, "status")) {
        args.valid = true;
        args.start = false;
        return args;
    }

    // `ota releases` — тоже без аргументов: список релизов у сервера.
    if (word_is(line + start, rest, "releases")) {
        args.valid = true;
        args.start = false;
        return args;
    }

    // `ota gh <тег> [yes]` — взять релиз с GitHub. Форма та же, что у `start`:
    // без `yes` записи нет, потому что это тоже запись во флеш.
    if (rest >= 2 && starts_with_ci(line + start, rest, "gh") && (rest == 2 || is_space(line[start + 2]))) {
        size_t p = start + 2;
        while (p < len && is_space(line[p]))
            ++p;
        if (p >= len) return args;

        const size_t tag_start = p;
        while (p < len && !is_space(line[p]))
            ++p;
        if (p == tag_start) return args;

        args.valid = true;
        args.start = true;
        args.github = true;
        args.path = line + tag_start;
        args.path_len = p - tag_start;

        while (p < len && is_space(line[p]))
            ++p;
        if (p < len) {
            if (word_is(line + p, len - p, "yes")) {
                args.confirmed = true;
            } else {
                args.valid = false;
            }
        }
        return args;
    }

    // Дальше — `check <файл>` или `start <файл> [yes]`.
    bool is_check = false;
    if (rest >= 5 && starts_with_ci(line + start, rest, "check") && (rest == 5 || is_space(line[start + 5]))) {
        is_check = true;
        start += 5;
    } else if (rest >= 5 && starts_with_ci(line + start, rest, "start") && (rest == 5 || is_space(line[start + 5]))) {
        is_check = false;
        start += 5;
    } else {
        return args;
    }

    while (start < len && is_space(line[start]))
        ++start;
    if (start >= len) return args;

    const size_t path_start = start;
    while (start < len && !is_space(line[start]))
        ++start;
    const size_t path_len = start - path_start;
    if (path_len == 0) return args;

    args.valid = true;
    args.start = !is_check;
    args.path = line + path_start;
    args.path_len = path_len;

    // Третье слово у `start` — подтверждение. У `check` его быть не должно:
    // «check file yes» — скорее опечатка, чем намерение, и молча проверять
    // вместо записи было бы сюрпризом не в ту сторону.
    while (start < len && is_space(line[start]))
        ++start;
    if (start < len) {
        if (args.start && word_is(line + start, len - start, "yes")) {
            args.confirmed = true;
        } else {
            args.valid = false;
        }
    }

    return args;
}

PutArgs parse_put(const char* line, size_t len)
{
    PutArgs args;
    if (line == nullptr || len < 3) return args;
    if (!starts_with_ci(line, len, "put")) return args;
    if (len > 3 && !is_space(line[3])) return args;

    size_t i = 3;
    while (i < len && is_space(line[i]))
        ++i;
    if (i >= len) return args;

    const size_t word_start = i;
    while (i < len && !is_space(line[i]))
        ++i;
    const size_t word_len = i - word_start;

    if (word_is(line + word_start, word_len, "end")) {
        // `put end` без аргументов: лишнее слово — опечатка, и принимать её
        // молча значило бы закончить приём не тогда, когда человек думал.
        while (i < len && is_space(line[i]))
            ++i;
        if (i != len) return args;
        args.valid = true;
        args.step = PutArgs::Step::End;
        return args;
    }

    if (word_is(line + word_start, word_len, "data")) {
        while (i < len && is_space(line[i]))
            ++i;
        if (i >= len) return args;
        args.data = line + i;
        args.data_len = len - i;
        args.valid = true;
        args.step = PutArgs::Step::Data;
        return args;
    }

    if (!word_is(line + word_start, word_len, "begin")) return args;

    // `put begin <путь> <байт> <sha256>` — ровно три аргумента.
    while (i < len && is_space(line[i]))
        ++i;
    if (i >= len) return args;

    const size_t path_start = i;
    while (i < len && !is_space(line[i]))
        ++i;
    if (i == path_start) return args;
    args.path = line + path_start;
    args.path_len = i - path_start;

    while (i < len && is_space(line[i]))
        ++i;
    if (i >= len) return args;

    // Размер: только цифры. `strtoul` разбирает знак и мусор по-своему, а нам
    // нужен отказ на «-1» и «12abc».
    size_t total = 0;
    size_t digits = 0;
    while (i < len && line[i] >= '0' && line[i] <= '9') {
        const size_t next = total * 10 + static_cast<size_t>(line[i] - '0');
        if (next < total) return args;  // переполнение
        total = next;
        ++i;
        ++digits;
    }
    if (digits == 0) return args;
    if (i < len && !is_space(line[i])) return args;
    args.total = total;

    while (i < len && is_space(line[i]))
        ++i;
    if (i >= len) return args;

    const size_t sha_start = i;
    while (i < len && !is_space(line[i]))
        ++i;
    const size_t sha_len = i - sha_start;
    if (sha_len != 64) return args;  // SHA-256 — ровно 64 hex-символа
    for (size_t k = sha_start; k < sha_start + sha_len; ++k) {
        const char c = line[k];
        const bool hex = (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f') || (c >= 'A' && c <= 'F');
        if (!hex) return args;
    }
    args.sha256 = line + sha_start;
    args.sha256_len = sha_len;

    // Лишнее слово после хеша — опечатка: молча принять её значило бы начать
    // приём с не тем, что человек написал.
    while (i < len && is_space(line[i]))
        ++i;
    if (i != len) return args;

    args.valid = true;
    args.step = PutArgs::Step::Begin;
    return args;
}

Screen parse_screen(const char* name, size_t len)
{
    if (name == nullptr || len == 0) return Screen::None;

    // Сравнение целым словом: `chatx` — не экран. Регистр не важен: набирают
    // и с телефона, где Caps Lock включён по умолчанию.
    if (word_is(name, len, "chat") || word_is(name, len, "чат")) return Screen::Chat;
    if (word_is(name, len, "threads") || word_is(name, len, "треды")) return Screen::Threads;
    if (word_is(name, len, "notes") || word_is(name, len, "документы")) return Screen::Notes;
    if (word_is(name, len, "wifi") || word_is(name, len, "wi-fi") || word_is(name, len, "сеть")) return Screen::Wifi;
    if (word_is(name, len, "api") || word_is(name, len, "настройки")) return Screen::Api;
    if (word_is(name, len, "help") || word_is(name, len, "меню")) return Screen::Help;
    if (word_is(name, len, "diag") || word_is(name, len, "диагностика")) return Screen::Diag;
    if (word_is(name, len, "about") || word_is(name, len, "о-программе")) return Screen::About;
    if (word_is(name, len, "settings") || word_is(name, len, "параметры")) return Screen::Settings;
    if (word_is(name, len, "ota") || word_is(name, len, "обновление")) return Screen::Ota;
    if (word_is(name, len, "reminders") || word_is(name, len, "напоминания")) return Screen::Reminders;
    return Screen::None;
}

BattArgs parse_batt(const char* line, size_t len)
{
    BattArgs args;
    if (line == nullptr || len <= 4) return args;
    if (!starts_with_ci(line, len, "batt")) return args;
    if (!is_space(line[4])) return args;

    size_t i = 4;
    while (i < len && is_space(line[i]))
        ++i;
    if (i >= len) return args;  // «batt» без аргумента — не команда

    if (word_is(line + i, len - i, "auto")) {
        args.valid = true;
        args.auto_restore = true;
        return args;
    }

    // Только цифры: «-5», «12abc», «20 %» — не команда. Понижение заряда — не
    // то, что стоит угадывать по опечатке.
    int value = 0;
    size_t digits = 0;
    for (; i < len; ++i) {
        if (line[i] < '0' || line[i] > '9') return args;
        value = value * 10 + (line[i] - '0');
        if (value > 100) return args;  // больше 100 % не бывает
        ++digits;
    }
    if (digits == 0) return args;

    args.valid = true;
    args.percent = value;
    return args;
}

const char* batt_help_text()
{
    return "Serial: \"batt <процент>\" — подменить заряд на 10 с (проверка порогов разряда), "
           "\"batt auto\" — вернуть настоящее измерение";
}

C6Args parse_c6(const char* line, size_t len)
{
    C6Args args;
    if (line == nullptr || len < 2) return args;
    if (!starts_with_ci(line, len, "c6")) return args;

    size_t i = 2;
    // `c6` без хвоста — только версии, это законная команда.
    while (i < len && is_space(line[i]))
        ++i;
    if (i >= len) {
        args.valid = true;
        return args;
    }

    // Слово сравниваем по границе, а не через `word_is`: он требует, чтобы
    // строка кончилась, а здесь после «update» ещё идёт путь.
    if (len - i < 6 || !starts_with_ci(line + i, 6, "update")) return args;
    if (len - i > 6 && !is_space(line[i + 6])) return args;
    i += 6;
    while (i < len && is_space(line[i]))
        ++i;

    // Файл обязателен: `c6 update` без пути не значит «возьми образ сам».
    if (i >= len) return args;
    const size_t path_start = i;
    while (i < len && !is_space(line[i]))
        ++i;
    args.path = line + path_start;
    args.path_len = i - path_start;

    while (i < len && is_space(line[i]))
        ++i;
    if (i < len) {
        // После пути допустимо ровно одно слово — `yes`. Любое другое значит,
        // что человек написал не то, и молча писать во флеш сопроцессора
        // нельзя.
        if (!word_is(line + i, len - i, "yes")) return args;
        args.confirmed = true;
    }

    args.valid = true;
    args.start = true;
    return args;
}

const char* c6_help_text()
{
    return "Serial: \"c6\" — версии прошивки C6 и хоста; "
           "\"c6 update <файл> yes\" — прошить C6 образом с карты (без \"yes\" откажет)";
}

RmArgs parse_rm(const char* line, size_t len)
{
    RmArgs args;
    if (line == nullptr || len < 2) return args;
    if (!starts_with_ci(line, len, "rm")) return args;
    // «rmdir», «rmx» — не наша команда.
    if (len > 2 && !is_space(line[2])) return args;

    size_t i = 2;
    while (i < len && is_space(line[i]))
        ++i;

    // Файл обязателен: `rm` без пути не значит «убери что-нибудь».
    if (i >= len) return args;
    const size_t path_start = i;
    while (i < len && !is_space(line[i]))
        ++i;
    args.path = line + path_start;
    args.path_len = i - path_start;

    while (i < len && is_space(line[i]))
        ++i;
    if (i < len) {
        // После пути допустимо ровно одно слово — `yes`. Любое другое значит,
        // что человек написал не то, а удаление необратимо.
        if (!word_is(line + i, len - i, "yes")) return args;
        args.confirmed = true;
    }

    args.valid = true;
    return args;
}

const char* rm_help_text()
{
    return "Serial: \"rm <файл> yes\" — удалить файл с карты (без \"yes\" откажет); "
           "config.json, /notes и /chats не удаляются никогда";
}

bool rm_is_protected(const char* path)
{
    if (path == nullptr || path[0] != '/') return false;

    // Файл настроек защищён сам по себе, не целиком каталог.
    if (word_is(path, strlen(path), cfg::kConfigPath)) return true;

    // Директория защищена целиком, если путь равен ей или лежит внутри:
    // граница — конец строки или `/`. Регистр не важен: на FAT32 `/NOTES/x`
    // и `/notes/x` — один и тот же файл.
    const char* const dirs[] = {cfg::kNotesDir, cfg::kChatsDir};
    for (const char* dir : dirs) {
        const size_t n = strlen(dir);
        if (starts_with_ci(path, n, dir) && (path[n] == '\0' || path[n] == '/')) return true;
    }
    return false;
}

namespace {

/// Имя спецклавиши словом: `esc`, `enter`, `up`, … Возвращает None, если
/// слово незнакомо.
keymap::Special special_by_name(const char* s, size_t n)
{
    struct Named {
        const char* name;
        keymap::Special special;
    };
    // Порядок не важен: имена не префиксы друг друга, и сравнивается слово
    // целиком. `escape` и `esc` — разные записи одной клавиши.
    static const Named kNames[] = {
        {"esc", keymap::Special::Escape},
        {"escape", keymap::Special::Escape},
        {"tab", keymap::Special::Tab},
        {"enter", keymap::Special::Enter},
        {"return", keymap::Special::Enter},
        {"backspace", keymap::Special::Backspace},
        {"space", keymap::Special::Space},
        {"delete", keymap::Special::Delete},
        {"del", keymap::Special::Delete},
        {"up", keymap::Special::Up},
        {"down", keymap::Special::Down},
        {"left", keymap::Special::Left},
        {"right", keymap::Special::Right},
    };
    for (const Named& it : kNames) {
        if (word_is(s, n, it.name)) return it.special;
    }
    return keymap::Special::None;
}

/// Один символ UTF-8? Печатная клавиша даёт ровно один символ: «f13» — это три
/// нажатия, а не одно, и принимать его за клавишу значило бы нажать что-то не то.
bool is_single_char(const char* s, size_t n)
{
    if (n == 0) return false;
    const unsigned char c0 = static_cast<unsigned char>(s[0]);
    if (c0 < 0x80) return n == 1;
    size_t need = 0;
    if ((c0 & 0xE0) == 0xC0)
        need = 2;
    else if ((c0 & 0xF0) == 0xE0)
        need = 3;
    else if ((c0 & 0xF8) == 0xF0)
        need = 4;
    else
        return false;  // продолжение или недопустимый стартовый байт
    if (n != need) return false;
    for (size_t i = 1; i < n; ++i) {
        if ((static_cast<unsigned char>(s[i]) & 0xC0) != 0x80) return false;
    }
    return true;
}

}  // namespace

KeyArgs parse_key(const char* line, size_t len)
{
    KeyArgs args;
    if (line == nullptr || len < 3) return args;
    if (!starts_with_ci(line, len, "key")) return args;
    if (!is_space(line[3])) return args;

    size_t i = 3;
    while (i < len && is_space(line[i]))
        ++i;
    if (i >= len) return args;  // «key» без клавиши — не команда

    // Разбираем через `+`: модификаторы в любом порядке, последнее слово —
    // сама клавиша. Последняя часть — сама клавиша, всё до неё — модификаторы.
    size_t key_begin = i;
    size_t key_len = 0;
    {
        size_t p = len;
        while (p > i && line[p - 1] != '+')
            --p;
        key_begin = p;
        key_len = len - p;
        if (key_len == 0) return args;
    }

    // Модификаторы — только до ключа.
    size_t pos = i;
    while (pos < key_begin) {
        size_t end = pos;
        while (end < key_begin && line[end] != '+')
            ++end;
        const size_t n = end - pos;
        if (word_is(line + pos, n, "ctrl"))
            args.ctrl = true;
        else if (word_is(line + pos, n, "alt"))
            args.alt = true;
        else if (word_is(line + pos, n, "shift"))
            args.shift = true;
        else
            return args;  // неизвестный модификатор
        pos = end + 1;
    }

    // Спецклавиша словом или символ как есть. Печатная клавиша — ровно один
    // символ UTF-8: «f13» и «abcde» — не клавиши, а промах, и угадывать их
    // нельзя — нажатие уйдёт не туда.
    args.special = special_by_name(line + key_begin, key_len);
    if (args.special == keymap::Special::None) {
        if (!is_single_char(line + key_begin, key_len)) return args;
        args.text = line + key_begin;
        args.text_len = key_len;
    }

    args.valid = true;
    return args;
}

SoftArgs parse_soft(const char* line, size_t len)
{
    SoftArgs args;
    if (line == nullptr || len < 4) return args;
    if (!starts_with_ci(line, len, "soft")) return args;
    if (len > 4 && !is_space(line[4])) return args;

    size_t i = 4;
    while (i < len && is_space(line[i]))
        ++i;
    if (i >= len) {
        args.valid = true;
        args.step = SoftArgs::Step::State;
        return args;
    }

    // Подкоманда — отдельное слово, дальше аргументы.
    size_t cmd_begin = i;
    while (i < len && !is_space(line[i]))
        ++i;
    const size_t cmd_len = i - cmd_begin;
    const char* cmd = line + cmd_begin;

    if (word_is(cmd, cmd_len, "bar")) {
        args.valid = true;
        args.step = SoftArgs::Step::Bar;
        return args;
    }
    if (word_is(cmd, cmd_len, "full")) {
        args.valid = true;
        args.step = SoftArgs::Step::Full;
        return args;
    }

    if (word_is(cmd, cmd_len, "ui")) {
        // Подмена наличия A164. Без неё панель на столе не проверить: плата с
        // клавиатурой по замыслу её не показывает, а откручивать клавиатуру
        // ради приёмки — не прогон, который можно повторить.
        while (i < len && is_space(line[i]))
            ++i;
        if (i >= len) return args;
        const char* mode = line + i;
        const size_t mode_len = len - i;
        if (word_is(mode, mode_len, "on"))
            args.step = SoftArgs::Step::UiOn;
        else if (word_is(mode, mode_len, "off"))
            args.step = SoftArgs::Step::UiOff;
        else if (word_is(mode, mode_len, "auto"))
            args.step = SoftArgs::Step::UiAuto;
        else
            return args;
        args.valid = true;
        return args;
    }

    if (word_is(cmd, cmd_len, "tap")) {
        // Два числа: без второго тап не тап. Отрицательные не принимаем —
        // промах «мимо экрана» проверяется и координатой за нижней границей.
        int values[2] = {0, 0};
        for (int k = 0; k < 2; ++k) {
            while (i < len && is_space(line[i]))
                ++i;
            if (i >= len) return args;
            int value = 0;
            size_t digits = 0;
            while (i < len && line[i] >= '0' && line[i] <= '9') {
                value = value * 10 + (line[i] - '0');
                if (value > 10000) return args;
                ++i;
                ++digits;
            }
            if (digits == 0) return args;
            values[k] = value;
        }
        args.valid = true;
        args.step = SoftArgs::Step::Tap;
        args.x = values[0];
        args.y = values[1];
        return args;
    }

    if (word_is(cmd, cmd_len, "press")) {
        while (i < len && is_space(line[i]))
            ++i;
        if (i >= len) return args;
        args.valid = true;
        args.step = SoftArgs::Step::Press;
        args.label = line + i;
        args.label_len = len - i;
        return args;
    }

    if (word_is(cmd, cmd_len, "action")) {
        while (i < len && is_space(line[i]))
            ++i;
        if (i >= len) return args;
        int value = 0;
        size_t digits = 0;
        while (i < len && line[i] >= '0' && line[i] <= '9') {
            value = value * 10 + (line[i] - '0');
            if (value > 32) return args;
            ++i;
            ++digits;
        }
        if (digits == 0) return args;
        // Остаток строки — ошибка: «soft action 1 два» не должен нажать первую.
        while (i < len && is_space(line[i]))
            ++i;
        if (i < len) return args;
        args.valid = true;
        args.step = SoftArgs::Step::Action;
        args.index = value;
        return args;
    }

    if (word_is(cmd, cmd_len, "mode")) {
        // Переключатель — не клавиша раскладки, и `soft press` его не найдёт.
        // Проверять его надо отдельно: именно он переводит полосу в буквы, и
        // без него человек без A164 остался бы с одними кнопками.
        while (i < len && is_space(line[i]))
            ++i;
        if (i < len) return args;
        args.valid = true;
        args.step = SoftArgs::Step::Mode;
        return args;
    }

    if (word_is(cmd, cmd_len, "pixels")) {
        // Пиксели — единственный способ проверить «панель нарисована» скриптом:
        // `ui::` не собирается в env:native, а глаза у экрана — не прогон.
        while (i < len && is_space(line[i]))
            ++i;
        if (i < len) return args;
        args.valid = true;
        args.step = SoftArgs::Step::Pixels;
        return args;
    }

    if (word_is(cmd, cmd_len, "arrow")) {
        while (i < len && is_space(line[i]))
            ++i;
        if (i >= len) return args;
        const char* name = line + i;
        const size_t n = len - i;
        if (word_is(name, n, "left"))
            args.arrow = 0;
        else if (word_is(name, n, "up"))
            args.arrow = 1;
        else if (word_is(name, n, "down"))
            args.arrow = 2;
        else if (word_is(name, n, "right"))
            args.arrow = 3;
        else
            return args;
        args.valid = true;
        args.step = SoftArgs::Step::Arrow;
        return args;
    }

    return args;
}

const char* soft_help_text()
{
    return "Serial: \"soft\" — режим и язык экранной клавиатуры; \"soft ui on|off|auto\" — включить панель, "
           "как будто A164 нет; \"soft full\" — развернуть буквы, "
           "\"soft bar\" — свернуть в полосу; \"soft press <подпись>\" — нажать клавишу с такой подписью; "
           "\"soft tap <x> <y>\" — тап по координатам панели (промах = «мимо панели»); "
           "\"soft action <n>\" — n-я кнопка полосы (с нуля); "
           "\"soft arrow left|up|down|right\" — стрелка полосы; \"soft pixels\" — непустые пиксели "
           "в области панели";
}

const char* key_help_text()
{
    return "Serial: \"key <клавиша>\" — синтетическое нажатие: key ctrl+e (запись), "
           "key ctrl+p (озвучка), key esc (отмена), key enter, key alt+up, key ctrl+tab";
}

}  // namespace serialcmd
