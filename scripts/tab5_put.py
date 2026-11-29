#!/usr/bin/env python3
"""Положить файл на SD-карту платы по Serial.

Зачем: приёмка OTA требует `firmware.bin` на карте, а карта внутри устройства и
с компьютера не видна. Канал Serial есть всегда, поэтому файл идёт порциями
base64 командами `put begin` / `put data` / `put end` (см. `util/serial_cmd`,
`hw/file_receiver`).

    ./scripts/tab5_put.py .pio/build/tab5/firmware.bin /firmware.bin
    ./scripts/tab5_put.py --port /dev/cu.usbmodem1101 file.bin /firmware.bin

Плата отвечает на каждую порцию строкой `Serial: put ok N/M` — это и есть
управление потоком: следующая порция уходит только после ответа. Без него
буфер UART переполнялся бы на файле в 3 МиБ.

Скрипт не содержит ключей и не ходит в API.
"""

from __future__ import annotations

import argparse
import base64
import hashlib
import sys
import time

import serial

# Должно совпадать с serialcmd::kPutChunk: порция больше — строка не влезет в
# буфер приёма платы (1024 байта), и приём оборвётся на «данные не base64».
CHUNK = 720

# Сколько ждать ответ на порцию. Плата пишет на карту 4-bit SDIO; на медленной
# карте 720 байт уходят заметно дольше, чем кажется.
PORTION_TIMEOUT = 5.0

# Сколько ждать загрузки платы после сброса, если он был.
BOOT_TIMEOUT = 30.0


def read_until(ser: serial.Serial, needle: bytes, timeout: float) -> bytes:
    """Читать до появления needle; вернуть прочитанное или пустое при таймауте."""
    buf = b""
    end = time.time() + timeout
    while time.time() < end:
        chunk = ser.read(4096)
        if chunk:
            buf += chunk
            if needle in buf:
                return buf
    return buf


def wait_ready(ser: serial.Serial) -> bool:
    """Дождаться, пока плата загрузится и начнёт принимать команды.

    Признак — строка «Статус:» из setup(). Она печатается до подключения Wi-Fi,
    но после подъёма SD, а `put` нужна именно карта. Открытие порта дёргает
    DTR/RTS и перезагружает плату, поэтому ждать приходится почти всегда.
    """
    got = read_until(ser, "Статус:".encode("utf-8"), BOOT_TIMEOUT)
    return "Статус:".encode("utf-8") in got


def hard_reset(ser: serial.Serial) -> None:
    """Перезагрузить плату через RTS.

    Зачем: USB CDC на этой плате залипает — после паники или долгого молчания
    передача из платы встаёт, и порт открыт, но в нём тишина. Короткий импульс
    RTS возвращает чип в нормальную загрузку (тем же приёмом это делает esptool
    после прошивки).
    """
    ser.setDTR(False)
    ser.setRTS(True)
    time.sleep(0.2)
    ser.setRTS(False)
    time.sleep(0.3)


def boot_and_wait(ser: serial.Serial) -> bool:
    """Дождаться готовности платы, при тишине — перезагрузить и подождать ещё.

    Вынесено отдельно: этим пользуются и `tab5_put.py`, и приёмочный прогон
    OTA. USB CDC на этой плате залипает после паники, и без импульса RTS
    скрипт просто ждёт 30 секунд в тишине.
    """
    if wait_ready(ser):
        return True
    print("тишина в порту — перезагружаю плату…")
    ser.reset_input_buffer()
    hard_reset(ser)
    return wait_ready(ser)


