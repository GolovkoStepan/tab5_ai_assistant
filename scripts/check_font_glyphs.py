#!/usr/bin/env python3
"""Проверка: все символы в строках интерфейса есть в шрифте efontJA_16.

Зачем. M5GFX рисует отсутствующий глиф рамкой, и на экране платы появляется
квадрат. Так знак рубля `` (U+20BD) попал в строку статуса: в efontJA_16 его нет,
а из денежных знаков шрифт знает только `€` и `¥` (найдено владельцем 12.12.2026,
Р-073). Глазами такое ловится только на плате и не в каждой сборке, а тесты на
хосте `ui::` не собирают вовсе — поэтому проверка отдельным шагом.

Как. Скрипт вытаскивает строковые литералы из исходников интерфейса (комментарии
пропускаются: там символы упоминаются нарочно, например в этом самом объяснении),
и сверяет каждый не-ASCII символ с таблицей покрытия шрифта
`scripts/efont16_ranges.txt`. Таблица снята разбором таблицы глифов M5GFX, а не
на глаз.

Использование:
    scripts/check_font_glyphs.py            # проверить (код возврата 1 при находках)
    scripts/check_font_glyphs.py --dump     # переснять таблицу покрытия шрифта

Переснимать нужно, если обновился M5GFX или сменился шрифт интерфейса:
    scripts/check_font_glyphs.py --dump > scripts/efont16_ranges.txt
"""

import argparse
import codecs
import pathlib
import re
import sys

REPO_ROOT = pathlib.Path(__file__).resolve().parent.parent
RANGES_FILE = REPO_ROOT / "scripts" / "efont16_ranges.txt"

# Шрифт интерфейса и его исходник в M5GFX. Меняются вместе (см. ui::font()).
FONT_SYMBOL = "lgfx_efont_ja_16"
FONT_SOURCE = (
    REPO_ROOT
    / ".pio/libdeps/tab5/M5GFX/src/lgfx/Fonts/efont/lgfx_efont_ja.c"
)

# Где искать строки, которые видит человек. Только экраны и main: это ровно то,
# что рисуется шрифтом ui::font(). Строки для Serial сюда не входят — там
# терминал, а не матрица. `src/util/md_layout.cpp` — исключение среди `util/`:
# его строки (`• `, рамки таблиц `┌┬┐…`) экран рисует напрямую в просмотре
# заметки (Р-090), поэтому они проверяются наравне с экранами.
DEFAULT_PATHS = ["src/ui", "src/main.cpp", "include/ui", "src/util/md_layout.cpp"]

# Символы >= этого кода не проверяем: CJK и эмодзи шрифт частично умеет или нет,
# но в подписях интерфейса их быть не должно в принципе, а ответ модели — не наша
# строка (его текст приходит с сервера и не проверяется таблицей).
CHECK_BELOW = 0x3000


# --- Разбор исходников ------------------------------------------------------


def string_literals(source):
    """Строковые литералы исходника, по одному на строку вызова.

    Комментарии пропускаются: в них символы упоминаются нарочно («в шрифте нет
    знака рубля»), и проверять их значило бы требовать убрать объяснение.
    Мини-лексикон, а не регулярка: в коде есть `"https://…"`, и наивный поиск
    кавычек разрезал бы строку по `//`.
    """
    i = 0
    n = len(source)
    line = 1
    out = []
    while i < n:
        c = source[i]
        if c == "\n":
            line += 1
            i += 1
            continue
        if c == "/" and i + 1 < n and source[i + 1] == "/":
            while i < n and source[i] != "\n":
                i += 1
            continue
        if c == "/" and i + 1 < n and source[i + 1] == "*":
            i += 2
            while i + 1 < n and not (source[i] == "*" and source[i + 1] == "/"):
                if source[i] == "\n":
                    line += 1
                i += 1
            i += 2
            continue
        if c == '"':
            start_line = line
            i += 1
            buf = []
            while i < n and source[i] != '"':
                ch = source[i]
                if ch == "\\" and i + 1 < n:
                    esc = source[i + 1]
                    # Экранирование оставляем как есть: \n, \t и \" — ASCII,
                    # и в таблице шрифта им делать нечего.
                    buf.append(esc)
                    if esc == "\n":
                        line += 1
                    i += 2
                    continue
                if ch == "\n":
                    line += 1
                buf.append(ch)
                i += 1
            i += 1  # закрывающая кавычка
            out.append((start_line, "".join(buf)))
            continue
        # Символьные литералы ('a') и прочее не интересуют.
        i += 1
    return out


