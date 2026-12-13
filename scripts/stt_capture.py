#!/usr/bin/env python3
"""Перехватчик распознавания: сохраняет присланный WAV и отвечает валидным JSON.

Зачем. Галлюцинации Whisper на живой плате проверяются только на НАСТОЯЩЕЙ
записи — с шумом тракта ES7210. Синтетическая тишина из Python проблему не
воспроизводит: на ней молчат все модели. Поэтому перехватчик принимает запрос
платы, кладёт WAV на диск и отвечает правдоподобным JSON, чтобы плата шла
дальше, а запись осталась для сравнения моделей.

    python3 scripts/stt_capture.py --port 8799 --out /tmp/cap
    (на плате) api http://<ip ноутбука>:8799/api/v1
    (на плате) stt … stt end        # каждая запись — capture_NN.wav в --out
    (на плате) api https://routerai.ru/api/v1   # вернуть боевой адрес

Снятые записи прогоняются через модели RouterAI отдельным скриптом: смена модели
без такой проверки — догадка, а не решение (Р-077).
"""
import argparse
import base64
import json
import pathlib
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer

OUT = pathlib.Path("/tmp/cap")
COUNT = [0]


class Handler(BaseHTTPRequestHandler):
    def log_message(self, *a):
        pass

    def do_POST(self):
        n = int(self.headers.get("Content-Length", 0))
        body = json.loads(self.rfile.read(n) or b"{}")
        audio = (body.get("input_audio") or {}).get("data") or ""
        raw = base64.b64decode(audio) if audio else b""
        COUNT[0] += 1
        path = OUT / f"capture_{COUNT[0]:02d}.wav"
        path.write_bytes(raw)
        print(f"[capture] {path} — {len(raw)} байт", flush=True)
        payload = json.dumps(
            {"text": "проверка", "usage": {"seconds": len(raw) / 32000, "cost": 0.0}},
            ensure_ascii=False,
        ).encode()
        self.send_response(200)
        self.send_header("Content-Type", "application/json")
        self.send_header("Content-Length", str(len(payload)))
        self.end_headers()
        self.wfile.write(payload)


if __name__ == "__main__":
    p = argparse.ArgumentParser()
    p.add_argument("--port", type=int, default=8799)
    p.add_argument("--out", default="/tmp/cap")
    a = p.parse_args()
    OUT = pathlib.Path(a.out)
    OUT.mkdir(parents=True, exist_ok=True)
    print(f"Перехватчик: http://0.0.0.0:{a.port}/api/v1 → {OUT}", flush=True)
    ThreadingHTTPServer(("0.0.0.0", a.port), Handler).serve_forever()
