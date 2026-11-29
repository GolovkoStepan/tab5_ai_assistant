// Разбор списка релизов GitHub. См. util/releases.h.
//
// Две неочевидные вещи, из-за которых этот файл выглядит сложнее, чем «взять
// поле из JSON»:
//
//  1. **Фильтр по полям обязателен.** Ответ на двадцать релизов — 167 КБ
//     (измерено на нашем репозитории 29.11.2026), и без фильтра ArduinoJson
//     построил бы дерево на весь объём: на Таб5 это 80–120 КБ из кучи, которую
//     одновременно нужна TLS. С фильтром аллоцируются только нужные поля, и
//     дерево живёт недолго — в локальной области видимости.
//
//  2. **Отбрасывание опасно тихо.** Если релизов больше, чем мест в списке,
//     это надо считать (`dropped`), а не просто перестать читать: иначе
//     «список из двадцати» и «список из двадцати, а на деле сорока» выглядят
//     одинаково, и нужная версия может «исчезнуть» без причины.

#include "util/releases.h"

#include <ArduinoJson.h>
#include <stdio.h>
#include <string.h>

#include "util/ota_image.h"
#include "util/sha256_text.h"

namespace github {
namespace {

/// Скопировать строку с обрезкой по границе UTF-8.
///
/// Имя релиза и тег приходят от чужого сервера: обрезка посреди русского
/// символа дала бы на экране «квадратик» вместо конца строки.
void copy_text(char* dst, size_t cap, const char* src)
{
    if (dst == nullptr || cap == 0) return;
    dst[0] = '\0';
    if (src == nullptr) return;

    const size_t n = strlen(src);
    if (n < cap) {
        memcpy(dst, src, n + 1);
        return;
    }
    size_t cut = cap - 1;
    while (cut > 0 && (static_cast<unsigned char>(src[cut]) & 0xC0) == 0x80)
        --cut;
    memcpy(dst, src, cut);
    dst[cut] = '\0';
}

/// Версия из тега: `v1.2.0` → `1.2.0`.
///
/// Ведущая `v` — соглашение этого проекта (SemVer-теги `vX.Y.Z`), а не
/// требование GitHub: у чужого репозитория тегов без неё не меньше. Поэтому
/// снимаем `v`/`V`, если она есть, и не считаем её ошибкой, если её нет.
void version_from_tag(const char* tag, char* out, size_t out_len)
{
    if (out == nullptr || out_len == 0) return;
    out[0] = '\0';
    if (tag == nullptr) return;

    const char* p = tag;
    if (*p == 'v' || *p == 'V') ++p;
    copy_text(out, out_len, p);
}

/// Разобрать `sha256:…` из поля `digest`.
///
/// Формат — `<алгоритм>:<hex>`, сейчас только `sha256`. Другие алгоритмы
/// пропускаем: `sha512` не подойдёт `Update.setSHA256`, а подставлять хеш
/// другого размера вместо нужного — это «проверка есть», которой нет.
bool parse_digest(const char* digest, char* out)
{
    if (digest == nullptr || out == nullptr) return false;
    constexpr const char* kPrefix = "sha256:";
    constexpr size_t kPrefixLen = 7;
    if (strncmp(digest, kPrefix, kPrefixLen) != 0) return false;
    return sha256text::normalize(digest + kPrefixLen, strlen(digest + kPrefixLen), out);
}

/// Дата из `published_at`: `2026-11-29T08:37:12Z` → `2026-11-29`.
void date_from_published(const char* iso, char* out, size_t out_len)
{
    if (out == nullptr || out_len == 0) return;
    out[0] = '\0';
    if (iso == nullptr) return;
    // Первая десятка символов — и есть дата, если формат тот. Проверяем длину:
    // иначе `copy_text` запишет хвост мусора.
    if (strlen(iso) < 10) return;
    copy_text(out, out_len, iso);
    if (strlen(out) > 10) out[10] = '\0';
}

/// Отложенная запись: разобрали релиз, но годится ли он — выясняется после
/// проверки ассета. Отдельная структура нужна, чтобы непригодный релиз не
/// занимал место в `items`: список на экране — выбор «что записать», и строка,
/// которую записать нельзя, там только мешает.
struct Draft {
    Release release;
};

/// Запомнить непригодный релиз: в `items` не кладём, но самый свежий из них
/// помним — иначе пустой список выглядит как «GitHub не ответил».
///
/// Порядок в ответе GitHub — от новых к старым, поэтому первый встреченный
/// непригодный и есть самый свежий: перезаписывать не надо.
void skip_release(List& out, const Draft& d)
{
    ++out.skipped;
    if (out.latest_tag[0] != '\0') return;
    copy_text(out.latest_tag, sizeof(out.latest_tag), d.release.tag);
    copy_text(out.latest_reason, sizeof(out.latest_reason), d.release.reason);
    // Пригодный ещё не встретился — значит, этот релиз новее их всех. Флаг
    // нужен, чтобы верхняя строка списка не читалась как «последняя версия».
    out.latest_is_newer = (out.count == 0);
}

}  // namespace

bool check_version(const char* version, char* reason, size_t reason_len)
{
    if (reason != nullptr && reason_len > 0) reason[0] = '\0';

    bool ok = false;
    const int cmp = ota::compare_versions(version, kMinVersion, &ok);
    if (!ok) {
        if (reason != nullptr && reason_len > 0) snprintf(reason, reason_len, "версия из тега не разобралась");
        return false;
    }
    if (cmp < 0) {
        if (reason != nullptr && reason_len > 0)
            snprintf(reason, reason_len, "образ собран до %s — не для обновления с устройства", kMinVersion);
        return false;
    }
    return true;
}

void list_note(const List& list, char* out, size_t out_len, bool* truncated)
{
    if (truncated != nullptr) *truncated = false;
    if (out == nullptr || out_len == 0) return;
    out[0] = '\0';

    // Дописать кусок и заметить, если он не влез. Длину считаем заранее:
    // `snprintf` обрезает молча, и обрезанный хвост выглядит как обычный конец
    // фразы — именно так «не для обновления с устройства» превратилось в «не
    // для обновления с устро».
    //
    // Не влез — пишем сколько влезает, по границе UTF-8: пустая подпись хуже
    // короткой, а половинка буквы (`0xD1` без второй половины) — это «квадратик»
    // в конце строки.
    const auto put = [&](const char* text) {
        const size_t used = strlen(out);
        const size_t need = strlen(text);
        if (used + need + 1 <= out_len) {
            memcpy(out + used, text, need + 1);
            return;
        }
        if (truncated != nullptr) *truncated = true;

        size_t room = out_len - 1 - used;
        while (room > 0 && (static_cast<unsigned char>(text[room]) & 0xC0) == 0x80)
            --room;
        // Хвостовой пробел после обрезки выглядит как обрубок, а не как конец
        // фразы: «…v1.1.0 ·» уже намекает, что дальше что-то было, а «…v1.1.0 »
        // — просто висящий пробел.
        while (room > 0 && text[room - 1] == ' ')
            --room;
        memcpy(out + used, text, room);
        out[used + room] = '\0';
    };

    // Два `snprintf` вместо одного с переменным числом аргументов: у «есть что
    // записать» и «записать нечего» разный набор подстановок, и общая строка
    // формата читалась бы как шифр.
    //
    // 96, а не 64: тег бывает длиной до `kMaxTagLen - 1` (32 байта), и
    // «последняя версия <32 байта> · » — это 67 байт. В буфере на 64 `snprintf`
    // обрезал бы тег молча, а обрезанный тег в подписи неотличим от настоящего.
    char head[96];
    if (list.count > 0) {
        snprintf(head, sizeof(head), "версий для записи: %u%s", static_cast<unsigned>(list.count),
            list.dropped > 0 ? " · список урезан" : "");
        put(head);
        // Отброшенный релиз новее всех показанных — сказать об этом надо здесь
        // же. Иначе верхняя строка списка читается как «самая свежая», хотя на
        // GitHub есть свежее, и записать её с устройства нельзя.
        if (list.latest_is_newer && list.latest_tag[0] != '\0') {
            snprintf(head, sizeof(head), " · новее %s записать нельзя", list.latest_tag);
            put(head);
        }
    } else if (list.latest_tag[0] != '\0') {
        snprintf(head, sizeof(head), "последняя версия %s · ", list.latest_tag);
        put(head);
        put(list.latest_reason);
    } else {
        put("релизов нет");
    }

    // Проверка «строка обрезана» — не перестраховка: `snprintf` обрезает молча,
    // и молчание это выглядит как нормальный конец фразы. Прибавляем, а не
    // присваиваем: `put` уже мог заметить обрезку, и стирать его вывод нельзя —
    // именно так флаг и терялся, пока не поймали тестом.
    if (truncated != nullptr && strlen(out) + 1 >= out_len) *truncated = true;
}

bool parse(const char* json, size_t len, List& out, char* err, size_t err_len)
{
    out = List{};
    if (err != nullptr && err_len > 0) err[0] = '\0';

    if (json == nullptr || len == 0) {
        if (err != nullptr && err_len > 0) snprintf(err, err_len, "пустой ответ");
        return false;
    }

    // Фильтр описывает, что оставить: набор полей релиза и по одному полю из
    // ассетов. Массив описывается **по индексу `0`**, а не звёздочкой: в
    // разборе ArduinoJson элемент массива берёт фильтр `filter[0]`, и
    // `"*"` на корневом массиве отбросил бы весь ответ («ответ не список
    // релизов» на верном JSON — проверено тестом). `"*"` внутри объекта
    // работает как «всё, что не описано»: у GitHub в ассетах лежат ещё `id`,
    // `node_id`, `uploader`, `created_at` — они не нужны.
    JsonDocument filter;
    filter[0]["tag_name"] = true;
    filter[0]["name"] = true;
    filter[0]["published_at"] = true;
    filter[0]["draft"] = true;
    filter[0]["prerelease"] = true;
    JsonObject asset = filter[0]["assets"][0].to<JsonObject>();
    asset["name"] = true;
    asset["size"] = true;
    asset["browser_download_url"] = true;
    asset["digest"] = true;

    JsonDocument doc;
    const DeserializationError e =
        deserializeJson(doc, json, len, DeserializationOption::Filter(filter), DeserializationOption::NestingLimit(12));
    if (e) {
        if (err != nullptr && err_len > 0) snprintf(err, err_len, "ответ не разобрался: %s", e.c_str());
        return false;
    }

    JsonArrayConst arr = doc.as<JsonArrayConst>();
    if (arr.isNull()) {
        // Ответ не массивом — это ошибка, и самая частая: `403` с телом
        // `{"message":"API rate limit exceeded…"}` при исчерпанном лимите
        // (60 запросов в час без ключа). Само поле `message` фильтр не
        // сохраняет: он описан для массива, а дерево под объект пришлось бы
        // строить вторым разбором. Точный код ответа знает `hw`, здесь —
        // причина и подсказка, куда смотреть.
        if (err != nullptr && err_len > 0)
            snprintf(err, err_len, "GitHub ответил не списком релизов (возможно, исчерпан лимит запросов)");
        return false;
    }

    for (JsonObjectConst r : arr) {
        // Черновики и предварительные пропускаем молча: они не для людей.
        // Считать их `dropped` неправильно — «список урезан» это про место.
        if (r["draft"] | false) continue;
        if (r["prerelease"] | false) continue;

        // Раньше `usable` сбрасывается явно: элементы массива создаются
        // заново, но не полагаемся на это — «можно писать» слишком дорогое
        // поле, чтобы оставлять его на инициализацию.
        Draft d;
        d.release.usable = false;
        copy_text(d.release.tag, sizeof(d.release.tag), r["tag_name"] | "");
        copy_text(d.release.name, sizeof(d.release.name), r["name"] | "");
        date_from_published(r["published_at"] | "", d.release.date, sizeof(d.release.date));
        version_from_tag(d.release.tag, d.release.version, sizeof(d.release.version));

        // Ассет образа: `assets[].name` заканчивается на `.bin`. Ищем именно
        // его, а не берём первый: в релизе рядом лежат `.elf` (29 МиБ — больше
        // слота) и в будущем может появиться что угодно ещё.
        JsonArrayConst assets = r["assets"].as<JsonArrayConst>();
        bool found = false;
        for (JsonObjectConst a : assets) {
            const char* name = a["name"] | "";
            const size_t n = strlen(name);
            if (n < 5 || strcmp(name + n - 4, ".bin") != 0) continue;

            copy_text(d.release.asset, sizeof(d.release.asset), name);
            copy_text(d.release.url, sizeof(d.release.url), a["browser_download_url"] | "");
            d.release.size = a["size"] | static_cast<size_t>(0);

            // Размер против слота проверяется здесь же: качать 3 МиБ, чтобы
            // потом узнать «больше слота», — это минуты на 20 КиБ/с.
            if (d.release.size > ota::kSlotBytes) {
                snprintf(d.release.reason, sizeof(d.release.reason), "образ больше слота");
            } else {
                parse_digest(a["digest"] | "", d.release.sha256);
            }
            found = true;
            break;
        }

        if (!found) {
            snprintf(d.release.reason, sizeof(d.release.reason), "в релизе нет файла образа");
        } else if (d.release.url[0] == '\0') {
            snprintf(d.release.reason, sizeof(d.release.reason), "у файла нет адреса");
        } else if (d.release.reason[0] == '\0') {
            d.release.usable = check_version(d.release.version, d.release.reason, sizeof(d.release.reason));
        }

        if (!d.release.usable) {
            skip_release(out, d);
            continue;
        }

        // Место проверяем только для пригодных: непригодные его не занимают,
        // поэтому длинный хвост старых релизов не съедает `kMaxReleases`.
        if (out.count >= kMaxReleases) {
            ++out.dropped;
            continue;
        }
        out.items[out.count++] = d.release;
    }

    return true;
}

}  // namespace github