def interface_symbols(paths):
    """Все не-ASCII символы из строк интерфейса: {(символ): [(файл, строка)]}."""
    found = {}
    files = []
    for p in paths:
        path = pathlib.Path(p)
        if not path.is_absolute():
            path = REPO_ROOT / path
        if path.is_dir():
            files.extend(sorted(path.rglob("*.cpp")))
            files.extend(sorted(path.rglob("*.h")))
        elif path.is_file():
            files.append(path)
    for path in files:
        try:
            source = path.read_text(encoding="utf-8")
        except UnicodeDecodeError:
            continue
        for line, literal in string_literals(source):
            for ch in literal:
                if ord(ch) > 127 and ord(ch) < CHECK_BELOW:
                    try:
                        shown = path.relative_to(REPO_ROOT)
                    except ValueError:
                        shown = path
                    found.setdefault(ch, []).append((shown, line))
    return found


# --- Таблица покрытия шрифта ------------------------------------------------


def load_ranges(path=RANGES_FILE):
    """Диапазоны из файла: [(начало, конец)] включительно."""
    ranges = []
    if not path.exists():
        raise SystemExit(
            f"нет таблицы покрытия шрифта: {path}\n"
            "  Снять: scripts/check_font_glyphs.py --dump > scripts/efont16_ranges.txt"
        )
    for raw in path.read_text(encoding="utf-8").splitlines():
        line = raw.strip()
        if not line or line.startswith("#"):
            continue
        m = re.fullmatch(r"([0-9A-Fa-f]{4})-([0-9A-Fa-f]{4})", line)
        if not m:
            raise SystemExit(f"непонятная строка в {path}: {raw!r}")
        ranges.append((int(m.group(1), 16), int(m.group(2), 16)))
    return ranges


def in_ranges(cp, ranges):
    for lo, hi in ranges:
        if lo <= cp <= hi:
            return True
    return False


