/*
 * Тесты списка релизов GitHub: разбор ответа API и правила «годится ли образ».
 *
 * Что здесь закрывается:
 *   - форма ответа из живого API (снята 29.11.2026): вложенные объекты,
 *     `digest` с префиксом `sha256:`, дата в `published_at`;
 *   - выбор ассета: `.bin`, а не первый попавшийся (в релизе рядом `.elf`
 *     на 29 МиБ — больше слота);
 *   - отбрасывание черновиков и предварительных;
 *   - непригодные релизы не попадают в список, но самый свежий из них
 *     запоминается с причиной: 1.1.0 записать нельзя — её образ не несёт
 *     своего описателя;
 *   - `dropped`: список длиннее памяти не должен выглядеть полным;
 *   - ошибки: не JSON, `message` от GitHub (лимит запросов), пустой ответ.
 */

#include <unity.h>

#include <stdio.h>
#include <string.h>

#include "util/releases.h"

void setUp(void) {}
void tearDown(void) {}

// Ответ API в том виде, в каком он приходит: посторонние поля оставлены
// намеренно — фильтр разбора должен их игнорировать, а не падать на них.
static const char* kJson =
    R"J([
  {"url":"https://api.github.com/repos/o/r/releases/1","id":1,
   "author":{"login":"github-actions[bot]","type":"Bot"},"immutable":false,
   "tag_name":"v1.2.0","name":"v1.2.0","draft":false,"prerelease":false,
   "created_at":"2026-11-29T08:37:12Z","published_at":"2026-11-29T08:40:02Z",
   "assets":[
     {"url":"https://api.github.com/x","id":10,"name":"tab5-ai-assistant-v1.2.0.elf",
      "size":29384372,"browser_download_url":"https://github.com/o/r/releases/download/v1.2.0/tab5-ai-assistant-v1.2.0.elf",
      "digest":"sha256:bb6540f8b4de566a5ef6e85084dfafd738c20a363fdd4852377d413da01a7081"},
     {"url":"https://api.github.com/y","id":11,"name":"tab5-ai-assistant-v1.2.0.bin",
      "size":3136288,"browser_download_url":"https://github.com/o/r/releases/download/v1.2.0/tab5-ai-assistant-v1.2.0.bin",
      "digest":"sha256:769DA2F5B03DC37E449F9D69D6A87F30D00AC9FBD9730DB29204C0BB773BE14C"}
   ]},
  {"url":"https://api.github.com/repos/o/r/releases/2","id":2,
   "tag_name":"v1.1.0","name":"Настройки и быт","draft":false,"prerelease":false,
   "published_at":"2026-11-27T18:24:20Z",
   "assets":[
     {"name":"tab5-ai-assistant-v1.1.0.bin","size":3103792,
      "browser_download_url":"https://github.com/o/r/releases/download/v1.1.0/tab5-ai-assistant-v1.1.0.bin",
      "digest":"sha256:769da2f5b03dc37e449f9d69d6a87f30d00ac9fbd9730db29204c0bb773be14c"}
   ]},
  {"url":"https://api.github.com/repos/o/r/releases/3","id":3,
   "tag_name":"v1.3.0","name":"черновик","draft":true,"prerelease":false,
   "published_at":"2026-11-30T10:00:00Z",
   "assets":[{"name":"x-v1.3.0.bin","size":100,
      "browser_download_url":"https://github.com/o/r/releases/download/v1.3.0/x-v1.3.0.bin"}]},
  {"url":"https://api.github.com/repos/o/r/releases/4","id":4,
   "tag_name":"v1.3.0-rc1","name":"предварительный","draft":false,"prerelease":true,
   "published_at":"2026-11-30T11:00:00Z",
   "assets":[{"name":"x.bin","size":100,
      "browser_download_url":"https://github.com/o/r/releases/download/v1.3.0-rc1/x.bin"}]}
])J";

