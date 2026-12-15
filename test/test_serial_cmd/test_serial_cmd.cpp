#include <unity.h>

#include <string.h>

#include <string>
#include <utility>

#include "util/serial_cmd.h"

namespace {

/// Разобрать и вернуть текст вопроса (или пустую строку).
void parse_text(const char* line, char* out, size_t out_len, serialcmd::Kind expected)
{
    const char* text = nullptr;
    size_t len = 0;
    const serialcmd::Kind kind = serialcmd::parse(line, strlen(line), &text, &len);
    TEST_ASSERT_EQUAL_INT(static_cast<int>(expected), static_cast<int>(kind));
    if (expected == serialcmd::Kind::Ask) {
        TEST_ASSERT_NOT_NULL(text);
        TEST_ASSERT_LESS_THAN(out_len, len + 1);
        memcpy(out, text, len);
        out[len] = '\0';
    }
}

}  // namespace

/// Основная форма: `ask <вопрос>`.
void test_ask_basic()
{
    char out[64];
    parse_text("ask Как сбросить фильтр?", out, sizeof(out), serialcmd::Kind::Ask);
    TEST_ASSERT_EQUAL_STRING("Как сбросить фильтр?", out);
}

/// Регистр команды не важен, а вопрос — важен: «ASK» не должен портить текст.
void test_ask_case_insensitive_command()
{
    char out[64];
    parse_text("ASK Привет", out, sizeof(out), serialcmd::Kind::Ask);
    TEST_ASSERT_EQUAL_STRING("Привет", out);

    parse_text("AsK Привет", out, sizeof(out), serialcmd::Kind::Ask);
    TEST_ASSERT_EQUAL_STRING("Привет", out);
}

/// Короткая форма `> вопрос`.
void test_short_form()
{
    char out[64];
    parse_text("> 2 + 2?", out, sizeof(out), serialcmd::Kind::Ask);
    TEST_ASSERT_EQUAL_STRING("2 + 2?", out);
}

/// Пробелы между командой и текстом не входят в вопрос.
void test_leading_spaces_trimmed()
{
    char out[64];
    parse_text("ask     много пробелов", out, sizeof(out), serialcmd::Kind::Ask);
    TEST_ASSERT_EQUAL_STRING("много пробелов", out);
}

/// Пробелы ВНУТРИ вопроса сохраняются: модель видит ровно то, что написали.
void test_inner_spaces_kept()
{
    char out[64];
    parse_text("ask 2  +  2", out, sizeof(out), serialcmd::Kind::Ask);
    TEST_ASSERT_EQUAL_STRING("2  +  2", out);
}

/// Хвостовой `\r` от терминала не должен попадать в вопрос.
void test_trailing_cr_trimmed()
{
    char out[64];
    parse_text("ask Вопрос\r", out, sizeof(out), serialcmd::Kind::Ask);
    TEST_ASSERT_EQUAL_STRING("Вопрос", out);

    parse_text("ask Вопрос \t ", out, sizeof(out), serialcmd::Kind::Ask);
    TEST_ASSERT_EQUAL_STRING("Вопрос", out);
}

/// Пустая строка и строка из одних пробелов — молчание, а не команда.
void test_empty_is_none()
{
    char out[8];
    parse_text("", out, sizeof(out), serialcmd::Kind::None);
    parse_text("   ", out, sizeof(out), serialcmd::Kind::None);
    parse_text("\r\n", out, sizeof(out), serialcmd::Kind::None);
}

/// Голый текст НЕ считается вопросом: Serial — это ещё и лог, и случайная
/// строка не должна улетать в модель за деньги.
void test_bare_text_is_unknown()
{
    char out[8];
    parse_text("Как сбросить фильтр?", out, sizeof(out), serialcmd::Kind::Unknown);
    parse_text("boot ok", out, sizeof(out), serialcmd::Kind::Unknown);
}

/// «ask» без текста — подсказка, а не пустой запрос к модели.
void test_ask_without_text_is_help()
{
    char out[8];
    parse_text("ask", out, sizeof(out), serialcmd::Kind::Help);
    parse_text("ask    ", out, sizeof(out), serialcmd::Kind::Help);
    parse_text(">", out, sizeof(out), serialcmd::Kind::Help);
    parse_text(">   ", out, sizeof(out), serialcmd::Kind::Help);
}

/// Подсказка по команде `help` и `?`.
void test_help()
{
    char out[8];
    parse_text("help", out, sizeof(out), serialcmd::Kind::Help);
    parse_text("HELP", out, sizeof(out), serialcmd::Kind::Help);
    parse_text("?", out, sizeof(out), serialcmd::Kind::Help);
}

/// Слово, начинающееся с «help», но не «help» — неизвестная команда.
void test_help_prefix_is_not_help()
{
    char out[8];
    parse_text("helper", out, sizeof(out), serialcmd::Kind::Unknown);
    parse_text("helpful thing", out, sizeof(out), serialcmd::Kind::Unknown);
}

/// Команда `thread` — печать треда, бесплатная диагностика.
void test_thread()
{
    char out[8];
    parse_text("thread", out, sizeof(out), serialcmd::Kind::Thread);
    parse_text("THREAD", out, sizeof(out), serialcmd::Kind::Thread);
    // Префикс — уже не команда.
    parse_text("threads", out, sizeof(out), serialcmd::Kind::Unknown);
}

/// `wifi off` / `wifi on` — выключатель сети для проверки «без интернета».
void test_wifi_switch()
{
    char out[8];
    parse_text("wifi off", out, sizeof(out), serialcmd::Kind::WifiOff);
    parse_text("WIFI OFF", out, sizeof(out), serialcmd::Kind::WifiOff);
    parse_text("  wifi   off  ", out, sizeof(out), serialcmd::Kind::WifiOff);
    parse_text("wifi on", out, sizeof(out), serialcmd::Kind::WifiOn);
    parse_text("WiFi On", out, sizeof(out), serialcmd::Kind::WifiOn);
}

/// `wifi` без понятного аргумента — подсказка, а не догадка.
///
/// Молчаливое «наверное, имели в виду off» опаснее: человек решил бы, что
/// сеть выключена, и не понял бы, почему плата продолжает ходить в API.
void test_wifi_without_argument_is_help()
{
    char out[8];
    parse_text("wifi", out, sizeof(out), serialcmd::Kind::Help);
    parse_text("wifi   ", out, sizeof(out), serialcmd::Kind::Help);
    parse_text("wifi off please", out, sizeof(out), serialcmd::Kind::Help);
    parse_text("wifi sideways", out, sizeof(out), serialcmd::Kind::Help);
}

/// Слово, начинающееся с «wifi», но не команда.
void test_wifi_prefix_is_not_command()
{
    char out[8];
    parse_text("wifioff", out, sizeof(out), serialcmd::Kind::Unknown);
    parse_text("wifi_status", out, sizeof(out), serialcmd::Kind::Unknown);
}

/// Подсказка знает про новые команды: иначе о них не узнать с устройства.
void test_help_mentions_wifi()
{
    const char* text = serialcmd::help_text();
    TEST_ASSERT_NOT_NULL(text);
    TEST_ASSERT_NOT_NULL(strstr(text, "wifi off"));
    TEST_ASSERT_NOT_NULL(strstr(text, "wifi on"));
    TEST_ASSERT_NOT_NULL(strstr(text, "ask"));
    TEST_ASSERT_NOT_NULL(strstr(text, "thread"));
    TEST_ASSERT_NOT_NULL(strstr(text, "api"));
}

/// `api <адрес>` — подмена адреса API для проверки на фальшивом сервере.
void test_api_address()
{
    auto parse_api = [](const char* line, char* out, size_t out_len) {
        const char* text = nullptr;
        size_t len = 0;
        const serialcmd::Kind kind = serialcmd::parse(line, strlen(line), &text, &len);
        TEST_ASSERT_EQUAL_INT(static_cast<int>(serialcmd::Kind::Api), static_cast<int>(kind));
        TEST_ASSERT_NOT_NULL(text);
        TEST_ASSERT_LESS_THAN(out_len, len + 1);
        memcpy(out, text, len);
        out[len] = '\0';
    };

    char out[128];
    parse_api("api http://192.168.1.141:8765/api/v1", out, sizeof(out));
    TEST_ASSERT_EQUAL_STRING("http://192.168.1.141:8765/api/v1", out);

    // Регистр команды не важен, адрес — важен.
    parse_api("API HTTP://host/api/v1", out, sizeof(out));
    TEST_ASSERT_EQUAL_STRING("HTTP://host/api/v1", out);
}

/// `api` без адреса — подсказка: молчаливое «понял» оставило бы старый адрес.
void test_api_without_address_is_help()
{
    char out[8];
    parse_text("api", out, sizeof(out), serialcmd::Kind::Help);
    parse_text("api   ", out, sizeof(out), serialcmd::Kind::Help);
}

