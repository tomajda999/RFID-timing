"""Simulátor bran – posílá na server průchody stejně jako ESP32.

Hodí se na vyzkoušení serveru a webového rozhraní bez hardwaru:
    python simulate_gate.py                       # http://localhost:8000
    python simulate_gate.py --url http://192.168.1.10:8000 --runners 10

Nejdřív projdou startem všichni závodníci, pak v náhodném pořadí cílem.
Brány jsou "synchronizované" (společné hodiny a sync ID jako po ESP-NOW
synchronizaci); s --no-sync má každá brána vlastní hodiny.
Používá jen standardní knihovnu Pythonu.
"""

import argparse
import json
import random
import secrets
import time
import urllib.request


class Gate:
    def __init__(self, url, name, api_key, boot=None, sync=""):
        self.url = url.rstrip("/") + "/api/passages"
        self.name = name
        self.api_key = api_key
        self.session = secrets.token_hex(4).upper()
        self.boot = boot if boot is not None else time.monotonic()
        self.sync = sync
        self.seq = 0

    def millis(self):
        return int((time.monotonic() - self.boot) * 1000) % 2**32

    def passage(self, runner_id):
        self.seq += 1
        t = self.millis()
        epc = "00" * 6 + runner_id.encode().hex().upper()
        p = {"gate": self.name, "session": self.session, "seq": self.seq, "id": runner_id,
             "epc": epc, "time_ms": t, "first_ms": max(0, t - 400), "last_ms": t + 350,
             "rssi_max": random.randint(-62, -42), "reads": random.randint(8, 40),
             "sent_ms": self.millis(), "sync": self.sync}
        req = urllib.request.Request(self.url, data=json.dumps(p).encode(), method="POST",
                                     headers={"Content-Type": "application/json"})
        if self.api_key:
            req.add_header("X-Api-Key", self.api_key)
        with urllib.request.urlopen(req, timeout=5) as r:
            print(f"{self.name:6} #{self.seq:<3} {runner_id}  -> {r.status} {r.read().decode()}")


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--url", default="http://localhost:8000")
    ap.add_argument("--runners", type=int, default=6)
    ap.add_argument("--delay", type=float, default=1.0, help="pauza mezi průchody (s)")
    ap.add_argument("--api-key", default="")
    ap.add_argument("--no-sync", action="store_true", help="brány bez synchronizace času")
    a = ap.parse_args()

    start = Gate(a.url, "START", a.api_key)
    if a.no_sync:
        finish = Gate(a.url, "FINISH", a.api_key, boot=time.monotonic() - 12.345)
    else:
        # cíl = podřízená brána: hodiny přepočtené na čas startu, sync = relace startu
        start.sync = start.session
        finish = Gate(a.url, "FINISH", a.api_key, boot=start.boot, sync=start.session)
    ids = [f"UNI{i:03d}" for i in range(1, a.runners + 1)]

    for rid in ids:
        start.passage(rid)
        time.sleep(a.delay / 3)
    random.shuffle(ids)
    for rid in ids:
        time.sleep(a.delay)
        finish.passage(rid)


if __name__ == "__main__":
    main()
