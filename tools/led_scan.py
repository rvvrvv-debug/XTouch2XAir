#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""
led_scan.py — поиск управляемых светодиодов контроллера перебором.

Работает так: по очереди посылает одну команду, держит её ~0,9 с, гасит.
Одновременно слушает кнопки: как только вы нажмёте любую кнопку,
скрипт запишет в журнал, какая команда в этот момент была активна.

Запуск:
    python led_scan.py                    # перебор нот 0..127, канал 11
    python led_scan.py --mode cc          # перебор CC 0..127
    python led_scan.py --cycles 3 --dwell 0.9

Журнал: led_scan.log рядом со скриптом.
"""

import argparse
import os
import sys
import threading
import time

try:
    sys.stdout.reconfigure(encoding="utf-8", errors="replace")
except Exception:
    pass

import mido
import mido.backends.rtmidi

LOG = []
LOG_LOCK = threading.Lock()
ACTIVE = {"value": None, "since": 0.0}
HITS = []


def log(line: str) -> None:
    t = time.strftime("%H:%M:%S") + f".{int(time.time() * 1000) % 1000:03d}"
    text = f"{t}  {line}"
    with LOG_LOCK:
        LOG.append(text)
    print(text, flush=True)


def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("--mode", choices=["note", "cc"], default="note")
    ap.add_argument("--channel", type=int, default=10, help="индекс канала 0..15 (11-й = 10)")
    ap.add_argument("--first", type=int, default=0)
    ap.add_argument("--last", type=int, default=127)
    ap.add_argument("--dwell", type=float, default=0.9, help="сколько держать команду, сек")
    ap.add_argument("--cycles", type=int, default=3)
    ap.add_argument("--port", default=None)
    ap.add_argument("--log", default=os.path.join(os.path.dirname(os.path.abspath(__file__)), "led_scan.log"))
    args = ap.parse_args()

    ins = [n for n in mido.get_input_names() if "TOUCH" in n.upper()]
    outs = [n for n in mido.get_output_names() if "TOUCH" in n.upper()]
    if not ins or not outs:
        print("Контроллер не найден. Закройте приложение и проверьте USB.")
        return 2

    port_in = args.port or ins[0]
    port_out = args.port or outs[0]

    def on_message(msg):
        if msg.type not in ("note_on", "note_off"):
            return
        if msg.type == "note_on" and msg.velocity == 0:
            return
        if msg.type == "note_off":
            return
        now = time.time()
        with LOG_LOCK:
            cmd = ACTIVE["value"]
            delta = now - ACTIVE["since"] if ACTIVE["value"] is not None else -1
        hit = {"time": now, "note": msg.note, "velocity": msg.velocity, "cmd": cmd, "delta": delta}
        HITS.append(hit)
        log(f"HIT  нажата кнопка note={msg.note} vel={msg.velocity} | "
            f"команда была: {args.mode} {cmd} (смещение {delta:+.2f} с)")

    inp = mido.open_input(port_in, callback=on_message)
    out = mido.open_output(port_out)

    log(f"вход: {port_in}   выход: {port_out}")
    log(f"перебор {args.mode} {args.first}..{args.last}, канал {args.channel + 1}, "
        f"держать {args.dwell} с, циклов {args.cycles}")
    log("Если какая-то кнопка загорится — нажмите её (лучше первую нижнюю). "
        "Нажатие будет записано вместе с командой, которая в этот момент шла.")

    try:
        for cycle in range(1, args.cycles + 1):
            log(f"--- цикл {cycle} из {args.cycles} ---")
            for value in range(args.first, args.last + 1):
                if args.mode == "note":
                    on = mido.Message("note_on", channel=args.channel, note=value, velocity=127)
                    off = mido.Message("note_on", channel=args.channel, note=value, velocity=0)
                else:
                    on = mido.Message("control_change", channel=args.channel, control=value, value=127)
                    off = mido.Message("control_change", channel=args.channel, control=value, value=0)

                with LOG_LOCK:
                    ACTIVE["value"] = value
                    ACTIVE["since"] = time.time()
                out.send(on)
                time.sleep(args.dwell)
                out.send(off)
                with LOG_LOCK:
                    ACTIVE["value"] = None
                time.sleep(0.08)
    except KeyboardInterrupt:
        log("прервано пользователем")
    finally:
        for value in range(args.first, args.last + 1):
            if args.mode == "note":
                out.send(mido.Message("note_on", channel=args.channel, note=value, velocity=0))
            else:
                out.send(mido.Message("control_change", channel=args.channel, control=value, value=0))
        inp.close()
        out.close()

    log(f"=== итог: нажатий {len(HITS)} ===")
    for h in HITS:
        log(f"  команда {args.mode} {h['cmd']}  ->  нажата нота {h['note']}  "
            f"(смещение {h['delta']:+.2f} с)")

    with open(args.log, "w", encoding="utf-8") as f:
        f.write("\n".join(LOG) + "\n")
    print(f"журнал сохранён: {args.log}")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