void test_parses_real_shape()
{
    github::List list;
    char err[96] = {};
    TEST_ASSERT_TRUE_MESSAGE(github::parse(kJson, strlen(kJson), list, err, sizeof(err)), err);

    // Черновик и предварительный отброшены молча, а 1.1.0 — как непригодный:
    // в списке остаётся один релиз, который правда можно записать.
    TEST_ASSERT_EQUAL_UINT(1, list.count);
    TEST_ASSERT_EQUAL_UINT(0, list.dropped);
    TEST_ASSERT_EQUAL_UINT(1, list.skipped);
}

void test_first_is_usable_release()
{
    github::List list;
    github::parse(kJson, strlen(kJson), list, nullptr, 0);

    const github::Release& r = list.items[0];
    TEST_ASSERT_EQUAL_STRING("v1.2.0", r.tag);
    TEST_ASSERT_EQUAL_STRING("1.2.0", r.version);
    TEST_ASSERT_EQUAL_STRING("2026-11-29", r.date);
    TEST_ASSERT_TRUE(r.usable);
    TEST_ASSERT_EQUAL_STRING("", r.reason);
}

void test_picks_bin_not_elf()
{
    github::List list;
    github::parse(kJson, strlen(kJson), list, nullptr, 0);

    // `.elf` лежит первым и весит 29 МиБ: взять его значило бы «образ больше
    // слота» на каждом релизе.
    const github::Release& r = list.items[0];
    TEST_ASSERT_EQUAL_STRING("tab5-ai-assistant-v1.2.0.bin", r.asset);
    TEST_ASSERT_EQUAL_UINT(3136288, r.size);
    TEST_ASSERT_EQUAL_STRING("https://github.com/o/r/releases/download/v1.2.0/tab5-ai-assistant-v1.2.0.bin", r.url);
}

void test_digest_normalized_to_lowercase()
{
    github::List list;
    github::parse(kJson, strlen(kJson), list, nullptr, 0);

    // GitHub отдаёт хеш как есть, а `Update.setSHA256` ждёт своё; регистр
    // приводим здесь, чтобы в `hw` не было второго места с этим правилом.
    TEST_ASSERT_EQUAL_STRING("769da2f5b03dc37e449f9d69d6a87f30d00ac9fbd9730db29204c0bb773be14c", list.items[0].sha256);
}

void test_old_release_skipped_but_named()
{
    github::List list;
    github::parse(kJson, strlen(kJson), list, nullptr, 0);

    // 1.1.0 в список не попала: записать её нельзя, а серая строка мешала
    // выбирать. Но тег и причина сохранены — иначе, когда пригодных релизов
    // нет вовсе, экран сказал бы «списка нет» вместо «последняя версия есть,
    // но не для этого устройства».
    TEST_ASSERT_EQUAL_STRING("v1.1.0", list.latest_tag);
    TEST_ASSERT_NOT_NULL(strstr(list.latest_reason, "1.2.0"));
    for (size_t i = 0; i < list.count; ++i)
        TEST_ASSERT_NOT_EQUAL(0, strcmp("v1.1.0", list.items[i].tag));
}

void test_all_unusable_reports_latest()
{
    // Наш сегодняшний случай: единственный релиз (1.1.0) записать нельзя.
    // Список пуст, но не «сломан»: видно, какой релиз последний и почему нет.
    static const char* json =
        R"J([{"tag_name":"v1.1.0","assets":[{"name":"a.bin","size":100,
             "browser_download_url":"https://h/a.bin"}]}])J";
    github::List list;
    TEST_ASSERT_TRUE(github::parse(json, strlen(json), list, nullptr, 0));
    TEST_ASSERT_EQUAL_UINT(0, list.count);
    TEST_ASSERT_EQUAL_UINT(1, list.skipped);
    TEST_ASSERT_EQUAL_STRING("v1.1.0", list.latest_tag);
    TEST_ASSERT_NOT_NULL(strstr(list.latest_reason, "1.2.0"));
}

