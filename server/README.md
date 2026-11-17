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

## Závody a sekce

- **Závod** – samostatná akce s vlastními průjezdy a závodníky. Právě jeden
  závod je **aktivní**: do něj se ukládají nové průjezdy z bran. Před závodem
  ho přepni v administraci (Závody → Aktivovat). Sekce se spravují přímo
  pod svým závodem (rozbalit závod → „+ přidat sekci“).
- **Sekce** – měřený úsek závodu (etapa, rychlostní zkouška, rozjížďka):
  brána startu, brána cíle a volitelně časové okno „platí od – do“.
  Okno odliší sekce se stejnými branami (jedna dvojice bran přenášená mezi
  etapami); různé dvojice bran mají v sketchi jiné `cfg.gateId` (např. `START2`).
  Stejná brána pro start i cíl = okruh (1. průjezd start, 2. průjezd cíl).
  Závod bez sekcí má jeden úsek `START → FINISH`.
- **Výsledky** – v sekci: první průjezd cílem po startu − poslední průjezd
  startem před ním. Celkem: součet všech sekcí (v pořadí jen ti, kdo dokončili
  všechny sekce).

## Administrace (`/admin`)

Přístup chráněný heslem `CASOMIRA_ADMIN_PASSWORD` (bez něj je administrace
vypnutá; instalační skript heslo vygeneruje). Přihlášení platí 12 h
(cookie HttpOnly, SameSite=Strict, v databázi jen hash tokenu).

| záložka | co umí |
|---|---|
| Závody | přidat, upravit, **aktivovat**, vymazat všechny průjezdy závodu, smazat závod; po rozbalení závodu jeho **sekce** – přidat / upravit / smazat přímo pod závodem |
| Průjezdy | živý seznam (obnovuje se sám), filtr (brána, ID, smazané), **smazat vybrané**, obnovit, přesunout do jiného závodu |
| Závodníci | přidat / smazat, hromadný import `ID;Jméno;Kategorie` (i vložení z Excelu) |

Smazání průjezdu je „měkké“ (`deleted_at`): průjezd zmizí z výsledků, ale
dá se obnovit a brána ho nemůže omylem poslat znovu. Natrvalo se průjezdy
mažou jen se smazáním celého závodu (s potvrzením).

## Databáze (SQLite)

| tabulka | obsah |
|---|---|
| `races` | závody: name, date, note, active |
| `sections` | sekce: race_id, name, position, start_gate, finish_gate, starts_at, ends_at |
| `passages` | průjezdy z bran: gate, session, seq, runner_id, epc, time_ms, first_ms, last_ms, rssi_max, reads, sent_ms, received_at, time_est, sync, race_id, deleted_at; `UNIQUE(gate, session, seq)` |
| `runners` | závodníci v závodě: (race_id, runner_id), name, category |
| `admin_sessions`, `meta` | přihlášení administrátora, počítadlo změn pro obnovení webu |

Databázi ze starší verze server při startu sám převede (průjezdy a závodníci
přejdou do „Závodu 1“).

## API

Veřejné (bez přihlášení) – jen výsledky a stav bran, průjezdy veřejně vidět nejsou:

| metoda | cesta | popis |
|---|---|---|
| POST | `/api/passages` | příjem průjezdu nebo pole průjezdů (max 50) z brány → aktivní závod |
| GET | `/api/races` | seznam závodů (počty průjezdů a sekcí, aktivní) |
| GET | `/api/races/{id}/results` | výsledky závodu: po sekcích + celkem |
| GET | `/api/races/{id}/sections`, `/api/races/{id}/runners` | sekce, závodníci |
| GET | `/api/status` | aktivní závod, stav bran, `admin_version` |
| GET | `/api/results`, `/api/runners` | celkové výsledky / závodníci aktivního závodu |

Administrace (cookie po `POST /api/admin/login`):

| metoda | cesta | popis |
|---|---|---|
| POST | `/api/admin/login`, `/api/admin/logout` | přihlášení / odhlášení |
| GET | `/api/passages?race_id=&after_id=&gate=` | platné průjezdy (výchozí aktivní závod) |
| POST / PUT / DELETE | `/api/admin/races[/{id}]` | závody (DELETE s průjezdy jen `?force=true`) |
| POST | `/api/admin/races/{id}/activate`, `/api/admin/races/{id}/clear` | aktivovat / vymazat průjezdy |
| POST / PUT / DELETE | `/api/admin/races/{id}/sections`, `/api/admin/sections/{id}` | sekce |
| GET | `/api/admin/passages?race_id=&deleted=all\|none\|only&gate=&runner_id=` | průjezdy včetně smazaných |
| POST | `/api/admin/passages/delete`, `/restore`, `/move` | `{"ids": [...]}` (move + `race_id`) |
| PUT / DELETE | `/api/admin/races/{id}/runners/{runner_id}` | závodník |
| POST | `/api/admin/races/{id}/runners/import` | `{"text": "ID;Jméno;Kategorie\n…"}` |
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

Administrace: spusť server s heslem, např.
`CASOMIRA_ADMIN_PASSWORD=heslo uvicorn main:app --host 0.0.0.0 --port 8000`
a otevři `http://localhost:8000/admin`.

Volitelně API klíč: spusť server s proměnnou `CASOMIRA_API_KEY=tajne`
a stejnou hodnotu dej do `SERVER_API_KEY` v `secrets.h`.

**Vyzkoušení bez hardwaru:** `python simulate_gate.py --runners 10`

**Testy:** `pip install -r requirements-dev.txt` a pak `pytest tests`