/// Слово, начинающееся с «api», но не команда.
void test_api_prefix_is_not_api()
{
    char out[8];
    parse_text("api_key", out, sizeof(out), serialcmd::Kind::Unknown);
    parse_text("apikey", out, sizeof(out), serialcmd::Kind::Unknown);
}

/// `tz <зона>` — смена таймзоны рядом с `api`: обе правят config.json.
void test_tz_zone()
{
    auto parse_tz = [](const char* line, char* out, size_t out_len) {
        const char* text = nullptr;
        size_t text_len = 0;
        const serialcmd::Kind kind = serialcmd::parse(line, strlen(line), &text, &text_len);
        TEST_ASSERT_EQUAL(static_cast<int>(serialcmd::Kind::Tz), static_cast<int>(kind));
        const size_t n = text_len < out_len - 1 ? text_len : out_len - 1;
        memcpy(out, text, n);
        out[n] = '\0';
    };

    char out[32];
    parse_tz("tz YEKT-5", out, sizeof(out));
    TEST_ASSERT_EQUAL_STRING("YEKT-5", out);

    // Регистр команды — любой, значение сохраняется как написано.
    parse_tz("TZ MSK-3", out, sizeof(out));
    TEST_ASSERT_EQUAL_STRING("MSK-3", out);

    // Дробное смещение: в Индии и Непале пояс не кратен часу.
    parse_tz("tz IST-5:30", out, sizeof(out));
    TEST_ASSERT_EQUAL_STRING("IST-5:30", out);
}

/// `tz` без аргумента — подсказка: молчаливое «понял» оставило бы старый пояс.
void test_tz_without_argument_is_help()
{
    char out[8];
    parse_text("tz", out, sizeof(out), serialcmd::Kind::Help);
    parse_text("tz   ", out, sizeof(out), serialcmd::Kind::Help);
}

/// Слово, начинающееся с «tz», но не команда (`tzdata`, `tzset`).
void test_tz_prefix_is_not_tz()
{
    char out[8];
    parse_text("tzdata", out, sizeof(out), serialcmd::Kind::Unknown);
    parse_text("tzset", out, sizeof(out), serialcmd::Kind::Unknown);
}

/// Подсказка должна упоминать `tz`: иначе о команде никто не узнает.
void test_help_mentions_tz()
{
    const char* text = serialcmd::help_text();
    TEST_ASSERT_NOT_NULL(strstr(text, "tz"));
}

/// Слово, начинающееся с «ask», но без пробела — не команда.
void test_ask_prefix_is_not_ask()
{
    char out[8];
    parse_text("asked", out, sizeof(out), serialcmd::Kind::Unknown);
    parse_text("asker question", out, sizeof(out), serialcmd::Kind::Unknown);
}

/// nullptr и нулевая длина не должны ничего ломать.
void test_null_line()
{
    const char* text = nullptr;
    size_t len = 99;
    TEST_ASSERT_EQUAL_INT(
        static_cast<int>(serialcmd::Kind::None), static_cast<int>(serialcmd::parse(nullptr, 0, &text, &len)));
    TEST_ASSERT_NULL(text);
    TEST_ASSERT_EQUAL_UINT(0, len);
}

/// Вопрос целиком на кириллице: длина считается в байтах, ничего не теряется.
void test_cyrillic_whole_question()
{
    char out[128];
    parse_text("ask Почему очиститель просит заменить фильтр?", out, sizeof(out), serialcmd::Kind::Ask);
    TEST_ASSERT_EQUAL_STRING("Почему очиститель просит заменить фильтр?", out);
}

/// Однобуквенный вопрос — не подсказка и не пустая команда.
void test_single_char_question()
{
    char out[8];
    parse_text("ask 1", out, sizeof(out), serialcmd::Kind::Ask);
    TEST_ASSERT_EQUAL_STRING("1", out);

    parse_text("> я", out, sizeof(out), serialcmd::Kind::Ask);
    TEST_ASSERT_EQUAL_STRING("я", out);
}

/// `screen <имя>` — открыть экран без клавиатуры, тем же путём, что Ctrl+….
void test_screen_names()
{
    auto parse_screen_cmd = [](const char* line) {
        const char* text = nullptr;
        size_t text_len = 0;
        const serialcmd::Kind kind = serialcmd::parse(line, strlen(line), &text, &text_len);
        if (kind != serialcmd::Kind::Screen) return serialcmd::Screen::None;
        return serialcmd::parse_screen(text, text_len);
    };

    TEST_ASSERT_EQUAL(static_cast<int>(serialcmd::Screen::Chat), static_cast<int>(parse_screen_cmd("screen chat")));
    TEST_ASSERT_EQUAL(static_cast<int>(serialcmd::Screen::About), static_cast<int>(parse_screen_cmd("screen about")));
    TEST_ASSERT_EQUAL(static_cast<int>(serialcmd::Screen::Help), static_cast<int>(parse_screen_cmd("screen help")));
    TEST_ASSERT_EQUAL(static_cast<int>(serialcmd::Screen::Notes), static_cast<int>(parse_screen_cmd("screen notes")));

    // Регистр имени не важен.
    TEST_ASSERT_EQUAL(static_cast<int>(serialcmd::Screen::Diag), static_cast<int>(parse_screen_cmd("screen DIAG")));

    // Лишние пробелы не мешают: имя разбирается как слово.
    TEST_ASSERT_EQUAL(static_cast<int>(serialcmd::Screen::Wifi), static_cast<int>(parse_screen_cmd("screen   wifi")));

    // Напоминания: единственный экран, до которого иначе только Ctrl+B, а
    // приёмочный прогон по Serial клавиш не нажимает.
    TEST_ASSERT_EQUAL(
        static_cast<int>(serialcmd::Screen::Reminders), static_cast<int>(parse_screen_cmd("screen reminders")));
    TEST_ASSERT_EQUAL(
        static_cast<int>(serialcmd::Screen::Reminders), static_cast<int>(parse_screen_cmd("screen напоминания")));
}

/// `screen` без имени и с незнакомым именем — подсказка, а не молчаливый
/// переход в чат: человек должен узнать, какие имена есть.
void test_screen_without_name_is_help()
{
    char out[8];
    parse_text("screen", out, sizeof(out), serialcmd::Kind::Help);
    parse_text("screen   ", out, sizeof(out), serialcmd::Kind::Help);
    parse_text("screen chatx", out, sizeof(out), serialcmd::Kind::Help);
    parse_text("screen 42", out, sizeof(out), serialcmd::Kind::Help);
}

/// Слово, начинающееся с «screen», но не команда.
void test_screen_prefix_is_not_screen()
{
    char out[8];
    parse_text("screens", out, sizeof(out), serialcmd::Kind::Unknown);
    parse_text("screenplay", out, sizeof(out), serialcmd::Kind::Unknown);
}

/// Подсказка должна упоминать `screen`: иначе о команде никто не узнает.
void test_help_mentions_screen()
{
    const char* text = serialcmd::help_text();
    TEST_ASSERT_NOT_NULL(strstr(text, "screen"));
}

/// Имя без строки `screen` — не команда: `parse_screen` вызывают только после
/// проверки вида строки, а сам по себе он на мусор отвечает None.
void test_parse_screen_rejects_garbage()
{
    TEST_ASSERT_EQUAL(static_cast<int>(serialcmd::Screen::None), static_cast<int>(serialcmd::parse_screen(nullptr, 0)));
    TEST_ASSERT_EQUAL(static_cast<int>(serialcmd::Screen::None), static_cast<int>(serialcmd::parse_screen("", 0)));
    TEST_ASSERT_EQUAL(static_cast<int>(serialcmd::Screen::None), static_cast<int>(serialcmd::parse_screen("chatx", 5)));
}

/// `new` — новый тред без клавиатуры. Тред упирается в предел 200 сообщений,
/// и выйти из этого состояния можно только Ctrl+N; команда делает то же самое,
/// чтобы приёмочный прогон не останавливался.
void test_parse_new_thread()
{
    auto kind_of = [](const char* line) { return serialcmd::parse(line, strlen(line), nullptr, nullptr); };

    TEST_ASSERT_EQUAL(static_cast<int>(serialcmd::Kind::NewThread), static_cast<int>(kind_of("new")));
    TEST_ASSERT_EQUAL(static_cast<int>(serialcmd::Kind::NewThread), static_cast<int>(kind_of("NEW")));
    TEST_ASSERT_EQUAL(static_cast<int>(serialcmd::Kind::NewThread), static_cast<int>(kind_of("  new  ")));

    // Не команда: «new» — начало другого слова, а не слово целиком.
    TEST_ASSERT_EQUAL(static_cast<int>(serialcmd::Kind::Unknown), static_cast<int>(kind_of("newthread")));
    TEST_ASSERT_EQUAL(static_cast<int>(serialcmd::Kind::Unknown), static_cast<int>(kind_of("newdoc")));
}