def put_file(ser: serial.Serial, local: str | bytes, remote: str, with_sidecar: bool = True) -> int:
    """Положить файл на карту. `local` — путь или готовые байты.

    Байты нужны приёмочному прогону (`ota_acceptance.py`): он делает битые
    образы в памяти и не хочет писать их на диск ради одной проверки.

    `with_sidecar=True` кладёт рядом `.sha256` — для образов это обязательно,
    иначе плата запишет файл, не проверив целостность. Для самого `.sha256`
    выключается: хеш от хеша не нужен.
    """
    if isinstance(local, bytes):
        data = local
        label = f"{len(data)} байт из памяти"
    else:
        with open(local, "rb") as f:
            data = f.read()
        label = local

    if not data:
        print(f"пустой файл: {label}", file=sys.stderr)
        return 1

    digest = hashlib.sha256(data).hexdigest()
    print(f"файл: {label} → {remote}, {len(data)} байт, sha256 {digest[:16]}…")

    ser.write(f"put begin {remote} {len(data)} {digest}\n".encode("utf-8"))
    ser.flush()
    reply = read_until(ser, b"\n", PORTION_TIMEOUT).decode("utf-8", "replace")
    if "приём начат" not in reply:
        print(f"плата не начала приём: {reply.strip() or '(тишина)'}", file=sys.stderr)
        return 1

    sent = 0
    total = len(data)
    started = time.time()

    # Отправляем окнами, а не по строке за раз. Плата на каждую порцию пишет
    # `put ok N/M`, и ожидание ответа на каждую давало 3 КиБ/с — почти час на
    # 3 МиБ. Окно в 6 строк (5820 байт) заведомо меньше буфера приёма платы
    # (8192): пока она пишет на SD, следующие строки ждут в буфере, а не теряются.
    window = 6
    pending = 0
    window_sent = 0

    def flush_window() -> bool:
        """Дождаться ответов на отправленное окно."""
        nonlocal pending, window_sent
        if pending == 0:
            return True
        got = 0
        end = time.time() + PORTION_TIMEOUT * max(pending, 1) * 0.5 + PORTION_TIMEOUT
        buf = b""
        while time.time() < end and got < pending:
            chunk = ser.read(16384)
            if chunk:
                buf += chunk
                got = buf.count(b"put ok")
        if got < pending:
            print(f"\nприём оборвался: ответов {got} из {pending}", file=sys.stderr)
            return False
        if "приём прерван".encode("utf-8") in buf or "приём не удался".encode("utf-8") in buf:
            print(f"\nплата прервала приём: {buf.decode('utf-8', 'replace')[-300:]}", file=sys.stderr)
            return False
        pending = 0
        window_sent = 0
        return True

    for offset in range(0, total, CHUNK):
        portion = data[offset : offset + CHUNK]
        payload = base64.b64encode(portion).decode("ascii")
        ser.write(f"put data {payload}\n".encode("utf-8"))
        sent += len(portion)
        pending += 1
        window_sent += 1

        if window_sent >= window:
            if not flush_window():
                return 1
            ser.flush()

        # Процент каждые 5 % — иначе на 3 МиБ это 4000 строк вывода.
        pct = sent * 100 // total
        if pct // 5 != (sent - len(portion)) * 100 // total // 5:
            elapsed = max(time.time() - started, 0.001)
            speed = sent / elapsed / 1024.0
            print(f"  {pct:3d} % ({sent}/{total} байт, {speed:.0f} КиБ/с)")

    if not flush_window():
        return 1
    ser.flush()

    ser.write(b"put end\n")
    ser.flush()
    reply = read_until(ser, b"\n", PORTION_TIMEOUT * 4).decode("utf-8", "replace")
    if "приём закончен" not in reply:
        print(f"конец приёма не подтверждён: {reply.strip() or '(тишина)'}", file=sys.stderr)
        return 1

    print(reply.strip())

    if not with_sidecar:
        return 0

    # Рядом с образом — файл `.sha256` в формате `sha256sum`. Без него плата
    # запишет образ, не проверив целостность (`hw::OtaUpdater` честно скажет
    # «без .sha256»). Кладём всегда: хеш уже посчитан, а лишний файл на карте
    # дешевле, чем забытая проверка.
    #
    # Хеш-строку передаём байтами и с `with_sidecar=False`: у `.sha256` своего
    # `.sha256` быть не должно.
    side = f"{remote}.sha256"
    line = f"{digest}  {remote.rpartition('/')[2]}\n".encode("utf-8")
    if put_file(ser, line, side, with_sidecar=False) != 0:
        print("образ на карте, а .sha256 — нет: плата запишет без проверки", file=sys.stderr)
        return 1
    print(f".sha256: {side}")
    return 0


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("local", help="локальный файл")
    parser.add_argument("remote", help="путь на карте платы, например /firmware.bin")
    parser.add_argument("--port", default="/dev/cu.usbmodem1101")
    parser.add_argument("--no-wait", action="store_true", help="не ждать загрузки платы")
    args = parser.parse_args()

    ser = serial.Serial(args.port, 115200, timeout=0.2)
    try:
        if not args.no_wait:
            if not boot_and_wait(ser):
                print("плата не ответила за 30 с — проверьте порт и питание", file=sys.stderr)
                return 1
        ser.reset_input_buffer()
        return put_file(ser, args.local, args.remote)
    finally:
        ser.close()


if __name__ == "__main__":
    sys.exit(main())
