// Отсев галлюцинаций распознавания. Подробности —
// include/util/stt_hallucination.h.

#include "util/stt_hallucination.h"

#include <string.h>

namespace stthalluc {
namespace {

/// Пометки, которые составляют текст целиком (или его хвост) слово в слово.
///
/// Все — в нижнем регистре, без пунктуации и с одиночными пробелами: сверка
/// идёт по нормализованной строке (см. normalize).
///
/// Список собран по живым жалобам и открытым обсуждениям Whisper (13.12.2026).
/// Он заведомо неполный — модель генерирует варианты, — но этих фраз хватает
/// на самое частое, а остальное снимает обрезка тишины (`util/audio_trim`).
const char* const kCaptions[] = {
    "продолжение следует",
    "продолжение в следующей серии",
    "спасибо за просмотр",
    "спасибо за внимание",
    "спасибо за субтитры",
    "подпишись на канал",
    "подписывайтесь на канал",
    "ставьте лайки",
    "субтитры сделал dimatorzok",
    "субтитры добавил dimatorzok",
    "субтитры создавал dimatorzok",
    "субтитры подогнал",
    "субтитры подготовил",
    "перевод субтитров",
};

/// Начала титров, после которых идёт имя: «Редактор субтитров А.Синецкая»,
/// «Корректор А.Егорова». Отдельный список, потому что здесь пометка — не весь
/// хвост, а его начало, и остаток (имя) заранее неизвестен.
const char* const kCreditPrefixes[] = {
    "редактор субтитров",
    "корректор",
    "переводчик",
};

/// Прощания, которые Whisper «дописывает» в хвост после настоящей речи.
///
/// Живая жалоба владельца 15.12.2026: «при диктовке голосом он всё равно
/// придумывает, дописывает типа „пока“, хотя я это не произносил». На плате
/// воспроизведено: на записи с громким щелчком в хвосте модель выдала отдельный
/// сегмент «Пока!» (`avg_logprob −0,76`, `compression_ratio 0,53`). Это тот же
/// класс, что титры: модель «закругляет» конец фразы, как в озвучке.
///
/// Правило узкое, чтобы не тронуть сказанное:
///   * режется только хвост после другой речи (pos > 0);
///   * слово в хвосте — ровно прощание целиком, а не его часть;
///   * оно отделено от речи концом предложения (`.` `!` `?` `…`) или написано
///     с заглавной буквы (второй сегмент модели);
///   * «Пока» отдельной фразой — живое слово, его не трогаем, как и «Подожди
///     пока» и «Пока, я перезвоню».
///
/// Так «Подожди пока» и «Пока, я перезвоню» остаются целиком, а
/// «Какая погода в Москве? Пока!» превращается в «Какая погода в Москве».
/// Без точки впереди «Включи свет пока» — живая фраза, где «пока» значит «на
/// время»; срезать её нельзя: потерять сказанное хуже, чем оставить слово.
const char* const kFarewells[] = {
    "пока",
    "пока пока",
    "до встречи",
    "до новых встреч",
    "до свидания",
    "всего доброго",
    "всего хорошего",
};

/// Сколько байт хвоста просматривать: пометки короче 40 байт, 96 — с запасом
/// на пунктуацию и пробелы.
constexpr size_t kTailBytes = 96;

/// Буфер нормализованного хвоста: кириллица не меняет длину, ASCII-регистр
/// тоже, поэтому kTailBytes хватает с запасом на завершающий ноль.
constexpr size_t kNormCap = kTailBytes + 1;

/// Сколько слов может быть в имени после «редактор субтитров»: «М.Лосева» —
/// одно, «Дмитрий Петров» — два. Больше — это уже не титры, а фраза.
constexpr int kMaxNameWords = 2;

/// Предел длины одного слова имени: «А.Синецкая» — 18 байт кириллицей.
constexpr size_t kMaxNameWordBytes = 24;

bool is_space(char c)
{
    return c == ' ' || c == '\t' || c == '\r' || c == '\n';
}

bool is_punct(char c)
{
    return c == '.' || c == ',' || c == '!' || c == '?' || c == '-' || c == ':' || c == ';' || c == '"' || c == '\'' ||
           c == ')' || c == '(';
}

/// Сколько байт занимает многобайтная пунктуация в начале `s`.
///
/// «…» — это E2 80 A6, «—» — E2 80 94, «–» — E2 80 93. По одному байту их не
/// убрать: A6 остался бы висеть на хвосте и мешал бы сверке с пометкой.
/// @return 0, если это не пунктуация
size_t punct_len(const char* s, size_t len)
{
    if (len >= 3 && static_cast<uint8_t>(s[0]) == 0xE2 && static_cast<uint8_t>(s[1]) == 0x80) {
        const uint8_t t = static_cast<uint8_t>(s[2]);
        if (t == 0xA6 || t == 0x94 || t == 0x93) return 3;
    }
    if (len >= 1 && is_punct(s[0])) return 1;
    return 0;
}

/// Заканчивается ли текст знаком конца предложения (после пробелов слева).
///
/// Нужно для пометки в начале: «Продолжение следует. Да» — галлюцинация,
/// «Продолжение следует завтра» — живая речь. Разница ровно в этом знаке.
bool ends_sentence(const char* s, size_t len)
{
    // Пропустить пробелы слева.
    size_t i = 0;
    while (i < len && is_space(s[i]))
        ++i;
    if (i >= len) return false;
    // Многоточие «…» (E2 80 A6) — конец предложения, тире «—» — нет.
    if (len - i >= 3 && static_cast<uint8_t>(s[i]) == 0xE2 && static_cast<uint8_t>(s[i + 1]) == 0x80 &&
        static_cast<uint8_t>(s[i + 2]) == 0xA6) {
        return true;
    }
    // Из однобайтных знаков концом предложения считаем только . ! ? ;
    // запятая, двоеточие и тире — середина фразы.
    return s[i] == '.' || s[i] == '!' || s[i] == '?';
}

/// Убрать с конца пробелы и пунктуацию, вернуть новую длину.
size_t trim_end_punct(const char* text, size_t len)
{
    while (len > 0) {
        if (is_space(text[len - 1])) {
            --len;
            continue;
        }
        // Многобайтовая пунктуация в конце («…», «—», «–»).
        if (len >= 3 && static_cast<uint8_t>(text[len - 3]) == 0xE2 && static_cast<uint8_t>(text[len - 2]) == 0x80) {
            const uint8_t t = static_cast<uint8_t>(text[len - 1]);
            if (t == 0xA6 || t == 0x94 || t == 0x93) {
                len -= 3;
                continue;
            }
        }
        if (is_punct(text[len - 1])) {
            --len;
            continue;
        }
        break;
    }
    return len;
}

/// Привести текст к виду, в котором записаны пометки: нижний регистр,
/// одиночные пробелы, без пунктуации.
///
/// Регистр русских букв в UTF-8 меняется арифметикой над байтами. Заглавные
/// `А..О` — D0 90..9F, их строчные — D0 B0..BF (второй байт +0x20). Заглавные
/// `Р..Я` — D0 A0..AF, а строчные у них уже с другим первым байтом: D1 80..8F
/// (второй −0x20). `Ё` — D0 81, `ё` — D1 91. Длина при этом не меняется,
/// поэтому сравнение с пометками работает побайтно.
///
/// @return длина результата (без завершающего нуля)
size_t normalize(const char* s, size_t len, char* out, size_t cap)
{
    size_t n = 0;
    bool pending_space = false;
    for (size_t i = 0; i < len;) {
        const uint8_t c = static_cast<uint8_t>(s[i]);
        if (is_space(static_cast<char>(c))) {
            pending_space = n > 0;
            ++i;
            continue;
        }
        if (const size_t pl = punct_len(s + i, len - i); pl > 0) {
            i += pl;
            continue;
        }
        if (pending_space && n + 1 < cap) {
            out[n++] = ' ';
        }
        pending_space = false;

        if ((c == 0xD0 || c == 0xD1) && i + 1 < len) {
            const uint8_t b = static_cast<uint8_t>(s[i + 1]);
            if (n + 2 < cap) {
                if (c == 0xD0 && b == 0x81) {
                    out[n++] = static_cast<char>(0xD1);  // Ё
                    out[n++] = static_cast<char>(0x91);
                } else if (c == 0xD0 && b >= 0x90 && b <= 0x9F) {
                    out[n++] = static_cast<char>(0xD0);  // А..О
                    out[n++] = static_cast<char>(b + 0x20);
                } else if (c == 0xD0 && b >= 0xA0 && b <= 0xAF) {
                    out[n++] = static_cast<char>(0xD1);  // Р..Я
                    out[n++] = static_cast<char>(b - 0x20);
                } else {
                    out[n++] = static_cast<char>(c);
                    out[n++] = static_cast<char>(b);
                }
            }
            i += 2;
            continue;
        }
        if (n + 1 < cap) {
            out[n++] = (c >= 'A' && c <= 'Z') ? static_cast<char>(c + ('a' - 'A')) : static_cast<char>(c);
        }
        ++i;
    }
    out[n] = '\0';
    return n;
}

/// Нормализованный хвост прочитан целиком как пометка.
bool is_caption(const char* norm, size_t norm_len)
{
    for (const char* cap : kCaptions) {
        if (strlen(cap) == norm_len && memcmp(norm, cap, norm_len) == 0) return true;
    }
    return false;
}

/// Нормализованный хвост — титры с именем: «редактор субтитров а.синецкая».
///
/// Остаток после пометки должен быть коротким именем (до двух слов), иначе
/// живая фраза «корректор нужен для текста» была бы вырезана как титры.
bool is_credit(const char* norm, size_t norm_len)
{
    for (const char* pref : kCreditPrefixes) {
        const size_t pref_len = strlen(pref);
        if (pref_len > norm_len || memcmp(norm, pref, pref_len) != 0) continue;

        size_t rest = norm_len - pref_len;
        const char* p = norm + pref_len;
        if (rest == 0) return true;  // титры без имени
        if (*p != ' ') continue;     // «корректорша» — не титры
        ++p;
        --rest;

        int words = 0;
        while (rest > 0) {
            const char* sp = static_cast<const char*>(memchr(p, ' ', rest));
            const size_t wlen = sp != nullptr ? static_cast<size_t>(sp - p) : rest;
            if (wlen == 0 || wlen > kMaxNameWordBytes) return false;
            ++words;
            if (words > kMaxNameWords) return false;
            if (sp == nullptr) break;
            rest -= wlen + 1;
            p = sp + 1;
        }
        return true;
    }
    return false;
}

/// Текст целиком обёрнут в звёздочки — это ремарка, а не сказанное.
///
/// Whisper на неразборчивой тишине выдаёт не только титры, но и сценические
/// ремарки: «*выграет музыка*», «*аплодисменты*», «*смех*». Живой прогон
/// 13.12.2026: при пике 14 (2 % шкалы) модель вернула «*выграет музыка*» на
/// тихую фразу. В речи звёздочек не бывает — их никто не произносит, поэтому
/// обёрнутый ими текст заведомо не сказанное.
///
/// Правило узкое, как и у пометок: ремаркой считается фрагмент, который ВЕСЬ
/// стоит между звёздочками. «Включи свет, *пауза*, потом выключи» не режется —
/// там звёздочки вокруг одного слова внутри живой фразы.
bool is_stage_direction(const char* norm, size_t norm_len)
{
    return norm_len >= 3 && norm[0] == '*' && norm[norm_len - 1] == '*';
}

/// Нормализованный фрагмент — ровно одно прощание целиком.
bool is_farewell(const char* norm, size_t norm_len)
{
    for (const char* word : kFarewells) {
        if (strlen(word) == norm_len && memcmp(norm, word, norm_len) == 0) return true;
    }
    return false;
}

/// Заканчивается ли (после пробелов) фрагмент концом предложения.
///
/// Нужно для прощания в хвосте: «Какая погода? Пока!» — дописанное прощание,
/// «Подожди пока» — живая речь, где перед «пока» нет границы предложения.
/// Тире и запятая границей не считаются: «Пока, я перезвоню» — живая речь.
bool ends_with_sentence_end(const char* s, size_t len)
{
    while (len > 0 && is_space(s[len - 1]))
        --len;
    if (len == 0) return false;
    const char c = s[len - 1];
    if (c == '.' || c == '!' || c == '?') return true;
    if (len >= 3 && static_cast<uint8_t>(s[len - 3]) == 0xE2 && static_cast<uint8_t>(s[len - 2]) == 0x80 &&
        static_cast<uint8_t>(s[len - 1]) == 0xA6) {
        return true;  // многоточие «…»
    }
    return false;
}

/// Начинается ли фрагмент (после пробелов) с заглавной буквы — латиница или
/// кириллица.
bool starts_uppercase(const char* s, size_t len)
{
    size_t i = 0;
    while (i < len && is_space(s[i]))
        ++i;
    if (i >= len) return false;
    const uint8_t c = static_cast<uint8_t>(s[i]);
    if (c >= 'A' && c <= 'Z') return true;
    if (c != 0xD0 || i + 1 >= len) return false;
    const uint8_t b = static_cast<uint8_t>(s[i + 1]);
    // Кириллица: А..Я — D0 90..AF, Ё — D0 81. Строчные — D0 B0..BF и D1 ..
    return b == 0x81 || (b >= 0x90 && b <= 0xAF);
}

/// Дописанное Whisper прощание в хвосте, которое можно снять.
///
/// Признаки: после речи (pos > 0), фрагмент — ровно прощание целиком, и он
/// отделён от речи либо концом предложения («Погода? Пока!»), либо написан с
/// заглавной буквы («ДИНАМИЧНАЯ МУЗЫКА Пока!» — второй сегмент модели).
/// «Включи свет пока» и «Какая погода в Москве пока» под это не подпадают:
/// там «пока» строчное и без пунктуации — живая речь.
bool is_appended_farewell(const char* text, size_t pos, size_t len, const char* norm, size_t norm_len)
{
    if (pos == 0 || !is_farewell(norm, norm_len)) return false;
    return ends_with_sentence_end(text, pos) || starts_uppercase(text + pos, len - pos);
}

/// Любая известная пометка: титр, титры с именем или ремарка в звёздочках.
bool is_marker(const char* norm, size_t norm_len)
{
    return is_caption(norm, norm_len) || is_credit(norm, norm_len) || is_stage_direction(norm, norm_len);
}

/// Начинается ли текст с пометки, после которой стоит конец предложения.
///
/// Пометка в НАЧАЛЕ — тоже живая галлюцинация, и она встречается не реже
/// хвостовой: живой прогон 13.12.2026 вернул «Продолжение следует...  Да.»
/// на слово «да». Но резать начало можно только тогда, когда после пометки
/// стоит точка, восклицательный, вопросительный знак или многоточие: в
/// «Продолжение следует завтра» пометка — часть живой фразы, и там после неё
/// пробел, а не конец предложения.
///
/// Цена ошибки в другую сторону: человек, который правда сказал «спасибо за
/// просмотр» отдельной фразой, эту фразу потеряет. Это вежливость, а не
/// вопрос, — потерять её дешевле, чем оставить титры в поле ввода.
///
/// @return сколько байт от начала срезать (0 — начало не пометка)
size_t head_cut(const char* text, size_t len)
{
    // Пометки короче kTailBytes, дальше искать незачем.
    const size_t limit = len > kTailBytes ? kTailBytes : len;
    for (size_t pos = 1; pos <= limit; ++pos) {
        // Резать можно лишь перед началом символа UTF-8.
        if (pos < len && (static_cast<uint8_t>(text[pos]) & 0xC0) == 0x80) continue;
        char norm[kNormCap];
        const size_t norm_len = normalize(text, pos, norm, sizeof(norm));
        if (!is_marker(norm, norm_len)) continue;

        if (pos == len) return len;  // текст — только пометка
        // Ремарка в звёздочках — доказательство галлюцинации сама по себе:
        // после неё конец предложения не нужен, звёздочки никто не произносит.
        // Титрам и титрам с именем он нужен — иначе «Продолжение следует
        // завтра» потеряло бы начало живой фразы.
        if (is_stage_direction(norm, norm_len) || ends_sentence(text + pos, len - pos)) return pos;
        // После пометки не конец предложения — это живая речь, но пометка
        // может быть длиннее (например, «продолжение в следующей серии»),
        // поэтому продолжаем поиск, а не сдаёмся.
    }
    return 0;
}

/// Снять с хвоста одну пометку.
///
/// @return новая длина (та же, если хвост не пометка)
size_t tail_removed(char* text, size_t len)
{
    const size_t tail_start = len > kTailBytes ? len - kTailBytes : 0;

    // Ищем самую РАННЮЮ точку разреза, после которой остаётся только
    // пометка: так от живой речи отрезается минимум. Резать можно лишь
    // перед началом символа UTF-8 — иначе на конце осталась бы половина
    // кириллической буквы.
    size_t cut = len;
    for (size_t pos = tail_start; pos < len; ++pos) {
        if ((static_cast<uint8_t>(text[pos]) & 0xC0) == 0x80) continue;
        char norm[kNormCap];
        const size_t norm_len = normalize(text + pos, len - pos, norm, sizeof(norm));
        if (is_marker(norm, norm_len)) {
            cut = pos;
            break;
        }
        // Дописанное прощание — тот же класс, что титры, но только после речи
        // и отделённое от неё: «Пока» само по себе или «Включи свет пока» —
        // живая речь, и терять её нельзя.
        if (is_appended_farewell(text, pos, len, norm, norm_len)) {
            cut = pos;
            break;
        }
    }
    if (cut == len) return len;

    // Заодно убрать пунктуацию и пробелы, оставшиеся от разделителя
    // («…, продолжение следует» → «…»).
    cut = trim_end_punct(text, cut);
    text[cut] = '\0';
    return cut;
}

}  // namespace

size_t clean(char* text, size_t len)
{
    if (text == nullptr || len == 0) return 0;

    // Шесть попыток: титры бывают строкой из двух-трёх пометок —
    // «Продолжение следует. Редактор субтитров М.Лосева. Корректор А.Егорова».
    // Каждый проход снимает одну пометку — с хвоста или с начала.
    for (int pass = 0; pass < 6; ++pass) {
        const size_t tail_len = tail_removed(text, len);
        if (tail_len != len) {
            len = tail_len;
            if (len == 0) break;
            continue;
        }

        const size_t head = head_cut(text, len);
        if (head == 0) break;
        // Срезать вместе с пунктуацией и пробелами после пометки.
        size_t from = head;
        while (from < len) {
            if (is_space(text[from])) {
                ++from;
                continue;
            }
            const size_t pl = punct_len(text + from, len - from);
            if (pl > 0) {
                from += pl;
                continue;
            }
            break;
        }
        memmove(text, text + from, len - from);
        len -= from;
        text[len] = '\0';
        // У нового начала мог остаться пробел — его снимет пробельная чистка
        // в stt_json, но здесь текст может показываться и сразу.
        while (len > 0 && is_space(text[0])) {
            memmove(text, text + 1, len);
            --len;
        }
        text[len] = '\0';
        if (len == 0) break;
    }
    return len;
}

}  // namespace stthalluc