/// `screen settings` — экран «Параметры»: без него яркость и пороги разряда
/// иначе проверяются только руками.
void test_screen_settings()
{
    TEST_ASSERT_EQUAL(static_cast<int>(serialcmd::Screen::Settings),
        static_cast<int>(serialcmd::parse_screen("settings", strlen("settings"))));
    TEST_ASSERT_EQUAL(static_cast<int>(serialcmd::Screen::Settings),
        static_cast<int>(serialcmd::parse_screen("параметры", strlen("параметры"))));
    TEST_ASSERT_EQUAL(static_cast<int>(serialcmd::Screen::None),
        static_cast<int>(serialcmd::parse_screen("settingsx", strlen("settingsx"))));
}

/// `screen reminders` — не начало другого слова: `remindersx` это опечатка, и
/// молча открывать чат нельзя.
void test_screen_reminders()
{
    TEST_ASSERT_EQUAL(static_cast<int>(serialcmd::Screen::Reminders),
        static_cast<int>(serialcmd::parse_screen("reminders", strlen("reminders"))));
    TEST_ASSERT_EQUAL(static_cast<int>(serialcmd::Screen::Reminders),
        static_cast<int>(serialcmd::parse_screen("напоминания", strlen("напоминания"))));
    TEST_ASSERT_EQUAL(static_cast<int>(serialcmd::Screen::None),
        static_cast<int>(serialcmd::parse_screen("remindersx", strlen("remindersx"))));
}

/// `dev <шаг>` — то же, что стрелки на экране параметров.
void test_parse_dev_step()
{
    auto step_of = [](const char* line) {
        const char* text = nullptr;
        size_t len = 0;
        const serialcmd::Kind kind = serialcmd::parse(line, strlen(line), &text, &len);
        return std::make_pair(kind, std::string(text != nullptr ? text : "", len));
    };

    {
        auto r = step_of("dev bright+1");
        TEST_ASSERT_EQUAL(static_cast<int>(serialcmd::Kind::DevStep), static_cast<int>(r.first));
        TEST_ASSERT_EQUAL_STRING("bright+1", r.second.c_str());
    }
    {
        auto r = step_of("DEV save");
        TEST_ASSERT_EQUAL(static_cast<int>(serialcmd::Kind::DevStep), static_cast<int>(r.first));
        TEST_ASSERT_EQUAL_STRING("save", r.second.c_str());
    }
    // Голое `dev` — не команда, а просьба о подсказке.
    TEST_ASSERT_EQUAL(
        static_cast<int>(serialcmd::Kind::Help), static_cast<int>(serialcmd::parse("dev", 3, nullptr, nullptr)));
    // Слово целиком, как у `new`: `device` — не команда.
    TEST_ASSERT_EQUAL(
        static_cast<int>(serialcmd::Kind::Unknown), static_cast<int>(serialcmd::parse("device", 6, nullptr, nullptr)));
}

/// `save` — сохранить ответ в архив без клавиатуры: то же, что Ctrl+S.
void test_parse_save_answer()
{
    auto kind_of = [](const char* line) { return serialcmd::parse(line, strlen(line), nullptr, nullptr); };

    TEST_ASSERT_EQUAL(static_cast<int>(serialcmd::Kind::SaveAnswer), static_cast<int>(kind_of("save")));
    TEST_ASSERT_EQUAL(static_cast<int>(serialcmd::Kind::SaveAnswer), static_cast<int>(kind_of("SAVE")));
    TEST_ASSERT_EQUAL(static_cast<int>(serialcmd::Kind::SaveAnswer), static_cast<int>(kind_of("  save  ")));

    // Не команда: слово целиком, как у `new`.
    TEST_ASSERT_EQUAL(static_cast<int>(serialcmd::Kind::Unknown), static_cast<int>(kind_of("saveall")));
}

/// `ota status` — ничего не меняет, только докладывает.
void test_ota_status()
{
    const char* text = nullptr;
    size_t len = 0;
    const auto kind = serialcmd::parse("ota status", 10, &text, &len);
    TEST_ASSERT_EQUAL(static_cast<int>(serialcmd::Kind::OtaStatus), static_cast<int>(kind));
}

/// `ota check <файл>` — вердикт без записи: этим проходится С11 часть 1.
void test_ota_check()
{
    const char* line = "ota check /firmware.bin";
    const size_t n = strlen(line);
    const char* text = nullptr;
    size_t len = 0;
    const auto kind = serialcmd::parse(line, n, &text, &len);
    TEST_ASSERT_EQUAL(static_cast<int>(serialcmd::Kind::OtaCheck), static_cast<int>(kind));

    const serialcmd::OtaArgs args = serialcmd::parse_ota(line, n);
    TEST_ASSERT_TRUE(args.valid);
    TEST_ASSERT_FALSE(args.start);
    TEST_ASSERT_FALSE(args.confirmed);
    TEST_ASSERT_EQUAL_STRING_LEN("/firmware.bin", args.path, args.path_len);
}

/// `ota start` без `yes` — отказ: случайно набранная строка не должна
/// перепрошивать устройство.
void test_ota_start_requires_yes()
{
    const char* line = "ota start /firmware.bin";
    const size_t n = strlen(line);
    const serialcmd::OtaArgs args = serialcmd::parse_ota(line, n);

    TEST_ASSERT_TRUE(args.valid);
    TEST_ASSERT_TRUE(args.start);
    TEST_ASSERT_FALSE(args.confirmed);
}

/// `ota start <файл> yes` — запись.
void test_ota_start_confirmed()
{
    const char* line = "ota start /firmware.bin yes";
    const size_t n = strlen(line);
    const char* text = nullptr;
    size_t len = 0;
    TEST_ASSERT_EQUAL(
        static_cast<int>(serialcmd::Kind::OtaStart), static_cast<int>(serialcmd::parse(line, n, &text, &len)));

    const serialcmd::OtaArgs args = serialcmd::parse_ota(line, n);
    TEST_ASSERT_TRUE(args.valid);
    TEST_ASSERT_TRUE(args.start);
    TEST_ASSERT_TRUE(args.confirmed);
    TEST_ASSERT_EQUAL_STRING_LEN("/firmware.bin", args.path, args.path_len);
}

/// Адрес HTTPS вместо пути — тоже годится: источник различает `hw/ota`.
void test_ota_check_https()
{
    const char* line = "ota check https://example.com/firmware.bin";
    const size_t n = strlen(line);
    const serialcmd::OtaArgs args = serialcmd::parse_ota(line, n);
    TEST_ASSERT_TRUE(args.valid);
    TEST_ASSERT_EQUAL_STRING_LEN("https://example.com/firmware.bin", args.path, args.path_len);
}

/// Без аргументов — подсказка, а не «понял как получилось».
void test_ota_without_args_is_help()
{
    const char* text = nullptr;
    size_t len = 0;
    TEST_ASSERT_EQUAL(
        static_cast<int>(serialcmd::Kind::Help), static_cast<int>(serialcmd::parse("ota", 3, &text, &len)));
    TEST_ASSERT_EQUAL(
        static_cast<int>(serialcmd::Kind::Help), static_cast<int>(serialcmd::parse("ota check", 9, &text, &len)));
    TEST_ASSERT_EQUAL(
        static_cast<int>(serialcmd::Kind::Help), static_cast<int>(serialcmd::parse("ota start", 9, &text, &len)));
}

/// `check … yes` — опечатка, а не запись: проверять вместо записи было бы
/// сюрпризом не в ту сторону.
void test_ota_check_with_yes_is_rejected()
{
    const char* line = "ota check /firmware.bin yes";
    const serialcmd::OtaArgs args = serialcmd::parse_ota(line, strlen(line));
    TEST_ASSERT_FALSE(args.valid);
}

/// `ota check` не должен ломать обычный вопрос, начинающийся с «ota».
void test_ota_prefix_word_is_a_question()
{
    const char* text = nullptr;
    size_t len = 0;
    const auto kind = serialcmd::parse("ask otarius", 11, &text, &len);
    TEST_ASSERT_EQUAL(static_cast<int>(serialcmd::Kind::Ask), static_cast<int>(kind));
    TEST_ASSERT_EQUAL_STRING_LEN("otarius", text, len);
}

/// `ota releases` — список релизов с GitHub, без аргументов.
void test_ota_releases()
{
    const char* text = nullptr;
    size_t len = 0;
    TEST_ASSERT_EQUAL(static_cast<int>(serialcmd::Kind::OtaReleases),
        static_cast<int>(serialcmd::parse("ota releases", 12, &text, &len)));

    // Регистр любой: команду набирают руками.
    TEST_ASSERT_EQUAL(static_cast<int>(serialcmd::Kind::OtaReleases),
        static_cast<int>(serialcmd::parse("OTA Releases", 12, &text, &len)));
}

/// Подсказка знает про релизы: `ota releases` и `ota gh` — единственные
/// команды, которыми проверяют сеть и хеш из ответа GitHub без экрана. Без
/// упоминания в `help` о них не узнать с устройства.
void test_help_mentions_releases()
{
    const char* text = serialcmd::help_text();
    TEST_ASSERT_NOT_NULL(text);
    TEST_ASSERT_NOT_NULL(strstr(text, "ota releases"));
    TEST_ASSERT_NOT_NULL(strstr(text, "ota gh"));
    // Экран обновления в подсказке `screen` тоже должен быть: его проверяют
    // скриптом приёмки, и пропажа имени сломала бы прогон молча.
    TEST_ASSERT_NOT_NULL(strstr(text, "ota"));
}

