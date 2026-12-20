#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""
midi_probe.py — пробник MIDI для Behringer X-Touch Mini (Standard Mode).

Зачем: до появления X-AIR18 нужно достоверно узнать, что именно шлёт ваш
экземпляр контроллера — номера CC/Note, абсолютные или относительные значения,
и главное: синхронизируется ли внутренний счётчик энкодера при записи в
LED-кольцо. От этого зависит вся логика моста.

Примеры запуска (консольный скрипт, нужны только mido + python-rtmidi):

    python midi_probe.py                 # список портов и пар IN/OUT
    python midi_probe.py --session       # ГЛАВНОЕ: управляемый сбор + авто-анализ
    python midi_probe.py --monitor       # живой лог сообщений
    python midi_probe.py --ring 64       # выставить все кольца обоих слоёв в 64
    python midi_probe.py --send 1=100    # послать CC 1 = 100

Лог пишется в midi_probe_log.txt рядом со скриптом.
"""

import argparse
import os
import re
import sys
import threading
import time

# Чтобы кириллица в консоли Windows не превращалась в кракозябры:
try:
    sys.stdout.reconfigure(encoding="utf-8", errors="replace")
    sys.stderr.reconfigure(encoding="utf-8", errors="replace")
except Exception:
    pass

try:
    import mido
    import mido.backends.rtmidi  # noqa: F401  (явный импорт — требование ТЗ, нужен и для PyInstaller)
except Exception as exc:  # pragma: no cover
    print("Не импортируется mido/python-rtmidi:", exc)
    print("Установка:  python -m pip install mido python-rtmidi")
    raise SystemExit(1)

# --------------------------------------------------------------------------
# Карта X-Touch Mini в Standard Mode (из ТЗ; всё ниже проверяется на железе)
# --------------------------------------------------------------------------
LAYER_A = {
    "enc_cc": list(range(1, 9)),          # 1..8
    "enc_push": list(range(0, 8)),        # Note 0..7
    "top": list(range(8, 16)),            # Note 8..15
    "bottom": list(range(16, 24)),        # Note 16..23
    "fader_cc": 9,
}
LAYER_B = {
    "enc_cc": list(range(11, 19)),        # 11..18
    "enc_push": list(range(24, 32)),      # Note 24..31
    "top": list(range(32, 40)),           # Note 32..39
    "bottom": list(range(40, 48)),        # Note 40..47
    "fader_cc": 10,
}

TITLES_RU = {
    "ENCODER": "Энкодер",
    "ENC-PUSH": "Нажатие энкодера",
    "BTN-TOP": "Верхняя кнопка",
    "BTN-BOTTOM": "Нижняя кнопка",
    "FADER": "Фейдер",
    "UNKNOWN": "НЕИЗВЕСТНЫЙ ЭЛЕМЕНТ",
}


def decode(msg):
    """-> (слой, тип, индекс 1..8, значение)."""
    ch = getattr(msg, "channel", 0)
    if msg.type == "control_change":
        for layer_name, layer in (("A", LAYER_A), ("B", LAYER_B)):
            if msg.control in layer["enc_cc"]:
                return layer_name, "ENCODER", layer["enc_cc"].index(msg.control) + 1, msg.value
            if msg.control == layer["fader_cc"]:
                return layer_name, "FADER", 0, msg.value
    elif msg.type in ("note_on", "note_off"):
        for layer_name, layer in (("A", LAYER_A), ("B", LAYER_B)):
            for kind in ("enc_push", "top", "bottom"):
                if msg.note in layer[kind]:
                    return layer_name, {"enc_push": "ENC-PUSH", "top": "BTN-TOP", "bottom": "BTN-BOTTOM"}[kind], \
                        layer[kind].index(msg.note) + 1, msg.velocity
    return f"{ch}", "UNKNOWN", 0, 0


def fmt(msg):
    layer, kind, idx, val = decode(msg)
    if kind == "UNKNOWN":
        raw = {k: v for k, v in msg.dict().items() if k != "time"}
        return f"[!] Layer {layer}  {msg.type}  {raw}"
    idx_s = "" if kind == "FADER" else f" {idx}"
    return f"Layer {layer}  {(TITLES_RU[kind] + idx_s):22s} value={val:3d}   [{msg.type}]"


# --------------------------------------------------------------------------
# Порты: на Windows вход и выход одного устройства часто называются
# ПО-РАЗНОМУ ("X-TOUCH MINI-U 1" и "X-TOUCH MINI-U 2"), поэтому сопоставляем
# по нормализованному имени, а не по точному совпадению.
# --------------------------------------------------------------------------
def norm_port_name(name):
    n = name.strip().lower()
    n = re.sub(r"\s+\d+$", "", n)      # убрать хвостовой индекс порта
    return re.sub(r"\s+", " ", n)


def pair_ports(ins, outs):
    by_norm_out = {}
    for n in outs:
        by_norm_out.setdefault(norm_port_name(n), []).append(n)
    pairs = []
    for n in ins:
        cand = by_norm_out.get(norm_port_name(n))
        if cand:
            pairs.append((n, cand[0]))
    return pairs


def list_ports(verbose=True):
    ins, outs = mido.get_input_names(), mido.get_output_names()
    if verbose:
        print("MIDI IN :")
        for i, n in enumerate(ins):
            print(f"  [{i}] {n}")
        if not ins:
            print("  (нет входных портов)")
        print("MIDI OUT:")
        for i, n in enumerate(outs):
            print(f"  [{i}] {n}")
        if not outs:
            print("  (нет выходных портов)")
        pairs = pair_ports(ins, outs)
        if pairs:
            print("\nПары IN/OUT (по нормализованному имени):")
            for a, b in pairs:
                print(f"   IN : {a}\n   OUT: {b}")
        else:
            print("\nПары IN/OUT не найдены — X-Touch Mini не подключён?")
    return ins, outs


def find_port_pair(requested=None):
    ins, outs = mido.get_input_names(), mido.get_output_names()
    pairs = pair_ports(ins, outs)
    if requested:
        req = requested.lower()
        for a, b in pairs:
            if req in a.lower() or req in b.lower():
                return a, b
        raise SystemExit(f"Порт с подстрокой {requested!r} не найден.\nIN : {ins}\nOUT: {outs}")
    for a, b in pairs:                     # приоритет — X-Touch
        if "touch" in a.lower():
            return a, b
    if pairs:
        return pairs[0]
    raise SystemExit(f"Не найдена пара MIDI IN/OUT.\nIN : {ins}\nOUT: {outs}")


class Probe:
    def __init__(self, port_in, port_out, logfile=None):
        self.logfile = logfile
        self.lock = threading.Lock()
        self.last = {}
        self.events = []                   # (t, msg) — весь сырой поток
        self.port = mido.open_input(port_in, callback=self._on_message)
        self.out = mido.open_output(port_out)

    # ---- приём ----
    def _on_message(self, msg):
        layer, kind, idx, val = decode(msg)
        now = time.time()
        with self.lock:
            key = (layer, kind, idx)
            prev = self.last.get(key)
            extra = ""
            if prev is not None and kind == "ENCODER":
                d = val - prev
                extra = f"  d={d:+d}" + ("  (через край)" if abs(d) > 64 else "")
            self.last[key] = val
            self.events.append((now, msg))
        self._log(fmt(msg) + extra)

    def _log(self, text, quiet=False):
        line = f"{time.strftime('%H:%M:%S')}  {text}"
        if not quiet:
            print(line, flush=True)
        if self.logfile:
            try:
                with open(self.logfile, "a", encoding="utf-8") as f:
                    f.write(line + "\n")
            except Exception:
                pass

    # ---- передача ----
    def send_cc(self, cc, value, channel=0):
        self.out.send(mido.Message("control_change", channel=channel, control=cc, value=value))

    def send_note(self, note, velocity=127, channel=0):
        self.out.send(mido.Message("note_on", channel=channel, note=note, velocity=velocity))

    def ring_all(self, value):
        for cc in LAYER_A["enc_cc"] + LAYER_B["enc_cc"]:
            self.send_cc(cc, value)
            time.sleep(0.003)

    def close(self):
        for obj in (self.port, self.out):
            try:
                obj.close()
            except Exception:
                pass


def monitor(port_in, port_out, logfile):
    p = Probe(port_in, port_out, logfile)
    print("\nСлушаю. Двигайте по одному элементу. Ctrl+C — выход.\n")
    try:
        while True:
            time.sleep(0.2)
    except KeyboardInterrupt:
        print("\nостановлено")
    finally:
        p.close()


# --------------------------------------------------------------------------
# Управляемая сессия: пользователь двигает все элементы, скрипт сам
# анализирует поток и делает выводы про absolute/relative и LED-кольца.
# --------------------------------------------------------------------------
PHASE_ACTIONS = """\
  1. Энкодер 1 — 5 щелчков ПО часовой, затем 5 ПРОТИВ.
  2. Энкодер 2 — несколько щелчков в обе стороны.
  3. Верхняя кнопка 1 — нажать и отпустить.
  4. Нижняя кнопка 1 — нажать и отпустить.
  5. Нажатие на энкодер 1 (push) — нажать и отпустить.
  6. Фейдер — сдвинуть вверх-вниз.  (по ТЗ он должен ИГНОРИРОВАТЬСЯ)