void test_latest_is_newest_not_last()
{
    // Порядок GitHub — от новых к старым. Самый свежий непригодный должен
    // остаться в `latest_tag`, а не затереться следующим: иначе экран назовёт
    // старую версию «последней».
    static const char* json =
        R"J([{"tag_name":"v1.1.0","assets":[{"name":"a.bin","size":100,
              "browser_download_url":"https://h/a.bin"}]},
             {"tag_name":"v0.5.0","assets":[{"name":"b.bin","size":100,
              "browser_download_url":"https://h/b.bin"}]}])J";
    github::List list;
    TEST_ASSERT_TRUE(github::parse(json, strlen(json), list, nullptr, 0));
    TEST_ASSERT_EQUAL_UINT(0, list.count);
    TEST_ASSERT_EQUAL_UINT(2, list.skipped);
    TEST_ASSERT_EQUAL_STRING("v1.1.0", list.latest_tag);
}

void test_missing_digest_is_empty_not_garbage()
{
    github::List list;
    github::parse(kJson, strlen(kJson), list, nullptr, 0);
    // У черновика digest не задан, и в список он не попал вовсе. Проверяем
    // отдельно: релиз без digest бывает (поле появилось не сразу).
    static const char* json =
        R"J([{"tag_name":"v1.2.0","draft":false,"prerelease":false,
             "assets":[{"name":"a.bin","size":100,"browser_download_url":"https://h/a.bin"}]}])J";
    TEST_ASSERT_TRUE(github::parse(json, strlen(json), list, nullptr, 0));
    TEST_ASSERT_EQUAL_UINT(1, list.count);
    TEST_ASSERT_EQUAL_STRING("", list.items[0].sha256);
    // Без хеша образ всё равно пригоден: `hw/ota` честно скажет, что
    // целостность не проверена, вместо того чтобы запретить обновление.
    TEST_ASSERT_TRUE(list.items[0].usable);
}

void test_digest_of_other_algorithm_ignored()
{
    github::List list;
    static const char* json =
        R"J([{"tag_name":"v1.2.0","assets":[{"name":"a.bin","size":100,
             "browser_download_url":"https://h/a.bin","digest":"md5:abc"}]}])J";
    TEST_ASSERT_TRUE(github::parse(json, strlen(json), list, nullptr, 0));
    TEST_ASSERT_EQUAL_STRING("", list.items[0].sha256);
}

void test_oversized_asset_skipped()
{
    github::List list;
    static const char* json =
        R"J([{"tag_name":"v1.2.0","assets":[{"name":"a.bin","size":7000000,
             "browser_download_url":"https://h/a.bin"}]}])J";
    TEST_ASSERT_TRUE(github::parse(json, strlen(json), list, nullptr, 0));
    // Не годится — значит, и в списке ему не место.
    TEST_ASSERT_EQUAL_UINT(0, list.count);
    TEST_ASSERT_EQUAL_STRING("v1.2.0", list.latest_tag);
    TEST_ASSERT_NOT_NULL(strstr(list.latest_reason, "слота"));
}

void test_release_without_bin_skipped()
{
    github::List list;
    static const char* json =
        R"J([{"tag_name":"v1.2.0","assets":[{"name":"a.elf","size":100,
             "browser_download_url":"https://h/a.elf"}]}])J";
    TEST_ASSERT_TRUE(github::parse(json, strlen(json), list, nullptr, 0));
    TEST_ASSERT_EQUAL_UINT(0, list.count);
    TEST_ASSERT_EQUAL_STRING("v1.2.0", list.latest_tag);
    TEST_ASSERT_NOT_NULL(strstr(list.latest_reason, "нет файла"));
}