/// `ota gh <тег> yes` — скачать релиз. Без `yes` — запись не начинается:
/// это тоже запись во флеш, и подтверждение у неё такое же.
void test_ota_gh_requires_yes()
{
    const char* line = "ota gh v1.2.0";
    const size_t n = strlen(line);
    const serialcmd::OtaArgs args = serialcmd::parse_ota(line, n);

    TEST_ASSERT_TRUE(args.valid);
    TEST_ASSERT_TRUE(args.github);
    TEST_ASSERT_TRUE(args.start);
    TEST_ASSERT_FALSE(args.confirmed);
    TEST_ASSERT_EQUAL_STRING_LEN("v1.2.0", args.path, args.path_len);
}

/// `ota gh v1.2.0 yes` — разбор целиком и вид команды.
void test_ota_gh_confirmed()
{
    const char* line = "ota gh v1.2.0 yes";
    const size_t n = strlen(line);
    const char* text = nullptr;
    size_t len = 0;
    TEST_ASSERT_EQUAL(
        static_cast<int>(serialcmd::Kind::OtaGh), static_cast<int>(serialcmd::parse(line, n, &text, &len)));

    const serialcmd::OtaArgs args = serialcmd::parse_ota(line, n);
    TEST_ASSERT_TRUE(args.valid);
    TEST_ASSERT_TRUE(args.github);
    TEST_ASSERT_TRUE(args.confirmed);
    TEST_ASSERT_EQUAL_STRING_LEN("v1.2.0", args.path, args.path_len);
}

/// `ota gh` без тега — подсказка, а не «как-нибудь».
void test_ota_gh_without_tag_is_help()
{
    const char* text = nullptr;
    size_t len = 0;
    TEST_ASSERT_EQUAL(
        static_cast<int>(serialcmd::Kind::Help), static_cast<int>(serialcmd::parse("ota gh", 6, &text, &len)));
    // А `ota gh yes` разбирается как тег «yes» без подтверждения: доказать,
    // что человек имел в виду «забыл тег», нечем. Дальше его остановит
    // отсутствие `yes`, и ответ будет «повторите с подтверждением».
    const serialcmd::OtaArgs args = serialcmd::parse_ota("ota gh yes", 10);
    TEST_ASSERT_TRUE(args.valid);
    TEST_ASSERT_TRUE(args.github);
    TEST_ASSERT_FALSE(args.confirmed);
}

/// `screen ota` открывает экран обновления.
void test_screen_ota()
{
    const char* text = nullptr;
    size_t len = 0;
    TEST_ASSERT_EQUAL(
        static_cast<int>(serialcmd::Kind::Screen), static_cast<int>(serialcmd::parse("screen ota", 10, &text, &len)));
    TEST_ASSERT_EQUAL(static_cast<int>(serialcmd::Screen::Ota), static_cast<int>(serialcmd::parse_screen("ota", 3)));
    TEST_ASSERT_EQUAL(static_cast<int>(serialcmd::Screen::Ota),
        static_cast<int>(serialcmd::parse_screen("обновление", strlen("обновление"))));
}

/// `put begin <файл> <байт> <sha256>` — начало приёма.
void test_put_begin()
{
    const char* line =
        "put begin /firmware.bin 3130864 0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef";
    const size_t n = strlen(line);
    const char* text = nullptr;
    size_t len = 0;
    TEST_ASSERT_EQUAL(
        static_cast<int>(serialcmd::Kind::PutBegin), static_cast<int>(serialcmd::parse(line, n, &text, &len)));

    const serialcmd::PutArgs args = serialcmd::parse_put(line, n);
    TEST_ASSERT_TRUE(args.valid);
    TEST_ASSERT_EQUAL(static_cast<int>(serialcmd::PutArgs::Step::Begin), static_cast<int>(args.step));
    TEST_ASSERT_EQUAL_UINT(3130864u, static_cast<unsigned>(args.total));
    TEST_ASSERT_EQUAL_STRING_LEN("/firmware.bin", args.path, args.path_len);
    TEST_ASSERT_EQUAL_size_t(64, args.sha256_len);
}

/// Без хеша — отказ: принять файл и не суметь проверить его целость значит
/// узнать о битой передаче только при запуске.
void test_put_begin_requires_sha()
{
    const char* line = "put begin /firmware.bin 3130864";
    TEST_ASSERT_FALSE(serialcmd::parse_put(line, strlen(line)).valid);

    const char* short_sha = "put begin /firmware.bin 3130864 0123456";
    TEST_ASSERT_FALSE(serialcmd::parse_put(short_sha, strlen(short_sha)).valid);

    const char* bad_sha =
        "put begin /firmware.bin 3130864 0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdeg";
    TEST_ASSERT_FALSE(serialcmd::parse_put(bad_sha, strlen(bad_sha)).valid);
}

/// Без размера — тоже отказ: «конец файла» тогда определить нечем.
void test_put_begin_requires_size()
{
    const char* line = "put begin /firmware.bin abc 0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef";
    TEST_ASSERT_FALSE(serialcmd::parse_put(line, strlen(line)).valid);

    const char* negative =
        "put begin /firmware.bin -5 0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef";
    TEST_ASSERT_FALSE(serialcmd::parse_put(negative, strlen(negative)).valid);
}

/// `put data` — порция base64 как есть.
void test_put_data()
{
    const char* line = "put data Zm9vYmFy";
    const size_t n = strlen(line);
    TEST_ASSERT_EQUAL(
        static_cast<int>(serialcmd::Kind::PutData), static_cast<int>(serialcmd::parse(line, n, nullptr, nullptr)));

    const serialcmd::PutArgs args = serialcmd::parse_put(line, n);
    TEST_ASSERT_TRUE(args.valid);
    TEST_ASSERT_EQUAL(static_cast<int>(serialcmd::PutArgs::Step::Data), static_cast<int>(args.step));
    TEST_ASSERT_EQUAL_STRING_LEN("Zm9vYmFy", args.data, args.data_len);
}

/// `put data` без данных — не команда.
void test_put_data_without_payload()
{
    TEST_ASSERT_FALSE(serialcmd::parse_put("put data", 8).valid);
    TEST_ASSERT_FALSE(serialcmd::parse_put("put data   ", 11).valid);
}

/// `put end` — конец приёма.
void test_put_end()
{
    TEST_ASSERT_EQUAL(
        static_cast<int>(serialcmd::Kind::PutEnd), static_cast<int>(serialcmd::parse("put end", 7, nullptr, nullptr)));
    TEST_ASSERT_TRUE(serialcmd::parse_put("put end", 7).valid);
}

/// `put end` с лишним словом — опечатка, а не «закончить».
void test_put_end_with_extra_word_is_rejected()
{
    TEST_ASSERT_FALSE(serialcmd::parse_put("put end now", 11).valid);
}

/// `put` не ломает обычный вопрос, начинающийся с «put».
void test_put_prefix_word_is_a_question()
{
    const char* text = nullptr;
    size_t len = 0;
    const auto kind = serialcmd::parse("ask put away", 12, &text, &len);
    TEST_ASSERT_EQUAL(static_cast<int>(serialcmd::Kind::Ask), static_cast<int>(kind));
    TEST_ASSERT_EQUAL_STRING_LEN("put away", text, len);
}

/// Незнакомый шаг — не команда.
void test_put_unknown_step()
{
    TEST_ASSERT_EQUAL(static_cast<int>(serialcmd::Kind::Unknown),
        static_cast<int>(serialcmd::parse("put flush", 9, nullptr, nullptr)));
}

/// Размер порции должен влезать в строку Serial с заголовком `put data `.
void test_put_chunk_fits_serial_line()
{
    TEST_ASSERT_TRUE(serialcmd::kPutChunk > 0);
    TEST_ASSERT_TRUE(serialcmd::kPutChunk <= 1024);
    // base64 растёт на 4/3.
    TEST_ASSERT_TRUE(serialcmd::kPutChunk * 4 / 3 + 20 <= 1024);
}

/// Подмена процента заряда: `batt 5` — проверка порогов без часов разрядки.
void test_batt_accepts_percent()
{
    const auto kind = serialcmd::parse("batt 5", 6, nullptr, nullptr);
    TEST_ASSERT_EQUAL_INT(static_cast<int>(serialcmd::Kind::Battery), static_cast<int>(kind));

    const serialcmd::BattArgs a = serialcmd::parse_batt("batt 5", 6);
    TEST_ASSERT_TRUE(a.valid);
    TEST_ASSERT_FALSE(a.auto_restore);
    TEST_ASSERT_EQUAL_INT(5, a.percent);

    // Границы диапазона: 0 и 100 — законные проценты.
    TEST_ASSERT_EQUAL_INT(0, serialcmd::parse_batt("batt 0", 6).percent);
    const serialcmd::BattArgs max = serialcmd::parse_batt("batt 100", 8);
    TEST_ASSERT_TRUE(max.valid);
    TEST_ASSERT_EQUAL_INT(100, max.percent);

    // Пробелы перед числом не мешают: команду набирают руками.
    TEST_ASSERT_EQUAL_INT(20, serialcmd::parse_batt("batt   20", 9).percent);
}