"""


def _phase(p, title, seconds):
    print("\n" + "=" * 74)
    print(title)
    print("=" * 74)
    print(PHASE_ACTIONS)
    print(f"Сбор {seconds} сек — делайте всё перечисленное.")
    t0 = time.time()
    with p.lock:
        start = len(p.events)
    while time.time() - t0 < seconds:
        left = int(seconds - (time.time() - t0))
        print(f"\r  осталось {left:3d} c   ", end="", flush=True)
        time.sleep(1)
    print("\r  сбор завершён.          ")
    with p.lock:
        new = p.events[start:]
    print(f"  получено сообщений: {len(new)}")
    return new


def _summarize(events, label):
    from collections import defaultdict
    groups = defaultdict(list)
    for _, msg in events:
        layer, kind, idx, val = decode(msg)
        groups[(layer, kind, idx)].append(val)
    print(f"\n--- Сводка ({label}) ---")
    if not groups:
        print("  Событий не было! Контроллер в Standard Mode? Порт выбран верно?")
        return
    verdicts = []
    for (layer, kind, idx), vals in sorted(groups.items(), key=lambda kv: (kv[0][0], kv[0][1], kv[0][2])):
        name = TITLES_RU[kind] + ("" if kind == "FADER" else f" {idx}")
        deltas = [b - a for a, b in zip(vals, vals[1:])]
        info = f"  Layer {layer} {name:22s} n={len(vals):3d} min={min(vals):3d} max={max(vals):3d}"
        if deltas:
            info += f"  дельты={sorted(set(deltas))[:8]}"
        print(info)
        if kind == "ENCODER" and deltas:
            uniq = set(deltas)
            if uniq.issubset({1, -1}):
                verdicts.append((layer, idx, "ABS", uniq))
            elif max(abs(d) for d in uniq) <= 2:
                verdicts.append((layer, idx, "REL?", uniq))
            else:
                verdicts.append((layer, idx, "?", uniq))
    print()
    for layer, idx, verdict, uniq in verdicts:
        if verdict == "ABS":
            print(f"  -> Layer {layer} энкодер {idx}: ABSOLUTE (шаг +/-1, диапазон 0..127)")
        elif verdict == "REL?":
            print(f"  -> Layer {layer} энкодер {idx}: похоже на RELATIVE, дельты {sorted(uniq)}")
        else:
            print(f"  -> Layer {layer} энкодер {idx}: неоднозначно, дельты {sorted(uniq)}")


def session(port_in, port_out, logfile):
    p = Probe(port_in, port_out, logfile)
    print("\nПорт IN : ", port_in)
    print("Порт OUT: ", port_out)
    print("\nПробник проведёт 3 шага и сам сделает выводы. Ничего настраивать не нужно.")
    try:
        input("\n>>> Уберите руку с контроллера. Горит кнопка A? Enter — шаг 1... ")
        ev_a = _phase(p, "ШАГ 1: все элементы слоя A (горит A)", 40)
        _summarize(ev_a, "слой A")

        input("\n>>> Переключите контроллер на слой B (кнопка B). Enter — шаг 2... ")
        ev_b = _phase(p, "ШАГ 2: все элементы слоя B (горит B)", 40)
        _summarize(ev_b, "слой B")

        print("\n" + "=" * 74)
        print("ШАГ 3: главный тест — синхронизирует ли LED-кольцо внутренний счётчик?")
        print("=" * 74)
        print("Сейчас запишем в кольцо энкодера 1 (слой A) значение 100.")
        p.send_cc(LAYER_A["enc_cc"][0], 100)
        time.sleep(0.3)
        print("Посмотрите на кольцо энкодера 1 — оно должно светиться почти на максимум.")
        input(">>> Enter — продолжить... ")
        with p.lock:
            n0 = len(p.events)
        print("\nТеперь поверните энкодер 1 РОВНО НА 1 ЩЕЛЧОК ПРОТИВ часовой...")
        time.sleep(6)
        with p.lock:
            after = [decode(m)[3] for _, m in p.events[n0:] if decode(m)[1] == "ENCODER"]
        if not after:
            print("\nСообщений от энкодера 1 не было — тест не удался, повторите кручение.")
        else:
            val = after[-1]
            print(f"\nЗначение с энкодера 1 после записи 100 в кольцо: {val}")
            if 90 <= val <= 110:
                print("ВЫВОД: отсчёт идёт от записанного 100 -> счётчик СИНХРОНИЗИРУЕТСЯ с кольцом.")
                print("       Тогда уровень канала в кольце можно писать напрямую.")
            elif val <= 30:
                print("ВЫВОД: отсчёт идёт от СВОЕГО счётчика (малое значение), а не от 100 ->")
                print("       запись в кольцо = ТОЛЬКО ИНДИКАЦИЯ. В мосте нужен дельта-режим.")
            else:
                print("ВЫВОД: неоднозначно, сырые значения: " + str(after[-8:]))
        print("\nГотово. Лог: " + str(logfile))
    except KeyboardInterrupt:
        print("\nпрервано")
    finally:
        p.close()


def main():
    here = os.path.dirname(os.path.abspath(__file__))
    default_log = os.path.join(here, "midi_probe_log.txt")

    ap = argparse.ArgumentParser(description="Пробник Behringer X-Touch Mini (Standard Mode)")
    ap.add_argument("--list", action="store_true", help="только показать порты")
    ap.add_argument("--session", action="store_true", help="управляемый сбор + авто-анализ (главный режим)")
    ap.add_argument("--monitor", action="store_true", help="живой лог MIDI-сообщений")
    ap.add_argument("--port", default=None, help="подстрока имени MIDI-порта")
    ap.add_argument("--ring", type=int, default=None, help="выставить все кольца в 0..127")
    ap.add_argument("--send", default=None, help="разовое сообщение вида CC=VALUE (напр. 1=100)")
    ap.add_argument("--log", default=default_log, help="файл лога")
    args = ap.parse_args()

    if args.list or not (args.session or args.monitor or args.ring is not None or args.send):
        list_ports()
        return

    port_in, port_out = find_port_pair(args.port)

    if args.send:
        cc, _, val = args.send.partition("=")
        p = Probe(port_in, port_out, args.log)
        try:
            p.send_cc(int(cc), int(val))
            p._log(f"--> SEND CC {cc} = {val}")
        finally:
            p.close()
        return

    if args.ring is not None:
        p = Probe(port_in, port_out, args.log)
        try:
            p.ring_all(max(0, min(127, args.ring)))
            p._log(f"--> все кольца = {args.ring}")
        finally:
            p.close()
        return

    if args.monitor:
        monitor(port_in, port_out, args.log)
    else:
        session(port_in, port_out, args.log)


if __name__ == "__main__":
    main()
