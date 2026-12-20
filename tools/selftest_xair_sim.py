#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""
selftest_xair_sim.py — проверка симулятора XR18 без живого пульта.

Запускает набор сценариев: /xinfo, чтение значения, запись, подписка /xremote
и рассылка изменений подписчику. Печатает отчёт.

    python selftest_xair_sim.py [--port 10024]
"""

import argparse
import socket
import sys
import time

sys.path.insert(0, __import__("os").path.dirname(__import__("os").path.abspath(__file__)))
from xair_sim import osc_build, osc_parse  # noqa: E402


def recv(sock, timeout=1.5):
    sock.settimeout(timeout)
    try:
        data, _ = sock.recvfrom(4096)
    except socket.timeout:
        return None
    parsed = osc_parse(data)
    return parsed[0] if parsed else None


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--host", default="127.0.0.1")
    ap.add_argument("--port", type=int, default=10024)
    args = ap.parse_args()
    dst = (args.host, args.port)

    ok = 0
    fail = 0

    def check(name, cond, extra=""):
        nonlocal ok, fail
        if cond:
            ok += 1
            print(f"  [OK]   {name} {extra}")
        else:
            fail += 1
            print(f"  [FAIL] {name} {extra}")

    a = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
    a.bind(("0.0.0.0", 0))
    b = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
    b.bind(("0.0.0.0", 0))

    print("1) /xinfo")
    a.sendto(osc_build("/xinfo"), dst)
    r = recv(a)
    check("/xinfo отвечает", r is not None, f"-> {r}")

    print("2) чтение значения /ch/01/mix/fader")
    a.sendto(osc_build("/ch/01/mix/fader"), dst)
    r = recv(a)
    check("значение получено", r is not None and abs(r[1][0] - 0.75) < 1e-6, f"-> {r}")

    print("3) запись /ch/01/mix/fader = 0.5 и повторное чтение")
    a.sendto(osc_build("/ch/01/mix/fader", 0.5), dst)
    time.sleep(0.3)
    a.sendto(osc_build("/ch/01/mix/fader"), dst)
    r = recv(a)
    check("запись применилась", r is not None and abs(r[1][0] - 0.5) < 1e-6, f"-> {r}")

    print("4) посыл /ch/02/mix/03/level = 0.25")
    a.sendto(osc_build("/ch/02/mix/03/level", 0.25), dst)
    time.sleep(0.3)
    a.sendto(osc_build("/ch/02/mix/03/level"), dst)
    r = recv(a)
    check("посыл применился", r is not None and abs(r[1][0] - 0.25) < 1e-6, f"-> {r}")

    print("5) подписка /xremote и рассылка изменений")
    a.sendto(osc_build("/xremote"), dst)
    time.sleep(0.3)
    b.sendto(osc_build("/bus/2/mix/fader", 0.2), dst)
    r = recv(a, timeout=2.0)
    check("подписчик получил изменение", r is not None and r[0] == "/bus/2/mix/fader", f"-> {r}")

    print("6) mute: /lr/mix/on = 0")
    b.sendto(osc_build("/lr/mix/on", 0), dst)
    r = recv(a, timeout=2.0)
    check("изменение mute разослано", r is not None and r[0] == "/lr/mix/on" and r[1][0] == 0, f"-> {r}")

    print("7) имя канала: /ch/05/config/name = Вокал 1")
    b.sendto(osc_build("/ch/05/config/name", "Вокал 1"), dst)
    time.sleep(0.3)
    a.sendto(osc_build("/ch/05/config/name"), dst)
    r = recv(a)
    check("имя записалось", r is not None and r[1][0] == "Вокал 1", f"-> {r}")

    print("8) неизвестный путь не ломает сервер")
    a.sendto(osc_build("/nonexistent/path", 1), dst)
    time.sleep(0.2)
    a.sendto(osc_build("/ch/01/mix/fader"), dst)
    r = recv(a)
    check("сервер жив после мусора", r is not None, f"-> {r}")

    a.close()
    b.close()
    print(f"\nИтого: OK={ok}  FAIL={fail}")
    return 0 if fail == 0 else 1


if __name__ == "__main__":
    raise SystemExit(main())