/// `batt auto` возвращает настоящее измерение.
void test_batt_auto_restores()
{
    const serialcmd::BattArgs a = serialcmd::parse_batt("batt auto", 9);
    TEST_ASSERT_TRUE(a.valid);
    TEST_ASSERT_TRUE(a.auto_restore);

    // Регистр не важен, как у остальных команд.
    const serialcmd::BattArgs b = serialcmd::parse_batt("BATT AUTO", 9);
    TEST_ASSERT_TRUE(b.valid);
    TEST_ASSERT_TRUE(b.auto_restore);
}

/// Мусор в аргументе — не команда: подменять заряд по опечатке нельзя.
void test_batt_rejects_bad_input()
{
    // Без аргумента.
    TEST_ASSERT_FALSE(serialcmd::parse_batt("batt", 4).valid);
    TEST_ASSERT_FALSE(serialcmd::parse_batt("batt   ", 7).valid);

    // Больше 100 %, отрицательный, со знаком или мусором в хвосте.
    TEST_ASSERT_FALSE(serialcmd::parse_batt("batt 101", 8).valid);
    TEST_ASSERT_FALSE(serialcmd::parse_batt("batt -5", 7).valid);
    TEST_ASSERT_FALSE(serialcmd::parse_batt("batt +5", 7).valid);
    TEST_ASSERT_FALSE(serialcmd::parse_batt("batt 5%", 7).valid);
    TEST_ASSERT_FALSE(serialcmd::parse_batt("batt 5 6", 8).valid);

    // Не наша команда вовсе.
    TEST_ASSERT_FALSE(serialcmd::parse_batt("battery 5", 9).valid);
}

/// Слово, начинающееся с «batt», остаётся вопросом модели.
void test_batt_prefix_word_is_a_question()
{
    // Как и `put`: «battery почти села» — вопрос, а не команда. Склеивать такие
    // слова в команду значило бы съесть вопрос читателя.
    const char* text = nullptr;
    size_t len = 0;
    const auto kind = serialcmd::parse("ask battery почти села", 23, &text, &len);
    TEST_ASSERT_EQUAL(static_cast<int>(serialcmd::Kind::Ask), static_cast<int>(kind));
    TEST_ASSERT_EQUAL_STRING_LEN("battery почти села", text, len);
}

/// Подсказка называет команду — иначе о ней никто не узнает.
void test_help_mentions_batt()
{
    TEST_ASSERT_NOT_NULL(strstr(serialcmd::help_text(), "batt"));
    TEST_ASSERT_NOT_NULL(strstr(serialcmd::batt_help_text(), "batt auto"));
}

/// `stt` и `stt end` — запись голосом без клавиатуры (v2.0.0).
void test_stt_commands()
{
    const char* text = nullptr;
    size_t len = 0;

    TEST_ASSERT_EQUAL_INT(
        static_cast<int>(serialcmd::Kind::SttBegin), static_cast<int>(serialcmd::parse("stt", 3, &text, &len)));
    TEST_ASSERT_EQUAL_INT(
        static_cast<int>(serialcmd::Kind::SttEnd), static_cast<int>(serialcmd::parse("stt end", 7, &text, &len)));
    // Регистр не важен, как у остальных команд.
    TEST_ASSERT_EQUAL_INT(
        static_cast<int>(serialcmd::Kind::SttEnd), static_cast<int>(serialcmd::parse("STT END", 7, &text, &len)));

    // Лишнее слово — подсказка, а не молчаливая остановка чужой записи.
    TEST_ASSERT_EQUAL_INT(
        static_cast<int>(serialcmd::Kind::Help), static_cast<int>(serialcmd::parse("stt endx", 8, &text, &len)));
    TEST_ASSERT_EQUAL_INT(
        static_cast<int>(serialcmd::Kind::Help), static_cast<int>(serialcmd::parse("stt что", 7, &text, &len)));
}

/// Слово, начинающееся с «stt», остаётся вопросом модели.
void test_stt_prefix_word_is_a_question()
{
    const char* text = nullptr;
    size_t len = 0;
    const auto kind = serialcmd::parse("ask sttudio рядом", 16, &text, &len);
    TEST_ASSERT_EQUAL_INT(static_cast<int>(serialcmd::Kind::Ask), static_cast<int>(kind));
    TEST_ASSERT_EQUAL_STRING_LEN("sttudio рядом", text, len);
}

/// `say` без текста — озвучить последний ответ, с текстом — ровно его.
void test_say_commands()
{
    const char* text = nullptr;
    size_t len = 0;

    TEST_ASSERT_EQUAL_INT(
        static_cast<int>(serialcmd::Kind::SayAnswer), static_cast<int>(serialcmd::parse("say", 3, &text, &len)));
    TEST_ASSERT_EQUAL_INT(
        static_cast<int>(serialcmd::Kind::SayAnswer), static_cast<int>(serialcmd::parse("say   ", 6, &text, &len)));

    TEST_ASSERT_EQUAL_INT(static_cast<int>(serialcmd::Kind::SayText),
        static_cast<int>(serialcmd::parse("say Проверка синтеза", 19, &text, &len)));
    TEST_ASSERT_EQUAL_STRING_LEN("Проверка синтеза", text, len);
}

/// Слово, начинающееся с «say», остаётся вопросом модели.
void test_say_prefix_word_is_a_question()
{
    const char* text = nullptr;
    size_t len = 0;
    const auto kind = serialcmd::parse("ask sayonara", 12, &text, &len);
    TEST_ASSERT_EQUAL_INT(static_cast<int>(serialcmd::Kind::Ask), static_cast<int>(kind));
    TEST_ASSERT_EQUAL_STRING_LEN("sayonara", text, len);
}

/// `voice` — состояние голоса, ничего не меняет.
void test_voice_status()
{
    const char* text = nullptr;
    size_t len = 0;
    TEST_ASSERT_EQUAL_INT(
        static_cast<int>(serialcmd::Kind::VoiceStatus), static_cast<int>(serialcmd::parse("voice", 5, &text, &len)));
    // «voiceover» — не команда.
    TEST_ASSERT_EQUAL_INT(
        static_cast<int>(serialcmd::Kind::Unknown), static_cast<int>(serialcmd::parse("voiceover", 9, &text, &len)));
}

/// `halluc <текст>` — чистка галлюцинаций: текст уходит в out_text.
void test_halluc_takes_text()
{
    const char* text = nullptr;
    size_t len = 0;
    const auto kind = serialcmd::parse("halluc Продолжение следует", 28, &text, &len);
    TEST_ASSERT_EQUAL_INT(static_cast<int>(serialcmd::Kind::Halluc), static_cast<int>(kind));
    TEST_ASSERT_EQUAL_STRING_LEN("Продолжение следует", text, len);
    // «hallucination» — не команда.
    TEST_ASSERT_EQUAL_INT(static_cast<int>(serialcmd::Kind::Unknown),
        static_cast<int>(serialcmd::parse("hallucination", 13, &text, &len)));
}

/// Подсказка называет голосовые команды.
void test_help_mentions_voice()
{
    const char* h = serialcmd::help_text();
    TEST_ASSERT_NOT_NULL(strstr(h, "stt"));
    TEST_ASSERT_NOT_NULL(strstr(h, "say"));
    TEST_ASSERT_NOT_NULL(strstr(h, "voice"));
    // Шаги экрана «Параметры» для озвучки: иначе о них не узнать с устройства.
    TEST_ASSERT_NOT_NULL(strstr(h, "tts"));
    TEST_ASSERT_NOT_NULL(strstr(h, "vol+1"));
}

/// `key ctrl+e` — синтетическое нажатие: символ «e» с Ctrl.
void test_key_ctrl_char()
{
    const char* text = nullptr;
    size_t len = 0;
    TEST_ASSERT_EQUAL_INT(
        static_cast<int>(serialcmd::Kind::Key), static_cast<int>(serialcmd::parse("key ctrl+e", 10, &text, &len)));

    const serialcmd::KeyArgs k = serialcmd::parse_key("key ctrl+e", 10);
    TEST_ASSERT_TRUE(k.valid);
    TEST_ASSERT_NOT_NULL(k.text);
    TEST_ASSERT_EQUAL_size_t(1, k.text_len);
    TEST_ASSERT_EQUAL_CHAR('e', k.text[0]);
    TEST_ASSERT_TRUE(k.ctrl);
    TEST_ASSERT_FALSE(k.alt);
    TEST_ASSERT_FALSE(k.shift);
    TEST_ASSERT_EQUAL_INT(static_cast<int>(keymap::Special::None), static_cast<int>(k.special));
}