void test_dropped_counted()
{
    // Двадцать один ПРИГОДНЫЙ релиз при двадцати местах: последний не влезает,
    // и это видно по счётчику, а не теряется молча.
    char json[8192];
    int n = 0;
    n += snprintf(json + n, sizeof(json) - n, "[");
    for (int i = 0; i < static_cast<int>(github::kMaxReleases) + 1; ++i) {
        n += snprintf(json + n, sizeof(json) - n,
            "%s{\"tag_name\":\"v1.2.%d\",\"assets\":[{\"name\":\"a.bin\",\"size\":100,"
            "\"browser_download_url\":\"https://h/a%d.bin\"}]}",
            i == 0 ? "" : ",", i, i);
    }
    snprintf(json + n, sizeof(json) - n, "]");

    github::List list;
    TEST_ASSERT_TRUE(github::parse(json, strlen(json), list, nullptr, 0));
    TEST_ASSERT_EQUAL_UINT(github::kMaxReleases, list.count);
    TEST_ASSERT_EQUAL_UINT(1, list.dropped);
}

void test_unusable_do_not_take_places()
{
    // Двадцать пять старых релизов и один пригодный в конце: если бы
    // непригодные занимали места, пригодный не влез бы вовсе. Именно так и
    // было бы, проверяй мы место до проверки годности.
    char json[16384];
    int n = 0;
    n += snprintf(json + n, sizeof(json) - n, "[");
    for (int i = 0; i < 25; ++i) {
        n += snprintf(json + n, sizeof(json) - n,
            "{\"tag_name\":\"v0.%d.0\",\"assets\":[{\"name\":\"a.bin\",\"size\":100,"
            "\"browser_download_url\":\"https://h/a%d.bin\"}]},",
            i, i);
    }
    n += snprintf(json + n, sizeof(json) - n,
        "{\"tag_name\":\"v1.2.0\",\"assets\":[{\"name\":\"g.bin\",\"size\":100,"
        "\"browser_download_url\":\"https://h/g.bin\"}]}]");

    github::List list;
    TEST_ASSERT_TRUE(github::parse(json, strlen(json), list, nullptr, 0));
    TEST_ASSERT_EQUAL_UINT(1, list.count);
    TEST_ASSERT_EQUAL_UINT(25, list.skipped);
    TEST_ASSERT_EQUAL_UINT(0, list.dropped);
    TEST_ASSERT_EQUAL_STRING("v1.2.0", list.items[0].tag);
    // «Последняя» — самая свежая из непригодных, то есть первая в ответе. Она
    // новее единственного пригодного, и об этом надо сказать: иначе v1.2.0 в
    // списке прочитается как последняя версия.
    TEST_ASSERT_EQUAL_STRING("v0.0.0", list.latest_tag);
    TEST_ASSERT_TRUE(list.latest_is_newer);
}

void test_newer_unusable_is_flagged()
{
    // Пригодная 1.2.0, а выше неё — непригодная 1.3.0 (в релизе только `.elf`,
    // файла образа нет): список непустой, но верхняя строка в нём не последняя
    // версия проекта.
    static const char* json =
        R"J([{"tag_name":"v1.3.0","assets":[{"name":"a.elf","size":100,
              "browser_download_url":"https://h/a.elf"}]},
             {"tag_name":"v1.2.0","assets":[{"name":"b.bin","size":100,
              "browser_download_url":"https://h/b.bin"}]}])J";
    github::List list;
    TEST_ASSERT_TRUE(github::parse(json, strlen(json), list, nullptr, 0));
    TEST_ASSERT_EQUAL_UINT(1, list.count);
    TEST_ASSERT_EQUAL_STRING("v1.2.0", list.items[0].tag);
    TEST_ASSERT_EQUAL_STRING("v1.3.0", list.latest_tag);
    TEST_ASSERT_TRUE(list.latest_is_newer);
}

void test_older_unusable_not_flagged()
{
    // Обратный случай: над пригодной 1.2.0 ничего нет, а 1.1.0 ниже — она
    // новее не делает. Флаг должен молчать, иначе подпись пугала бы зря.
    static const char* json =
        R"J([{"tag_name":"v1.2.0","assets":[{"name":"b.bin","size":100,
              "browser_download_url":"https://h/b.bin"}]},
             {"tag_name":"v1.1.0","assets":[{"name":"a.bin","size":100,
              "browser_download_url":"https://h/a.bin"}]}])J";
    github::List list;
    TEST_ASSERT_TRUE(github::parse(json, strlen(json), list, nullptr, 0));
    TEST_ASSERT_EQUAL_UINT(1, list.count);
    TEST_ASSERT_EQUAL_STRING("v1.1.0", list.latest_tag);
    TEST_ASSERT_FALSE(list.latest_is_newer);
}

