#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""
xair_sim.py — симулятор цифрового микшера Behringer XR18 (X AIR 18) по OSC/UDP.

Нужен, чтобы отлаживать мост X-Touch Mini <-> XR18 без живого пульта:
принимает те же OSC-команды, что и настоящий XR18, отвечает на запросы,
рассылает изменения подписчикам (/xremote) и умеет сам двигать фейдеры в demo-режиме.

Запуск:
    python xair_sim.py                      # слушать 0.0.0.0:10024
    python xair_sim.py --port 10024 --verbose
    python xair_sim.py --demo               # раз в 3 с менять что-нибудь и рассылать

Проверка "снаружи" — X AIR Edit или X32-Edit: он видит симулятор как настоящий пульт,
если тот отвечает на /xinfo.
"""

import argparse
import copy
import socket
import struct
import sys
import threading
import time

try:
    sys.stdout.reconfigure(encoding="utf-8", errors="replace")
except Exception:
    pass

# ----------------------------------------------------------------------------
# OSC: сборка/разбор пакетов на struct (без внешних библиотек)
# ----------------------------------------------------------------------------
def _pad4(b: bytes) -> bytes:
    """Дополнить до кратного 4 байтам нулями."""
    rem = len(b) % 4
    return b if rem == 0 else b + b"\x00" * (4 - rem)


def _osc_str(s: str) -> bytes:
    return _pad4(s.encode("utf-8") + b"\x00")


def osc_build(address: str, *args) -> bytes:
    """Собрать OSC-сообщение: int, float, str, bool.

    Без аргументов получается "запрос" — на XR18 такой пакет означает
    "пришли текущее значение по этому адресу".
    """
    tags = ","
    payload = b""
    for a in args:
        if isinstance(a, bool):
            tags += "T" if a else "F"
        elif isinstance(a, int):
            tags += "i"
            payload += struct.pack(">i", a)
        elif isinstance(a, float):
            tags += "f"
            payload += struct.pack(">f", a)
        elif isinstance(a, str):
            tags += "s"
            payload += _osc_str(a)
        else:
            raise TypeError(f"unsupported OSC arg: {type(a)}")
    return _osc_str(address) + _osc_str(tags) + payload


def _read_osc_str(data: bytes, pos: int):
    end = data.index(b"\x00", pos)
    s = data[pos:end].decode("utf-8", "replace")
    pos = end + 1
    pos += (-pos) % 4
    return s, pos


def osc_parse(data: bytes):
    """Разобрать OSC-сообщение -> (address, [args]). Бандлы раскрываются в список."""
    if data.startswith(b"#bundle"):
        # бандл: 16 байт заголовка, затем [длина:int32][сообщение]...
        pos = 16
        out = []
        while pos + 4 <= len(data):
            (n,) = struct.unpack(">i", data[pos:pos + 4])
            pos += 4
            if n <= 0 or pos + n > len(data):
                break
            try:
                out.extend(osc_parse(data[pos:pos + n]))
            except Exception:
                pass
            pos += n
        return out if out else [("", [])]
    address, pos = _read_osc_str(data, 0)
    tags, pos = _read_osc_str(data, pos)
    args = []
    for t in tags[1:]:
        if t == "i":
            (v,) = struct.unpack(">i", data[pos:pos + 4]); pos += 4
            args.append(v)
        elif t == "f":
            (v,) = struct.unpack(">f", data[pos:pos + 4]); pos += 4
            args.append(v)
        elif t == "s":
            v, pos = _read_osc_str(data, pos)
            args.append(v)
        elif t == "T":
            args.append(True)
        elif t == "F":
            args.append(False)
        elif t == "N":
            args.append(None)
        elif t in "bh":
            (n,) = struct.unpack(">i", data[pos:pos + 4]); pos += 4
            args.append(data[pos:pos + n]); pos += _pad4(b"x" * n) and (pos + n + ((4 - n % 4) % 4))
        else:
            break
    return [(address, args)]


# ----------------------------------------------------------------------------
# Модель состояния XR18
# ----------------------------------------------------------------------------
CHANNELS = 16
BUSES = 6
FX_RETURNS = 4
SEND_BUSES = 6


def _catalog_defaults():
    """Значения по умолчанию всех параметров XR18 из пакета xairsim (если он есть).
    Благодаря этому симулятор отвечает на запрос любого параметра, а не только
    на те, что мы моделируем вручную."""
    try:
        import os
        import yaml
        import xairsim
        path = os.path.join(os.path.dirname(xairsim.__file__), "data", "xr18-catalog.yaml")
        data = yaml.safe_load(open(path, encoding="utf-8"))
        out = {}
        for item in data.get("params", []):
            if isinstance(item, dict) and item.get("default") is not None:
                out[item["path"]] = item["default"]
        return out
    except Exception:
        return {}


def _catalog_nodes():
    """Определения групповых запросов (узлов): путь -> (аргументы, теги).
    Например /-snap/{01..64} -> (name, scope), /-prefs/lan -> (mode).
    Берём из пакета xairsim, если он установлен."""
    try:
        import os
        import re
        import yaml
        import xairsim
        path = os.path.join(os.path.dirname(xairsim.__file__), "data", "nodes.yaml")
        data = yaml.safe_load(open(path, encoding="utf-8"))
        out = {}
        for entry in data if isinstance(data, list) else data.get("nodes", []):
            names = entry.get("node")
            names = [names] if isinstance(names, str) else names
            for tmpl in names:
                variants = [tmpl]
                m = re.search(r"\{(\d+)\.\.(\d+)\}", tmpl)
                if m:
                    lo, hi, width = int(m.group(1)), int(m.group(2)), len(m.group(1))
                    variants = [tmpl[:m.start()] + str(i).zfill(width) + tmpl[m.end():]
                                for i in range(lo, hi + 1)]
                for v in variants:
                    out[v] = (list(entry.get("args", [])), entry.get("tags", ""))
        return out
    except Exception:
        return {}


class XAirState:
    def __init__(self):
        self.extra = {"status": ("active", "127.0.0.1", "XR18-SIM")}
        self.params = _catalog_defaults()     # путь -> значение (полный каталог XR18)
        self.nodes = _catalog_nodes()         # групповые запросы (узлы)
        self.snapshots = {}                   # n -> полная копия состояния
        self.snap_name = ""
        self._init_model()

    def snap_save(self, n):
        """Сохранить текущее состояние в слот n (полная копия пульта)."""
        self.snapshots[n] = {
            "ch": copy.deepcopy(self.ch), "bus": copy.deepcopy(self.bus),
            "rtn": copy.deepcopy(self.rtn), "aux": copy.deepcopy(self.aux),
            "lr": copy.deepcopy(self.lr), "params": copy.deepcopy(self.params),
        }

    def snap_load(self, n):
        """Вернуть слот n; возвращает список (путь, значение) изменившегося."""
        snap = self.snapshots.get(n)
        if not snap:
            return []
        changed = []
        for path, val in snap["params"].items():
            if self.params.get(path) != val:
                self.params[path] = val
                changed.append((path, val))
        for attr in ("ch", "bus", "rtn", "aux", "lr"):
            old = getattr(self, attr)
            new = copy.deepcopy(snap[attr])
            setattr(self, attr, new)
            if attr == "lr":
                for k in ("fader", "on"):
                    if old.get(k) != new.get(k):
                        changed.append(("/lr/mix/" + k, new.get(k)))
            elif attr == "aux":
                for k in ("fader", "on"):
                    if old.get(k) != new.get(k):
                        changed.append(("/rtn/aux/mix/" + k, new.get(k)))
            else:
                prefix = {"ch": "/ch/%02d/mix/%s", "bus": "/bus/%02d/mix/%s",
                          "rtn": "/rtn/%d/mix/%s"}[attr]
                for idx, obj in new.items():
                    prev = old.get(idx, {})
                    for k in ("fader", "on"):
                        if prev.get(k) != obj.get(k):
                            changed.append((prefix % (idx, k), obj.get(k)))
        return changed

    def snap_delete(self, n):
        self.snapshots.pop(n, None)

    def _init_model(self):
        self.lock = threading.RLock()
        self.ch = {}
        for i in range(1, CHANNELS + 1):
            self.ch[i] = {
                "fader": 0.75,
                "on": 1,
                "name": f"CH {i:02d}",
                "gain": 0.0,
                "phantom": 1,
                "sends": {b: 0.0 for b in range(1, SEND_BUSES + 1)},
            }
        self.bus = {b: {"fader": 0.75, "on": 1, "name": f"Bus {b}"} for b in range(1, BUSES + 1)}
        self.rtn = {r: {"fader": 0.75, "on": 1, "name": f"FX {r}"} for r in range(1, FX_RETURNS + 1)}
        self.aux = {"fader": 0.75, "on": 1, "name": "Aux In / USB"}
        self.lr = {"fader": 0.75, "on": 1, "name": "Main LR"}

    # ---- доступ по OSC-адресу ----
    def node_reply(self, address: str):
        """Ответ на групповой запрос: список значений или None, если это не узел."""
        node = self.nodes.get(address)
        if not node:
            return None
        args, tags = node
        values = []
        for i, name in enumerate(args):
            path = address.rstrip("/") + "/" + name
            tag = tags[i] if i < len(tags) else "s"
            obj, key = self.resolve(path)
            if obj is not None:
                val = obj[key]
            else:
                val = self.params.get(path)
                if val is None:
                    val = "" if tag == "s" else 0
            if tag == "f":
                val = float(val)
            elif tag == "i":
                val = int(val) if not isinstance(val, float) else int(val)
            values.append(val)
        return values

    def resolve(self, address: str):
        """Вернуть (объект-словарь, ключ) для известного пути или (None, None)."""
        parts = [p for p in address.strip("/").split("/") if p]
        if not parts:
            return None, None
        root = parts[0]

        if root == "status" and len(parts) == 1:
            return self.extra, "status"

        if root == "headamp" and len(parts) >= 3:
            try:
                idx = int(parts[1])
            except ValueError:
                return None, None
            if idx in self.ch and parts[2] in ("gain", "phantom"):
                return self.ch[idx], parts[2]

        if root == "ch" and len(parts) >= 4:
            try:
                idx = int(parts[1])
            except ValueError:
                return None, None
            if idx not in self.ch:
                return None, None
            obj = self.ch[idx]
            if parts[2] == "mix":
                if parts[3] == "fader":
                    return obj, "fader"
                if parts[3] == "on":
                    return obj, "on"
                if len(parts) >= 5 and parts[3].isdigit() and parts[4] == "level":
                    sb = int(parts[3])
                    if sb in obj["sends"]:
                        return obj["sends"], sb
            if parts[2] == "preamp" and parts[3] == "gain":
                return obj, "gain"
            if parts[2] == "config" and parts[3] == "name":
                return obj, "name"

        if root == "bus" and len(parts) >= 4:
            try:
                idx = int(parts[1])
            except ValueError:
                return None, None
            if idx in self.bus:
                obj = self.bus[idx]
                if parts[2] == "mix" and parts[3] in ("fader", "on"):
                    return obj, parts[3]
                if parts[2] == "config" and parts[3] == "name":
                    return obj, "name"

        if root == "rtn" and len(parts) >= 4:
            if parts[1] == "aux":
                obj = self.aux
            else:
                try:
                    idx = int(parts[1])
                except ValueError:
                    return None, None
                obj = self.rtn.get(idx)
            if obj:
                if parts[2] == "mix" and parts[3] in ("fader", "on"):
                    return obj, parts[3]
                if parts[2] == "config" and parts[3] == "name":
                    return obj, "name"

        if root == "lr" and len(parts) >= 3:
            if parts[1] == "mix" and parts[2] in ("fader", "on"):
                return self.lr, parts[2]
            if parts[1] == "config" and parts[2] == "name":
                return self.lr, "name"

        return None, None

    def all_watch_paths(self):
        """Все адреса, которые имеет смысл опрашивать при синхронизации."""
        paths = []
        for i in range(1, CHANNELS + 1):
            paths += [f"/ch/{i:02d}/mix/fader", f"/ch/{i:02d}/mix/on", f"/ch/{i:02d}/config/name"]
            for b in range(1, SEND_BUSES + 1):
                paths.append(f"/ch/{i:02d}/mix/{b:02d}/level")
        for b in range(1, BUSES + 1):
            paths += [f"/bus/{b}/mix/fader", f"/bus/{b}/mix/on", f"/bus/{b}/config/name"]
        for r in range(1, FX_RETURNS + 1):
            paths += [f"/rtn/{r}/mix/fader", f"/rtn/{r}/mix/on", f"/rtn/{r}/config/name"]
        paths += ["/rtn/aux/mix/fader", "/rtn/aux/mix/on", "/rtn/aux/config/name",
                  "/lr/mix/fader", "/lr/mix/on", "/lr/config/name"]
        return paths


# ----------------------------------------------------------------------------
# Сервер
# ----------------------------------------------------------------------------
class XAirSimulator:
    def __init__(self, bind="0.0.0.0", port=10024, verbose=False, name="XR18-SIM"):
        self.state = XAirState()
        self.verbose = verbose
        self.name = name
        self.stop_flag = threading.Event()
        self.extra = {"status": ("active", "127.0.0.1", "XR18-SIM")}
        self.subs = {}          # addr -> last_seen (для /xremote)
        self.subs_lock = threading.Lock()
        self.sock = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
        self.sock.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
        self.sock.setsockopt(socket.SOL_SOCKET, socket.SO_BROADCAST, 1)
        self.sock.bind((bind, port))
        self.port = port

    # ---- служебное ----
    def log(self, *a):
        if self.verbose:
            print(time.strftime("%H:%M:%S"), *a, flush=True)

    def send(self, addr, data):
        try:
            self.sock.sendto(data, addr)
        except Exception as exc:
            self.log("send error:", exc)

    def subscribe(self, addr):
        with self.subs_lock:
            self.subs[addr] = time.time()

    def subscribers(self):
        now = time.time()
        with self.subs_lock:
            # /xremote живёт ~10 секунд без продления
            alive = {a: t for a, t in self.subs.items() if now - t < 10.0}
            self.subs = alive
            return list(alive.keys())

    def broadcast(self, path, value):
        subs = self.subscribers()
        if not subs:
            return
        data = osc_build(path, value)
        for addr in subs:
            self.send(addr, data)

    # ---- обработка ----
    def handle(self, data, addr):
        for address, args in osc_parse(data):
            if not address:
                continue
            self.log(f"<- {addr[0]}:{addr[1]}  {address} {args}")

            if address in ("/xremote", "/xremotenfb", "/xremote/", "/info", "/xinfo"):
                if address in ("/xremote", "/xremotenfb") and not args:
                    self.subscribe(addr)
                    self.log("   подписка", address, ":", addr)
                    continue
                if address in ("/xinfo", "/info"):
                    reply = osc_build(
                        "/xinfo",
                        f"127.0.0.1",
                        self.name,
                        "XR18",
                        "SIM 1.0",
                    )
                    self.send(addr, reply)
                    self.log("   ответ /xinfo")
                    continue

            if address in ("/renew", "/unsubscribe", "/batchsubscribe", "/meters"):
                continue                       # потоки метров не моделируем

            if address in ("/-snap/save", "/-snap/load", "/-snap/delete") and args:
                n = int(args[0])
                with self.state.lock:
                    if address == "/-snap/save":
                        self.state.snap_save(n)
                        self.broadcast("/-snap/save", 0)
                        self.broadcast("/-snap/index", n)
                        self.broadcast(f"/-snap/{n:02d}/name", self.state.snap_name)
                        self.log(f"   снапшот {n} сохранён")
                    elif address == "/-snap/load":
                        changed = self.state.snap_load(n)
                        self.broadcast("/-snap/load", 0)
                        for path, val in changed:
                            self.broadcast(path, val)
                        self.log(f"   снапшот {n} загружен, изменено {len(changed)}")
                    else:
                        self.state.snap_delete(n)
                        self.broadcast("/-snap/delete", 0)
                        self.log(f"   снапшот {n} удалён")
                continue

            if not args:
                node_values = self.state.node_reply(address)
                if node_values is not None:
                    self.send(addr, osc_build(address, *node_values))
                    self.log("   узел ->", node_values)
                    continue

            obj, key = self.state.resolve(address)
            if obj is None:
                # Произвольный параметр (полный каталог XR18): запоминаем/отвечаем.
                if args:
                    with self.state.lock:
                        self.state.params[address] = args[0]
                    self.broadcast(address, args[0])
                else:
                    val = self.state.params.get(address)
                    if val is not None:
                        self.send(addr, osc_build(address, val))
                        self.log(f"   -> значение {val!r}")
                continue

            if not args:
                # запрос значения
                val = obj[key]
                if isinstance(val, tuple):
                    self.send(addr, osc_build(address, *val))
                else:
                    self.send(addr, osc_build(address, val))
                self.log(f"   -> значение {val!r}")
                continue

            value = args[0]
            with self.state.lock:
                # key может быть числом — это номер шины для /ch/NN/mix/XX/level
                if (isinstance(key, int) or key in ("fader", "level", "gain")) and isinstance(value, (int, float)):
                    obj[key] = float(value)
                elif key == "on":
                    obj[key] = int(value)
                elif key == "name":
                    obj[key] = str(value)
                else:
                    continue
            self.broadcast(address, obj[key])

    def loop(self):
        self.sock.settimeout(0.2)
        print(f"XR18 SIM слушает UDP {self.port}. Ctrl+C — выход.", flush=True)
        while not self.stop_flag.is_set():
            try:
                data, addr = self.sock.recvfrom(4096)
            except socket.timeout:
                continue
            except OSError:
                break
            try:
                self.handle(data, addr)
            except Exception as exc:
                self.log("ошибка обработки:", exc)

    def close(self):
        self.stop_flag.set()
        try:
            self.sock.close()
        except Exception:
            pass


def demo_thread(sim: XAirSimulator):
    """Периодически меняет состояние, чтобы проверить обратную связь."""
    t = 0
    while not sim.stop_flag.is_set():
        time.sleep(3)
        t += 1
        with sim.state.lock:
            ch = sim.state.ch[(t % 16) + 1]
            ch["fader"] = 0.5 + 0.4 * ((t % 5) / 4.0)
            path = f"/ch/{(t % 16) + 1:02d}/mix/fader"
            val = ch["fader"]
        sim.broadcast(path, val)
        print(f"[DEMO] {path} = {val:.3f}", flush=True)


def main():
    ap = argparse.ArgumentParser(description="Симулятор Behringer XR18 (OSC/UDP)")
    ap.add_argument("--bind", default="0.0.0.0")
    ap.add_argument("--port", type=int, default=10024)
    ap.add_argument("--verbose", action="store_true")
    ap.add_argument("--demo", action="store_true", help="сам менять фейдеры (проверка обратной связи)")
    args = ap.parse_args()

    sim = XAirSimulator(bind=args.bind, port=args.port, verbose=args.verbose)
    if args.demo:
        threading.Thread(target=demo_thread, args=(sim,), daemon=True).start()
    try:
        sim.loop()
    except KeyboardInterrupt:
        print("\nостановлено")
    finally:
        sim.close()


if __name__ == "__main__":
    main()