/// Спецклавиша словом: `key esc` — Escape без модификаторов.
void test_key_special()
{
    const serialcmd::KeyArgs esc = serialcmd::parse_key("key esc", 7);
    TEST_ASSERT_TRUE(esc.valid);
    TEST_ASSERT_NULL(esc.text);
    TEST_ASSERT_EQUAL_INT(static_cast<int>(keymap::Special::Escape), static_cast<int>(esc.special));

    const serialcmd::KeyArgs enter = serialcmd::parse_key("key enter", 9);
    TEST_ASSERT_TRUE(enter.valid);
    TEST_ASSERT_EQUAL_INT(static_cast<int>(keymap::Special::Enter), static_cast<int>(enter.special));

    // Длинная запись — та же клавиша.
    const serialcmd::KeyArgs escape = serialcmd::parse_key("key escape", 10);
    TEST_ASSERT_TRUE(escape.valid);
    TEST_ASSERT_EQUAL_INT(static_cast<int>(keymap::Special::Escape), static_cast<int>(escape.special));
}

/// Модификаторы в любом порядке, спецклавиша стрелкой.
void test_key_modifiers_any_order()
{
    const serialcmd::KeyArgs up = serialcmd::parse_key("key alt+up", 10);
    TEST_ASSERT_TRUE(up.valid);
    TEST_ASSERT_TRUE(up.alt);
    TEST_ASSERT_FALSE(up.ctrl);
    TEST_ASSERT_EQUAL_INT(static_cast<int>(keymap::Special::Up), static_cast<int>(up.special));

    const serialcmd::KeyArgs tab = serialcmd::parse_key("key alt+ctrl+tab", 16);
    TEST_ASSERT_TRUE(tab.valid);
    TEST_ASSERT_TRUE(tab.alt);
    TEST_ASSERT_TRUE(tab.ctrl);
    TEST_ASSERT_EQUAL_INT(static_cast<int>(keymap::Special::Tab), static_cast<int>(tab.special));
}

/// Регистр слова команды и модификатора не важен, а сам символ сохраняется как
/// набран: `KEY CTRL+E` — Ctrl с символом «E» (человек сам решил, какой регистр
/// ему нужен, и подменять его молча нельзя).
void test_key_case_insensitive()
{
    const serialcmd::KeyArgs k = serialcmd::parse_key("KEY CTRL+E", 10);
    TEST_ASSERT_TRUE(k.valid);
    TEST_ASSERT_TRUE(k.ctrl);
    TEST_ASSERT_NOT_NULL(k.text);
    TEST_ASSERT_EQUAL_CHAR('E', k.text[0]);
}

/// Кириллица как есть: `key ctrl+у` — Ctrl+E в ЙЦУКЕН, два байта в utf8.
void test_key_cyrillic()
{
    const char line[] = "key ctrl+у";
    const serialcmd::KeyArgs k = serialcmd::parse_key(line, sizeof(line) - 1);
    TEST_ASSERT_TRUE(k.valid);
    TEST_ASSERT_TRUE(k.ctrl);
    TEST_ASSERT_NOT_NULL(k.text);
    TEST_ASSERT_EQUAL_size_t(2, k.text_len);
    TEST_ASSERT_EQUAL_HEX8(0xD1, static_cast<unsigned char>(k.text[0]));
}

/// Не команда: без клавиши, с пустым словом, с незнакомым модификатором или
/// спецклавишей. «key» — не то, где стоит угадывать.
void test_key_rejects_garbage()
{
    TEST_ASSERT_FALSE(serialcmd::parse_key("key", 3).valid);
    TEST_ASSERT_FALSE(serialcmd::parse_key("key ", 4).valid);
    TEST_ASSERT_FALSE(serialcmd::parse_key("key ctrl+", 9).valid);
    TEST_ASSERT_FALSE(serialcmd::parse_key("key meta+e", 10).valid);
    TEST_ASSERT_FALSE(serialcmd::parse_key("key f13", 7).valid);
    // Слишком длинный «символ» в utf8[5] не влезет.
    TEST_ASSERT_FALSE(serialcmd::parse_key("key abcde", 9).valid);
}

/// «keyboard» — не команда key, а обычное слово: оно уйдёт в Unknown, а не
/// нажмёт клавишу.
void test_key_prefix_word_is_not_key()
{
    const char* text = nullptr;
    size_t len = 0;
    TEST_ASSERT_EQUAL_INT(
        static_cast<int>(serialcmd::Kind::Unknown), static_cast<int>(serialcmd::parse("keyboard", 8, &text, &len)));
}

/// `soft` — состояние панели; подкоманды режима и нажатий.
void test_soft_state_and_modes()
{
    const char* text = nullptr;
    size_t len = 0;

    const int kind = static_cast<int>(serialcmd::Kind::Soft);
    TEST_ASSERT_EQUAL_INT(kind, static_cast<int>(serialcmd::parse("soft", 4, &text, &len)));
    TEST_ASSERT_EQUAL_INT(kind, static_cast<int>(serialcmd::parse("soft   ", 7, &text, &len)));

    TEST_ASSERT_EQUAL_INT(
        static_cast<int>(serialcmd::SoftArgs::Step::State), static_cast<int>(serialcmd::parse_soft("soft", 4).step));
    TEST_ASSERT_EQUAL_INT(static_cast<int>(serialcmd::SoftArgs::Step::Full),
        static_cast<int>(serialcmd::parse_soft("soft full", 9).step));
    TEST_ASSERT_EQUAL_INT(
        static_cast<int>(serialcmd::SoftArgs::Step::Bar), static_cast<int>(serialcmd::parse_soft("SOFT BAR", 8).step));
    TEST_ASSERT_TRUE(serialcmd::parse_soft("soft full", 9).valid);
}

/// `soft tap <x> <y>` — тап по координатам панели.
void test_soft_tap()
{
    const serialcmd::SoftArgs a = serialcmd::parse_soft("soft tap 100 700", 16);
    TEST_ASSERT_TRUE(a.valid);
    TEST_ASSERT_EQUAL_INT(static_cast<int>(serialcmd::SoftArgs::Step::Tap), static_cast<int>(a.step));
    TEST_ASSERT_EQUAL_INT(100, a.x);
    TEST_ASSERT_EQUAL_INT(700, a.y);

    // Лишние пробелы не мешают.
    const serialcmd::SoftArgs b = serialcmd::parse_soft("soft  tap  12   34", 18);
    TEST_ASSERT_TRUE(b.valid);
    TEST_ASSERT_EQUAL_INT(12, b.x);
    TEST_ASSERT_EQUAL_INT(34, b.y);

    // Одно число — не тап: угадывать координату незачем.
    TEST_ASSERT_FALSE(serialcmd::parse_soft("soft tap 100", 12).valid);
    TEST_ASSERT_FALSE(serialcmd::parse_soft("soft tap", 8).valid);
    TEST_ASSERT_FALSE(serialcmd::parse_soft("soft tap x y", 12).valid);
}

/// `soft press <подпись>` — нажатие клавиши по подписи.
void test_soft_press()
{
    const serialcmd::SoftArgs a = serialcmd::parse_soft("soft press Сохранить", 20);
    TEST_ASSERT_TRUE(a.valid);
    TEST_ASSERT_EQUAL_INT(static_cast<int>(serialcmd::SoftArgs::Step::Press), static_cast<int>(a.step));
    TEST_ASSERT_EQUAL_INT(9, static_cast<int>(a.label_len));
    TEST_ASSERT_EQUAL_STRING_LEN("Сохранить", a.label, a.label_len);

    // Подпись может быть и одной буквой.
    const serialcmd::SoftArgs b = serialcmd::parse_soft("soft press й", 14);
    TEST_ASSERT_TRUE(b.valid);
    TEST_ASSERT_EQUAL_STRING_LEN("й", b.label, b.label_len);

    // Без подписи — не команда.
    TEST_ASSERT_FALSE(serialcmd::parse_soft("soft press", 10).valid);
}

/// `soft action <n>` и `soft arrow <имя>`.
void test_soft_action_and_arrow()
{
    const serialcmd::SoftArgs a = serialcmd::parse_soft("soft action 0", 13);
    TEST_ASSERT_TRUE(a.valid);
    TEST_ASSERT_EQUAL_INT(static_cast<int>(serialcmd::SoftArgs::Step::Action), static_cast<int>(a.step));
    TEST_ASSERT_EQUAL_INT(0, a.index);

    TEST_ASSERT_EQUAL_INT(5, serialcmd::parse_soft("soft action 5", 13).index);
    // Мусор в хвосте: «soft action 1 два» не должен нажать первую кнопку.
    TEST_ASSERT_FALSE(serialcmd::parse_soft("soft action 1 два", 15).valid);
    TEST_ASSERT_FALSE(serialcmd::parse_soft("soft action", 11).valid);

    const serialcmd::SoftArgs l = serialcmd::parse_soft("soft arrow left", 15);
    TEST_ASSERT_TRUE(l.valid);
    TEST_ASSERT_EQUAL_INT(static_cast<int>(serialcmd::SoftArgs::Step::Arrow), static_cast<int>(l.step));
    TEST_ASSERT_EQUAL_INT(0, l.arrow);
    TEST_ASSERT_EQUAL_INT(1, serialcmd::parse_soft("soft arrow up", 13).arrow);
    TEST_ASSERT_EQUAL_INT(2, serialcmd::parse_soft("soft arrow down", 15).arrow);
    TEST_ASSERT_EQUAL_INT(3, serialcmd::parse_soft("soft arrow right", 16).arrow);
    TEST_ASSERT_FALSE(serialcmd::parse_soft("soft arrow sideways", 19).valid);
}