def dump_ranges():
    """Переснять покрытие из исходника шрифта M5GFX (формат u8g2)."""
    if not FONT_SOURCE.exists():
        raise SystemExit(
            f"нет исходника шрифта: {FONT_SOURCE}\n"
            "  Сначала собери прошивку (pio run -e tab5), чтобы M5GFX скачался."
        )
    text = FONT_SOURCE.read_text(encoding="utf-8", errors="replace")
    marker = f"PROGMEM const uint8_t {FONT_SYMBOL}["
    start = text.find(marker)
    if start < 0:
        raise SystemExit(f"в {FONT_SOURCE} нет массива {FONT_SYMBOL}")

    # Собираем строковые литералы объявления до точки с запятой.
    body = []
    i = text.find("\n", start) + 1
    while i < len(text):
        end = text.find("\n", i)
        line = text[i:end] if end >= 0 else text[i:]
        body.append(line)
        if line.rstrip().endswith(";"):
            break
        i = end + 1

    data = bytearray()
    for line in body:
        for m in re.finditer(r'"((?:[^"\\]|\\.)*)"', line):
            raw = m.group(1)
            data += codecs.decode(raw, "unicode_escape").encode("latin-1")

    if len(data) < 24:
        raise SystemExit("данных шрифта слишком мало — разбор не удался")

    # Формат u8g2 (см. lgfx_fonts.hpp, U8g2font): 23 байта заголовка, дальше
    # 8-битные блоки, потом блок Unicode.
    base = 23
    pos_upper = (data[17] << 8) | data[18]
    pos_lower = (data[19] << 8) | data[20]
    pos_unicode = (data[21] << 8) | data[22]

    codes = set()
    for off in (0, pos_upper, pos_lower):
        i = base + off
        while i + 1 < len(data) and data[i + 1]:
            codes.add(data[i])
            i += data[i + 1]

    font = base + pos_unicode
    lut = font
    guard = 0
    while lut + 3 < len(data) and guard < 600:
        step = (data[lut] << 8) | data[lut + 1]
        end = (data[lut + 2] << 8) | data[lut + 3]
        font += step
        lut += 4
        i = font
        g = 0
        while i + 2 < len(data) and g < 3000:
            code = (data[i] << 8) | data[i + 1]
            if code == 0 or data[i + 2] == 0:
                break
            codes.add(code)
            i += data[i + 2]
            g += 1
        guard += 1
        if end >= 0xFFFD:
            break

    wanted = sorted(c for c in codes if c < CHECK_BELOW)
    if not wanted:
        raise SystemExit("глифов не нашлось — разбор не удался")

    ranges = []
    lo = prev = wanted[0]
    for c in wanted[1:]:
        if c == prev + 1:
            prev = c
            continue
        ranges.append((lo, prev))
        lo = prev = c
    ranges.append((lo, prev))

    header = [
        "# Какие символы умеет рисовать efontJA_16 — шрифт всего интерфейса.",
        "#",
        "# Таблица снята разбором таблицы глифов шрифта, а не на глаз:",
        f"#   {FONT_SOURCE.relative_to(REPO_ROOT)}",
        f"#   массив {FONT_SYMBOL}[] — формат u8g2, 8-битные блоки + блок Unicode.",
        "#",
        "# Зачем файл: в шрифте НЕТ знака рубля (\u20bd, U+20BD) и блочных глифов, а",
        "# отсутствующий символ M5GFX рисует рамкой — на плате это выглядело",
        "# квадратом (найдено владельцем 12.12.2026, Р-073). Скрипт",
        "# scripts/check_font_glyphs.py сверяет с этой таблицей все не-ASCII символы",
        "# в строках интерфейса, чтобы такой квадрат не вернулся.",
        "#",
        "# Здесь только диапазоны ДО U+3000: латиница, кириллица, пунктуация,",
        "# стрелки, денежные и математические знаки — всё, из чего состоит текст",
        "# прошивки. CJK (>= U+3000) сюда не входит намеренно: иероглифы шрифт умеет,",
        "# но в подписях интерфейса их быть не должно, а ответ модели — не наша",
        "# строка, и его мы не проверяем.",
        "#",
        "# Переснять таблицу (если обновится M5GFX):",
        "#   scripts/check_font_glyphs.py --dump > scripts/efont16_ranges.txt",
        "#",
        "# Формат: HEX-HEX (включительно), по одному диапазону в строке.",
    ]
    for lo, hi in ranges:
        header.append(f"{lo:04X}-{hi:04X}")
    return "\n".join(header) + "\n"


# --- Проверка ---------------------------------------------------------------


def main(argv):
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument("--dump", action="store_true", help="переснять таблицу покрытия")
    ap.add_argument("--ranges", type=pathlib.Path, default=RANGES_FILE)
    ap.add_argument("paths", nargs="*", default=DEFAULT_PATHS)
    args = ap.parse_args(argv)

    if args.dump:
        sys.stdout.write(dump_ranges())
        return 0

    ranges = load_ranges(args.ranges)
    found = interface_symbols(args.paths)

    problems = [(ch, places) for ch, places in found.items() if not in_ranges(ord(ch), ranges)]
    if not problems:
        total = len(found)
        print(f"символы интерфейса: {total} не-ASCII, все есть в efontJA_16")
        return 0

    for ch, places in sorted(problems, key=lambda kv: ord(kv[0])):
        print(
            f"нет глифа: U+{ord(ch):04X} {ch!r} — M5GFX нарисует квадрат",
            file=sys.stderr,
        )
        for path, line in places:
            print(f"    {path}:{line}", file=sys.stderr)
    print(
        "\nЗамени символ на тот, что шрифт умеет (см. scripts/efont16_ranges.txt),\n"
        "или — если это новый шрифт — пересними таблицу: scripts/check_font_glyphs.py --dump",
        file=sys.stderr,
    )
    return 1


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
