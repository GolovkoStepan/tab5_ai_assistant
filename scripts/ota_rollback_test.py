#!/usr/bin/env python3
"""С11 часть 2: образ стартует и не подтверждается — плата обязана откатиться.

Прогон делает три шага, и по каждому видно, что произошло:

    ./scripts/ota_rollback_test.py write     # записать /firmware.bin и перезагрузить
    ./scripts/ota_rollback_test.py boots     # три включения, ждать откат
    ./scripts/ota_rollback_test.py status

Образ для этого нужен собранный `pio run -e tab5_noconfirm` и положенный на
карту через `tab5_put.py`. Обычная прошивка подтверждается через 15 секунд, и
откат на ней не наступает никогда — поэтому нужен отдельный env.

Ожидается: 1.2.2 из app1 → 1.2.2 из app1 (последний шанс) → 1.2.1 из app0.
Ровно по Р-054: `kMaxUnconfirmedBoots = 2`, откат на третьем старте.
"""

from __future__ import annotations

import argparse
import re
import socket
import sys
import time

import serial

STATUS = "Статус:".encode("utf-8")
HEADER = re.compile(r"=== TAB5 AI Assistant ([0-9.]+) ===")
SLOT = re.compile(r"Слот: (app\d) @ 0x([0-9A-F]+), состояние (\w+)")


def drain(ser: serial.Serial, seconds: float) -> str:
    buf = b""
    end = time.time() + seconds
    while time.time() < end:
        chunk = ser.read(8192)
        if chunk:
            buf += chunk
            if STATUS in buf:
                # Дать договорить остаток и прожить до попытки подтверждения.
                time.sleep(1.0)
                buf += ser.read(16384)
                break
    return buf.decode("utf-8", "replace")


def parse_boot(text: str) -> dict:
    out: dict = {}
    if (m := HEADER.search(text)):
        out["version"] = m.group(1)
    if (m := SLOT.search(text)):
        out["slot"] = m.group(1)
        out["state"] = m.group(3)
    out["ota"] = [line.strip() for line in text.splitlines() if "OTA:" in line]
    return out


def cmd_write(ser: serial.Serial) -> int:
    ser.reset_input_buffer()
    ser.write(b"ota start /firmware.bin yes\n")
    ser.flush()

    buf = b""
    end = time.time() + 400
    while time.time() < end:
        chunk = ser.read(16384)
        if chunk:
            buf += chunk
            if b"ota write" in buf:
                break

    text = buf.decode("utf-8", "replace")
    for line in text.splitlines():
        if "ota check" in line or "ota write" in line:
            print(line)
    if "записан" not in text:
        print("запись не прошла", file=sys.stderr)
        return 1
    print("записано; плата перезагружается сама — дальше `boots`")
    return 0


def cmd_boots(ser: serial.Serial, count: int) -> int:
    """Проверить включения. Читаем непрерывно: строки не должны теряться."""
    for i in range(1, count + 1):
        # Импульс RTS — перезагрузка. Буфер не чистим: «=== TAB5» печатается
        # первым, и сброс буфера сразу после импульса как раз его и стирал.
        ser.setDTR(False)
        ser.setRTS(True)
        time.sleep(0.15)
        ser.setRTS(False)

        text = drain(ser, 45)
        info = parse_boot(text)
        print(f"\nвключение {i}: версия {info.get('version', '?')}, "
              f"слот {info.get('slot', '?')} ({info.get('state', '?')})")
        for line in info["ota"]:
            print("   ", line[:110])
        if not info.get("version"):
            print("    (строки не прочитались — порт залип? помочь: esptool chip_id)")
    return 0


def cmd_status(ser: serial.Serial) -> int:
    ser.reset_input_buffer()
    ser.write(b"ota status\n")
    ser.flush()
    buf = b""
    end = time.time() + 10
    while time.time() < end:
        buf += ser.read(8192)
    for line in buf.decode("utf-8", "replace").splitlines():
        if "Serial:" in line:
            print(line)
    return 0


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("action", choices=["write", "boots", "status"])
    parser.add_argument("--port", default="/dev/cu.usbmodem1101")
    parser.add_argument("--boots", type=int, default=3, help="сколько включений делать")
    args = parser.parse_args()

    try:
        ser = serial.Serial(args.port, 115200, timeout=0.1)
    except (serial.SerialException, socket.error) as exc:
        print(f"порт {args.port} не открылся: {exc}", file=sys.stderr)
        print("лечится импульсом RTS: esptool --chip esp32p4 chip_id", file=sys.stderr)
        return 1

    try:
        time.sleep(0.5)
        if args.action == "write":
            return cmd_write(ser)
        if args.action == "boots":
            return cmd_boots(ser, args.boots)
        return cmd_status(ser)
    finally:
        ser.close()


if __name__ == "__main__":
    sys.exit(main())