/// «soft mode» и «soft pixels» — без аргументов; лишнее слово — промах.
void test_soft_mode_and_pixels()
{
    const serialcmd::SoftArgs m = serialcmd::parse_soft("soft mode", 9);
    TEST_ASSERT_TRUE(m.valid);
    TEST_ASSERT_EQUAL_INT(static_cast<int>(serialcmd::SoftArgs::Step::Mode), static_cast<int>(m.step));

    const serialcmd::SoftArgs px = serialcmd::parse_soft("soft pixels", 11);
    TEST_ASSERT_TRUE(px.valid);
    TEST_ASSERT_EQUAL_INT(static_cast<int>(serialcmd::SoftArgs::Step::Pixels), static_cast<int>(px.step));

    // Лишний аргумент — не «mode чего-то», а промах: молча угадывать нельзя.
    TEST_ASSERT_FALSE(serialcmd::parse_soft("soft mode 1", 11).valid);
    TEST_ASSERT_FALSE(serialcmd::parse_soft("soft pixels all", 15).valid);
}

/// Незнакомый шаг — подсказка, а не молчаливое «понял как получилось».
void test_soft_rejects_unknown_step()
{
    const char* text = nullptr;
    size_t len = 0;
    TEST_ASSERT_EQUAL_INT(
        static_cast<int>(serialcmd::Kind::Help), static_cast<int>(serialcmd::parse("soft blue", 9, &text, &len)));
    TEST_ASSERT_FALSE(serialcmd::parse_soft("soft blue", 9).valid);
}

/// Слово, начинающееся с «soft», остаётся вопросом модели.
void test_soft_prefix_word_is_not_soft()
{
    const char* text = nullptr;
    size_t len = 0;
    TEST_ASSERT_EQUAL_INT(
        static_cast<int>(serialcmd::Kind::Unknown), static_cast<int>(serialcmd::parse("softly", 6, &text, &len)));
}

/// Подсказка называет команду.
void test_help_mentions_soft()
{
    TEST_ASSERT_NOT_NULL(strstr(serialcmd::help_text(), "soft"));
    TEST_ASSERT_NOT_NULL(strstr(serialcmd::soft_help_text(), "soft press"));
}

/// `c6` без аргументов — только версии, ничего не пишет.
void test_c6_status_only()
{
    const auto kind = serialcmd::parse("c6", 2, nullptr, nullptr);
    TEST_ASSERT_EQUAL_INT(static_cast<int>(serialcmd::Kind::C6Status), static_cast<int>(kind));
    // Регистр не важен, как и у остальных команд.
    TEST_ASSERT_EQUAL_INT(
        static_cast<int>(serialcmd::Kind::C6Status), static_cast<int>(serialcmd::parse("C6", 2, nullptr, nullptr)));

    const serialcmd::C6Args a = serialcmd::parse_c6("c6", 2);
    TEST_ASSERT_TRUE(a.valid);
    TEST_ASSERT_FALSE(a.start);
    TEST_ASSERT_NULL(a.path);
}

/// `c6 update <файл>` без `yes` разбирается, но подтверждения нет: main по
/// этому флагу откажет. Проверяется именно разбор, а не решение.
void test_c6_update_needs_yes()
{
    const char* line = "c6 update /esp32c6.bin";
    const serialcmd::C6Args a = serialcmd::parse_c6(line, strlen(line));
    TEST_ASSERT_TRUE(a.valid);
    TEST_ASSERT_TRUE(a.start);
    TEST_ASSERT_FALSE(a.confirmed);
    TEST_ASSERT_EQUAL_size_t(12, a.path_len);
    TEST_ASSERT_EQUAL_STRING_LEN("/esp32c6.bin", a.path, a.path_len);

    TEST_ASSERT_EQUAL_INT(static_cast<int>(serialcmd::Kind::C6Update),
        static_cast<int>(serialcmd::parse(line, strlen(line), nullptr, nullptr)));
}

/// Полная форма: путь и `yes`.
void test_c6_update_with_yes()
{
    const char* line = "c6 update /esp32c6.bin yes";
    const serialcmd::C6Args a = serialcmd::parse_c6(line, strlen(line));
    TEST_ASSERT_TRUE(a.valid);
    TEST_ASSERT_TRUE(a.start);
    TEST_ASSERT_TRUE(a.confirmed);
    TEST_ASSERT_EQUAL_STRING_LEN("/esp32c6.bin", a.path, a.path_len);

    // Регистр путей не трогаем: карта чувствительна к нему, и «/ESP32C6.BIN» —
    // это другой файл, а не тот же.
    const char* upper = "c6 update /ESP32C6.BIN YES";
    const serialcmd::C6Args b = serialcmd::parse_c6(upper, strlen(upper));
    TEST_ASSERT_TRUE(b.valid);
    TEST_ASSERT_TRUE(b.confirmed);
    TEST_ASSERT_EQUAL_STRING_LEN("/ESP32C6.BIN", b.path, b.path_len);
}

/// Мусор после пути — не команда: молча писать во флеш сопроцессора нельзя.
void test_c6_rejects_garbage()
{
    TEST_ASSERT_FALSE(serialcmd::parse_c6("c6 fast", 7).valid);
    TEST_ASSERT_FALSE(serialcmd::parse_c6("c6 update", 9).valid);
    TEST_ASSERT_FALSE(serialcmd::parse_c6("c6 update /a.bin maybe", 21).valid);
    TEST_ASSERT_EQUAL_INT(
        static_cast<int>(serialcmd::Kind::Help), static_cast<int>(serialcmd::parse("c6 fast", 7, nullptr, nullptr)));
}

/// Слово, начинающееся с «c6», остаётся вопросом модели.
void test_c6_prefix_word_is_a_question()
{
    const char* text = nullptr;
    size_t len = 0;
    TEST_ASSERT_EQUAL_INT(
        static_cast<int>(serialcmd::Kind::Unknown), static_cast<int>(serialcmd::parse("c60", 3, &text, &len)));
}

/// Подсказка называет команду.
void test_help_mentions_c6()
{
    TEST_ASSERT_NOT_NULL(strstr(serialcmd::help_text(), "c6 update"));
    TEST_ASSERT_NOT_NULL(strstr(serialcmd::c6_help_text(), "c6 update"));
}

/// `rm <файл>` без `yes` разбирается, но не подтверждён: main по этому флагу
/// откажет. Проверяется разбор, а не решение.
void test_rm_needs_yes()
{
    const char* line = "rm /esp32c6.bin";
    const serialcmd::RmArgs a = serialcmd::parse_rm(line, strlen(line));
    TEST_ASSERT_TRUE(a.valid);
    TEST_ASSERT_FALSE(a.confirmed);
    TEST_ASSERT_EQUAL_size_t(12, a.path_len);
    TEST_ASSERT_EQUAL_STRING_LEN("/esp32c6.bin", a.path, a.path_len);

    TEST_ASSERT_EQUAL_INT(static_cast<int>(serialcmd::Kind::Rm),
        static_cast<int>(serialcmd::parse(line, strlen(line), nullptr, nullptr)));
}

/// Полная форма: путь и `yes`. Регистр слова не важен, путь — важен.
void test_rm_with_yes()
{
    const char* line = "rm /c6_badhash.bin yes";
    const serialcmd::RmArgs a = serialcmd::parse_rm(line, strlen(line));
    TEST_ASSERT_TRUE(a.valid);
    TEST_ASSERT_TRUE(a.confirmed);
    TEST_ASSERT_EQUAL_STRING_LEN("/c6_badhash.bin", a.path, a.path_len);

    const char* upper = "rm /ESP32C6.BIN YES";
    const serialcmd::RmArgs b = serialcmd::parse_rm(upper, strlen(upper));
    TEST_ASSERT_TRUE(b.valid);
    TEST_ASSERT_TRUE(b.confirmed);
    TEST_ASSERT_EQUAL_STRING_LEN("/ESP32C6.BIN", b.path, b.path_len);
}

