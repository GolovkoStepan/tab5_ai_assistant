#!/usr/bin/env python3
"""С11 часть 1: плохие образы отвергаются до записи.

Каждый случай — файл на карте платы и команда `ota check <файл>`. Ожидается
отказ с понятной причиной и живая плата; запись не начинается ни разу, поэтому
прогон безопасен и повторяем.

    ./scripts/ota_acceptance.py            # все случаи
    ./scripts/ota_acceptance.py --case chip
    ./scripts/ota_acceptance.py --list

Образы не настоящие: это 1 КБ с правильным заголовком ESP и нужной ошибкой
(чужой чип, чужой проект, старая версия). Настоящий образ для С9 берётся из
`.pio/build/tab5/firmware.bin` и кладётся отдельно через `tab5_put.py`.

Плата должна быть прошита версией не ниже 1.2.0: вердикт и команды `ota`
появились в ней.
"""

from __future__ import annotations

import argparse
import struct
import sys
import time

import serial

from tab5_put import boot_and_wait, put_file, read_until

# Смещения полей в образе ESP32 (см. `util/ota_image.h`).
_OFF_CHIP_ID = 0x0C
_OFF_APP_DESC = 0x20
_DESC_MAGIC = 0xABCD5432
_OFF_VERSION = _OFF_APP_DESC + 16
_OFF_PROJECT = _OFF_APP_DESC + 48

CHIP_ESP32_P4 = 0x0012
CHIP_ESP32_S3 = 0x0009

PROJECT = b"TAB5 AI Assistant"


def make_image(
    chip: int = CHIP_ESP32_P4,
    project: bytes = PROJECT,
    version: bytes = b"9.9.9",
    size: int = 1024,
) -> bytes:
    """Собрать минимальный образ с заданными полями.

    `size` — итоговый размер файла. Обрезаем после сборки, а не пытаемся не
    вылезти за границу: поля лежат до 112-го байта, и «образ в 64 байта»
    иначе стал бы 112-байтным — то есть ровно годным по длине.
    """
    img = bytearray(max(size, 112))
    img[0] = 0xE9  # магия образа
    img[1] = 0x02  # число сегментов
    img[2] = 0x02  # режим SPI
    img[3] = 0x20  # размер и частота флеша
    struct.pack_into("<I", img, _OFF_CHIP_ID, chip)
    struct.pack_into("<I", img, _OFF_APP_DESC, _DESC_MAGIC)
    img[_OFF_VERSION : _OFF_VERSION + 32] = version.ljust(32, b"\x00")
    img[_OFF_PROJECT : _OFF_PROJECT + 32] = project.ljust(32, b"\x00")
    return bytes(img[:size]) if size < 112 else bytes(img)


# Случаи С11 часть 1.
#
# `kind` — что ждём от вердикта: `reject` (отказ, запись невозможна) или
# `warn` (образ принят, но с предупреждением). Второе — не мягкость: образ
# старше установленного технически годен, и решать, писать ли его, должен
# человек (`Ctrl+S` на экране требует ещё одного шага).
CASES = {
    "magic": (b"\x00" * 1024, "reject", "магии"),
    "chip": (make_image(chip=CHIP_ESP32_S3), "reject", "чип"),
    "project": (make_image(project=b"M5Tab5-UserDemo"), "reject", "проект"),
    "truncated": (make_image(size=64), "reject", "коротк"),
    "version": (make_image(version=b"0.9.0"), "warn", "не новее"),
}


def read_reply(ser: serial.Serial, needle: bytes, timeout: float) -> str:
    """Читать, пока не появится `needle`, и вернуть весь накопленный текст.

    Читать «до первого перевода строки» здесь нельзя: на `ota check` плата
    печатает сначала «проверяю образ…», и вердикт приходит следующей строкой.
    """
    buf = b""
    end = time.time() + timeout
    while time.time() < end:
        chunk = ser.read(4096)
        if chunk:
            buf += chunk
            if needle in buf:
                break
    return buf.decode("utf-8", "replace")


def run_case(ser: serial.Serial, name: str, blob: bytes, kind: str, expect: str) -> bool:
    """Положить образ на карту и спросить вердикт."""
    remote = f"/test-{name}.bin"
    print(f"\n--- {name}: {remote}, {len(blob)} байт, ждём {kind} ---")

    if put_file(ser, blob, remote) != 0:
        print("    ПРОВАЛ: файл не лёг на карту")
        return False

    ser.reset_input_buffer()
    ser.write(f"ota check {remote}\n".encode("utf-8"))
    ser.flush()
    reply = read_reply(ser, "ota check".encode("utf-8") + b" \xe2\x80\x94 ", 20.0).strip()

    # Строка вердикта: «Serial: ota check — отказ (…)» или «принят (…)».
    verdict = [line for line in reply.splitlines() if "ota check" in line]
    text = verdict[-1] if verdict else reply.replace("\n", " ")

    if kind == "reject" and "отказ" not in text:
        print(f"    ПРОВАЛ: ожидался отказ, получено: {text}")
        return False
    if kind == "warn" and "принят" not in text:
        print(f"    ПРОВАЛ: ожидалось «принят с предупреждением», получено: {text}")
        return False
    if expect not in text:
        print(f"    ПРОВАЛ: причина не названа, ожидалось «{expect}»: {text}")
        return False

    print(f"    ок: {text}")
    return True

    if "отказ" not in text:
        print(f"    ПРОВАЛ: ожидался отказ, получено: {text}")
        return False
    if expect not in text:
        print(f"    ПРОВАЛ: причина не названа, ожидалось «{expect}»: {text}")
        return False

    print(f"    ок: {text}")
    return True


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--port", default="/dev/cu.usbmodem1101")
    parser.add_argument("--case", choices=sorted(CASES), help="только один случай")
    parser.add_argument("--list", action="store_true", help="показать случаи и выйти")
    args = parser.parse_args()

    if args.list:
        for name in sorted(CASES):
            print(name)
        return 0

    names = [args.case] if args.case else sorted(CASES)

    ser = serial.Serial(args.port, 115200, timeout=0.2)
    try:
        if not boot_and_wait(ser):
            print("плата не ответила — проверьте порт и питание", file=sys.stderr)
            return 1

        failed = []
        for name in names:
            blob, kind, expect = CASES[name]
            if not run_case(ser, name, blob, kind, expect):
                failed.append(name)
    finally:
        ser.close()

    print()
    if failed:
        print(f"провалено: {', '.join(failed)}")
        return 1
    print(f"С11 часть 1: все случаи ({len(names)}) отвергнуты с верной причиной")
    return 0


if __name__ == "__main__":
    sys.exit(main())