void test_rate_limit_message_explained()
{
    // Ответ не массивом — почти всегда `403` при исчерпанном лимите запросов.
    // Объяснение должно на это намекать, а не говорить «неверный формат».
    github::List list;
    char err[160] = {};
    static const char* json = R"J({"message":"API rate limit exceeded for 1.2.3.4."})J";
    TEST_ASSERT_FALSE(github::parse(json, strlen(json), list, err, sizeof(err)));
    TEST_ASSERT_EQUAL_UINT(0, list.count);
    TEST_ASSERT_NOT_NULL(strstr(err, "лимит"));
}

void test_broken_json_rejected()
{
    github::List list;
    char err[160] = {};
    TEST_ASSERT_FALSE(github::parse("{не json", 8, list, err, sizeof(err)));
    TEST_ASSERT_TRUE(err[0] != '\0');
}

void test_empty_response_rejected()
{
    github::List list;
    char err[96] = {};
    TEST_ASSERT_FALSE(github::parse(nullptr, 0, list, err, sizeof(err)));
    TEST_ASSERT_EQUAL_UINT(0, list.count);
}

void test_compare_versions_used_for_gate()
{
    // 1.0.0 тоже старше 1.2.0, а 1.10.0 — новее: проверка числовая, не
    // строковая, иначе «1.10.0» оказалась бы старее «1.9.0».
    char reason[96];
    TEST_ASSERT_FALSE(github::check_version("1.0.0", reason, sizeof(reason)));
    TEST_ASSERT_TRUE(github::check_version("1.2.0", reason, sizeof(reason)));
    TEST_ASSERT_TRUE(github::check_version("1.10.0", reason, sizeof(reason)));
    TEST_ASSERT_TRUE(github::check_version("2.0.0", reason, sizeof(reason)));
    TEST_ASSERT_FALSE(github::check_version("мусор", reason, sizeof(reason)));
}

void test_note_lists_usable_count()
{
    github::List list;
    TEST_ASSERT_TRUE(github::parse(kJson, strlen(kJson), list, nullptr, 0));
    char note[224];
    bool cut = false;
    github::list_note(list, note, sizeof(note), &cut);
    TEST_ASSERT_EQUAL_STRING("версий для записи: 1", note);
    TEST_ASSERT_FALSE(cut);
}

void test_note_names_latest_when_nothing_usable()
{
    static const char* json =
        R"J([{"tag_name":"v1.1.0","assets":[{"name":"a.bin","size":100,
             "browser_download_url":"https://h/a.bin"}]}])J";
    github::List list;
    TEST_ASSERT_TRUE(github::parse(json, strlen(json), list, nullptr, 0));

    char note[224];
    bool cut = false;
    github::list_note(list, note, sizeof(note), &cut);

    // Полная фраза, а не обрубок: на плате читалось «не для обновления с
    // устро», потому что подпись не влезала в прежний буфер `list_note[128]`.
    TEST_ASSERT_EQUAL_STRING("последняя версия v1.1.0 · образ собран до 1.2.0 — не для обновления с устройства", note);
    TEST_ASSERT_FALSE(cut);
}

void test_note_warns_about_newer_skipped()
{
    // Пригодная 1.2.0 есть, а 1.3.0 выше неё записать нельзя: подпись должна
    // сказать, что верхняя строка списка — не последняя версия проекта.
    static const char* json =
        R"J([{"tag_name":"v1.3.0","assets":[{"name":"a.elf","size":100,
              "browser_download_url":"https://h/a.elf"}]},
             {"tag_name":"v1.2.0","assets":[{"name":"b.bin","size":100,
              "browser_download_url":"https://h/b.bin"}]}])J";
    github::List list;
    TEST_ASSERT_TRUE(github::parse(json, strlen(json), list, nullptr, 0));

    char note[224];
    bool cut = false;
    github::list_note(list, note, sizeof(note), &cut);
    TEST_ASSERT_EQUAL_STRING("версий для записи: 1 · новее v1.3.0 записать нельзя", note);
    TEST_ASSERT_FALSE(cut);
}