/// Мусор после пути — не команда: удаление необратимо, угадывать нельзя.
void test_rm_rejects_garbage()
{
    TEST_ASSERT_FALSE(serialcmd::parse_rm("rm", 2).valid);
    TEST_ASSERT_FALSE(serialcmd::parse_rm("rm /a.bin maybe", 15).valid);
    TEST_ASSERT_FALSE(serialcmd::parse_rm("rmdir /a", 8).valid);
    TEST_ASSERT_FALSE(serialcmd::parse_rm("rmx /a", 6).valid);

    // Незнакомая форма отвечает подсказкой, а не молчанием.
    TEST_ASSERT_EQUAL_INT(
        static_cast<int>(serialcmd::Kind::Help), static_cast<int>(serialcmd::parse("rm", 2, nullptr, nullptr)));
    TEST_ASSERT_EQUAL_INT(static_cast<int>(serialcmd::Kind::Help),
        static_cast<int>(serialcmd::parse("rm /a.bin maybe", 15, nullptr, nullptr)));
}

/// Слово, начинающееся с «rm», остаётся вопросом модели.
void test_rm_prefix_word_is_a_question()
{
    const char* text = nullptr;
    size_t len = 0;
    TEST_ASSERT_EQUAL_INT(
        static_cast<int>(serialcmd::Kind::Unknown), static_cast<int>(serialcmd::parse("rmi", 3, &text, &len)));
}

/// Подсказка называет команду и предупреждает о `yes`.
void test_help_mentions_rm()
{
    TEST_ASSERT_NOT_NULL(strstr(serialcmd::help_text(), "rm <файл>"));
    TEST_ASSERT_NOT_NULL(strstr(serialcmd::rm_help_text(), "rm <файл>"));
    TEST_ASSERT_NOT_NULL(strstr(serialcmd::rm_help_text(), "yes"));
}

/// Защита служебного не зависит от регистра: FAT32 регистронезависима, и
/// `/NOTES/inbox/x` — тот же файл, что `/notes/inbox/x`. Этот обход сработал
/// на плате 15.12.2026: `.sha256` в `/notes` удалился, хотя обещано, что
/// `/notes` не удаляется никогда.
void test_rm_protected_case_insensitive()
{
    TEST_ASSERT_TRUE(serialcmd::rm_is_protected("/config.json"));
    TEST_ASSERT_TRUE(serialcmd::rm_is_protected("/Config.JSON"));
    TEST_ASSERT_TRUE(serialcmd::rm_is_protected("/notes"));
    TEST_ASSERT_TRUE(serialcmd::rm_is_protected("/NOTES"));
    TEST_ASSERT_TRUE(serialcmd::rm_is_protected("/NOTES/inbox/test_scroll.md.sha256"));
    TEST_ASSERT_TRUE(serialcmd::rm_is_protected("/Notes/a/b/c.md"));
    TEST_ASSERT_TRUE(serialcmd::rm_is_protected("/chats"));
    TEST_ASSERT_TRUE(serialcmd::rm_is_protected("/CHATS/chat-1.jsonl"));

    // Граница каталога и обычные файлы: не защищены.
    TEST_ASSERT_FALSE(serialcmd::rm_is_protected("/notes2/x.md"));
    TEST_ASSERT_FALSE(serialcmd::rm_is_protected("/chats2/x"));
    TEST_ASSERT_FALSE(serialcmd::rm_is_protected("/config.json.bak"));
    TEST_ASSERT_FALSE(serialcmd::rm_is_protected("/firmware.bin"));
    TEST_ASSERT_FALSE(serialcmd::rm_is_protected("/esp32c6.bin"));
    TEST_ASSERT_FALSE(serialcmd::rm_is_protected(nullptr));
    TEST_ASSERT_FALSE(serialcmd::rm_is_protected("config.json"));
}

int main(int, char**)
{
    UNITY_BEGIN();
    RUN_TEST(test_ask_basic);
    RUN_TEST(test_ask_case_insensitive_command);
    RUN_TEST(test_short_form);
    RUN_TEST(test_leading_spaces_trimmed);
    RUN_TEST(test_inner_spaces_kept);
    RUN_TEST(test_trailing_cr_trimmed);
    RUN_TEST(test_empty_is_none);
    RUN_TEST(test_bare_text_is_unknown);
    RUN_TEST(test_ask_without_text_is_help);
    RUN_TEST(test_help);
    RUN_TEST(test_help_prefix_is_not_help);
    RUN_TEST(test_thread);
    RUN_TEST(test_wifi_switch);
    RUN_TEST(test_wifi_without_argument_is_help);
    RUN_TEST(test_wifi_prefix_is_not_command);
    RUN_TEST(test_help_mentions_wifi);
    RUN_TEST(test_api_address);
    RUN_TEST(test_api_without_address_is_help);
    RUN_TEST(test_api_prefix_is_not_api);
    RUN_TEST(test_tz_zone);
    RUN_TEST(test_tz_without_argument_is_help);
    RUN_TEST(test_tz_prefix_is_not_tz);
    RUN_TEST(test_help_mentions_tz);
    RUN_TEST(test_screen_names);
    RUN_TEST(test_screen_without_name_is_help);
    RUN_TEST(test_screen_prefix_is_not_screen);
    RUN_TEST(test_help_mentions_screen);
    RUN_TEST(test_parse_screen_rejects_garbage);
    RUN_TEST(test_ask_prefix_is_not_ask);
    RUN_TEST(test_null_line);
    RUN_TEST(test_cyrillic_whole_question);
    RUN_TEST(test_single_char_question);
    RUN_TEST(test_parse_new_thread);
    RUN_TEST(test_parse_save_answer);
    RUN_TEST(test_screen_settings);
    RUN_TEST(test_screen_reminders);
    RUN_TEST(test_parse_dev_step);
    RUN_TEST(test_ota_status);
    RUN_TEST(test_ota_check);
    RUN_TEST(test_ota_start_requires_yes);
    RUN_TEST(test_ota_start_confirmed);
    RUN_TEST(test_ota_check_https);
    RUN_TEST(test_ota_without_args_is_help);
    RUN_TEST(test_ota_check_with_yes_is_rejected);
    RUN_TEST(test_ota_prefix_word_is_a_question);
    RUN_TEST(test_ota_releases);
    RUN_TEST(test_help_mentions_releases);
    RUN_TEST(test_ota_gh_requires_yes);
    RUN_TEST(test_ota_gh_confirmed);
    RUN_TEST(test_ota_gh_without_tag_is_help);
    RUN_TEST(test_screen_ota);
    RUN_TEST(test_put_begin);
    RUN_TEST(test_put_begin_requires_sha);
    RUN_TEST(test_put_begin_requires_size);
    RUN_TEST(test_put_data);
    RUN_TEST(test_put_data_without_payload);
    RUN_TEST(test_put_end);
    RUN_TEST(test_put_end_with_extra_word_is_rejected);
    RUN_TEST(test_put_prefix_word_is_a_question);
    RUN_TEST(test_put_unknown_step);
    RUN_TEST(test_put_chunk_fits_serial_line);
    RUN_TEST(test_batt_accepts_percent);
    RUN_TEST(test_batt_auto_restores);
    RUN_TEST(test_batt_rejects_bad_input);
    RUN_TEST(test_batt_prefix_word_is_a_question);
    RUN_TEST(test_help_mentions_batt);
    RUN_TEST(test_stt_commands);
    RUN_TEST(test_stt_prefix_word_is_a_question);
    RUN_TEST(test_say_commands);
    RUN_TEST(test_say_prefix_word_is_a_question);
    RUN_TEST(test_voice_status);
    RUN_TEST(test_halluc_takes_text);
    RUN_TEST(test_help_mentions_voice);
    RUN_TEST(test_key_ctrl_char);
    RUN_TEST(test_key_special);
    RUN_TEST(test_key_modifiers_any_order);
    RUN_TEST(test_key_case_insensitive);
    RUN_TEST(test_key_cyrillic);
    RUN_TEST(test_key_rejects_garbage);
    RUN_TEST(test_key_prefix_word_is_not_key);
    RUN_TEST(test_soft_state_and_modes);
    RUN_TEST(test_soft_tap);
    RUN_TEST(test_soft_press);
    RUN_TEST(test_soft_action_and_arrow);
    RUN_TEST(test_soft_mode_and_pixels);
    RUN_TEST(test_soft_rejects_unknown_step);
    RUN_TEST(test_soft_prefix_word_is_not_soft);
    RUN_TEST(test_help_mentions_soft);
    RUN_TEST(test_c6_status_only);
    RUN_TEST(test_c6_update_needs_yes);
    RUN_TEST(test_c6_update_with_yes);
    RUN_TEST(test_c6_rejects_garbage);
    RUN_TEST(test_c6_prefix_word_is_a_question);
    RUN_TEST(test_help_mentions_c6);
    RUN_TEST(test_rm_needs_yes);
    RUN_TEST(test_rm_with_yes);
    RUN_TEST(test_rm_rejects_garbage);
    RUN_TEST(test_rm_prefix_word_is_a_question);
    RUN_TEST(test_help_mentions_rm);
    RUN_TEST(test_rm_protected_case_insensitive);
    return UNITY_END();
}
