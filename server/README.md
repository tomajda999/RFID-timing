# Server časomíry

Lokální webový server s databází, na který brány (ESP32) posílají průchody
závodníků. Běží na libovolném počítači (notebook u cíle, Raspberry Pi) ve
stejné Wi-Fi síti jako brány.

## Architektura

```
 ┌──────────── brána START ────────────┐
 │ R200 → ESP32 → flash (CSV, záloha)  │──┐
 └─────────────────────────────────────┘  │  HTTP POST /api/passages
                                          │  JSON, dávky ≤ 10 průchodů
 ┌──────────── brána FINISH ───────────┐  │
 │ R200 → ESP32 → flash (CSV, záloha)  │──┤
 └─────────────────────────────────────┘  ▼
                              ┌──────────────────────────┐
                              │ server (FastAPI, Python) │
                              │  ├─ REST API             │
                              │  ├─ výpočet výsledků     │
                              │  └─ SQLite casomira.db   │
                              └────────────┬─────────────┘
                                           │ HTTP (prohlížeč)
                              webové rozhraní: průchody živě,
                              výsledky, registrace závodníků
```

**Spolehlivost přenosu**
- Brána smaže průchod ze své fronty až po odpovědi `200` – data jsou v databázi.
- Při výpadku Wi-Fi nebo serveru průchody čekají ve frontě a odešlou se později.
- Každý průchod má klíč `(gate, session, seq)`. Opakovaně odeslaný záznam
  server pozná a přeskočí (`INSERT OR IGNORE`), takže nevznikají duplicity.
- Vše je navíc uložené ve flash každé brány (příkaz `dump`).

**Čas průchodu.** Brána měří čas jen jako `millis()` od svého startu. Spolu
s průchodem proto posílá i `sent_ms` (svůj `millis()` při odeslání). Server
dopočítá skutečný čas: `time_est = čas přijetí − (sent_ms − time_ms)`.
Chyba odhadu je doba přenosu po síti (v lokální síti jednotky až desítky ms).
Přesnější řešení je synchronizace času bran přes NTP/GPS.

**Synchronizované brány.** Když se brány před závodem synchronizovaly přes
ESP-NOW, posílají stejné `sync` a `time_ms` ve společné časové základně.
Čas závodníka se pak počítá přímo z hodin bran (`time_ms` cíl − start) –
přesně, nezávisle na síti. Jinak se použije odhad `time_est` (ve výsledcích
označený `≈`). Webové rozhraní v záhlaví ukazuje, jestli jsou brány synchronizované.

**Výsledky.** Čas závodníka = první průchod bránou `FINISH` − poslední průchod
bránou `START` před ním.

## Databáze (SQLite)

| tabulka | obsah |
|---|---|
| `passages` | průchody z bran: gate, session, seq, runner_id, epc, time_ms, first_ms, last_ms, rssi_max, reads, sent_ms, received_at, time_est, sync; `UNIQUE(gate, session, seq)` |
| `runners` | registrace: runner_id (ID čipu), name, category |

## API

| metoda | cesta | popis |
|---|---|---|
| POST | `/api/passages` | příjem průchodu nebo pole průchodů (max 50) z brány |
| GET | `/api/passages?after_id=&gate=` | seznam průchodů (jen novější než `after_id`) |
| GET | `/api/results` | výsledková listina |
| GET | `/api/status` | stav bran (počet průchodů, poslední spojení) |
| GET / PUT / DELETE | `/api/runners[/{id}]` | registrace závodníků |
| GET | `/docs` | automatická dokumentace API (Swagger) |

## Nasazení na Raspberry Pi / Ubuntu Server

Trvalý provoz jako služba systemd (start po zapnutí, restart po pádu):
`sudo bash server/deploy/install.sh` – podrobný návod včetně hotspotu na
Raspberry Pi, pevné IP a zálohování je v [deploy/README.md](deploy/README.md).

## Spuštění pro vývoj

```bash
cd server
python -m venv venv
source venv/bin/activate          # Windows: venv\Scripts\activate
pip install -r requirements.txt
uvicorn main:app --host 0.0.0.0 --port 8000
```

Webové rozhraní: `http://localhost:8000`. IP adresu počítače (např. z `ipconfig`
/ `ip a`) zapiš do `SERVER_URL` v `secrets.h` obou bran (`brana_start/`, `brana_cil/`):
`http://192.168.1.10:8000/api/passages`. Firewall musí povolit port 8000.

Volitelně API klíč: spusť server s proměnnou `CASOMIRA_API_KEY=tajne`
a stejnou hodnotu dej do `SERVER_API_KEY` v `secrets.h`.

**Vyzkoušení bez hardwaru:** `python simulate_gate.py --runners 10`

**Testy:** `pip install -r requirements-dev.txt` a pak `pytest tests`