void test_note_reports_truncation()
{
    // Маленький буфер — подпись обязана сказать, что не влезла, а не сделать
    // вид, что фраза закончилась.
    static const char* json =
        R"J([{"tag_name":"v1.1.0","assets":[{"name":"a.bin","size":100,
             "browser_download_url":"https://h/a.bin"}]}])J";
    github::List list;
    TEST_ASSERT_TRUE(github::parse(json, strlen(json), list, nullptr, 0));

    char note[40];
    bool cut = false;
    github::list_note(list, note, sizeof(note), &cut);
    TEST_ASSERT_TRUE(cut);
    // И при этом не рвёт UTF-8 посреди буквы: `note` — валидная строка.
    TEST_ASSERT_TRUE(strlen(note) < sizeof(note));
    TEST_ASSERT_EQUAL_STRING("последняя версия v1.1.0", note);
}

void test_note_long_tag_not_cut()
{
    // Тег бывает до 32 байт (`kMaxTagLen - 1`). В буфере `head[64]` строка
    // «последняя версия <32 байта> · » (67 байт) обрезалась бы молча, и
    // обрезанный тег в подписи неотличим от настоящего.
    static const char* json =
        R"J([{"tag_name":"v1.1.0-rc.1234567890123456789","assets":[{"name":"a.bin","size":100,
             "browser_download_url":"https://h/a.bin"}]}])J";
    github::List list;
    TEST_ASSERT_TRUE(github::parse(json, strlen(json), list, nullptr, 0));

    char note[224];
    bool cut = false;
    github::list_note(list, note, sizeof(note), &cut);
    TEST_ASSERT_FALSE(cut);
    TEST_ASSERT_EQUAL_STRING(
        "последняя версия v1.1.0-rc.1234567890123456789 · образ собран до 1.2.0 — не для обновления с устройства",
        note);
}

void test_note_empty_list()
{
    github::List list;
    char note[224];
    bool cut = false;
    github::list_note(list, note, sizeof(note), &cut);
    TEST_ASSERT_EQUAL_STRING("релизов нет", note);
    TEST_ASSERT_FALSE(cut);
}

int main(int, char**)
{
    UNITY_BEGIN();
    RUN_TEST(test_parses_real_shape);
    RUN_TEST(test_first_is_usable_release);
    RUN_TEST(test_picks_bin_not_elf);
    RUN_TEST(test_digest_normalized_to_lowercase);
    RUN_TEST(test_old_release_skipped_but_named);
    RUN_TEST(test_all_unusable_reports_latest);
    RUN_TEST(test_latest_is_newest_not_last);
    RUN_TEST(test_missing_digest_is_empty_not_garbage);
    RUN_TEST(test_digest_of_other_algorithm_ignored);
    RUN_TEST(test_oversized_asset_skipped);
    RUN_TEST(test_release_without_bin_skipped);
    RUN_TEST(test_dropped_counted);
    RUN_TEST(test_unusable_do_not_take_places);
    RUN_TEST(test_newer_unusable_is_flagged);
    RUN_TEST(test_older_unusable_not_flagged);
    RUN_TEST(test_rate_limit_message_explained);
    RUN_TEST(test_broken_json_rejected);
    RUN_TEST(test_empty_response_rejected);
    RUN_TEST(test_note_lists_usable_count);
    RUN_TEST(test_note_names_latest_when_nothing_usable);
    RUN_TEST(test_note_warns_about_newer_skipped);
    RUN_TEST(test_note_reports_truncation);
    RUN_TEST(test_note_long_tag_not_cut);
    RUN_TEST(test_note_empty_list);
    RUN_TEST(test_compare_versions_used_for_gate);
    return UNITY_END();
}
