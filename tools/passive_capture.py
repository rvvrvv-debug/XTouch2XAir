#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""
passive_capture.py — пассивная запись MIDI с X-Touch Mini в файл.

Запускается в фоне: пользователь трогает контроллер, всё пишется в лог.
Нужен, чтобы понять, шлёт ли устройство сообщения вообще и какие именно.

    python passive_capture.py --seconds 1200 --out capture.jsonl
"""

import argparse
import json
import os
import sys
import threading
import time

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))

import mido
import mido.backends.rtmidi  # noqa: F401
from midi_probe import find_port_pair, decode  # noqa: E402


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--seconds", type=float, default=1200)
    ap.add_argument("--out", default=os.path.join(os.path.dirname(os.path.abspath(__file__)), "capture.jsonl"))
    args = ap.parse_args()

    try:
        pin, pout = find_port_pair()
    except SystemExit as exc:
        print("PORT ERROR:", exc)
        return 2

    print(f"IN : {pin}")
    print(f"OUT: {pout}")
    print(f"OUT file: {args.out}")
    print(f"Duration: {args.seconds:.0f} s")
    sys.stdout.flush()

    lock = threading.Lock()
    events = []

    def on_msg(msg):
        layer, kind, idx, val = decode(msg)
        rec = {
            "t": round(time.time(), 3),
            "type": msg.type,
            "ch": getattr(msg, "channel", None),
            "cc": getattr(msg, "control", None),
            "note": getattr(msg, "note", None),
            "val": getattr(msg, "value", None) if msg.type == "control_change" else getattr(msg, "velocity", None),
            "layer": layer,
            "kind": kind,
            "idx": idx,
        }
        with lock:
            events.append(rec)
            with open(args.out, "a", encoding="utf-8") as f:
                f.write(json.dumps(rec, ensure_ascii=False) + "\n")

    try:
        inp = mido.open_input(pin, callback=on_msg)
        out = mido.open_output(pout)
    except Exception as exc:
        print("OPEN ERROR:", exc)
        return 3

    t0 = time.time()
    last = 0
    try:
        while time.time() - t0 < args.seconds:
            time.sleep(1)
            with lock:
                n = len(events)
            if n != last:
                print(f"  [{int(time.time()-t0):4d}s] messages: {n}")
                sys.stdout.flush()
                last = n
    except KeyboardInterrupt:
        print("interrupted")
    finally:
        try:
            inp.close(); out.close()
        except Exception:
            pass

    with lock:
        n = len(events)
    print(f"FINISHED. total messages: {n}")
    if n == 0:
        print("УСТРОЙСТВО НЕ ПРИСЛАЛО НИ ОДНОГО СООБЩЕНИЯ.")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
