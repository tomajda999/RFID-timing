# Handoff – RFID race timing system

Bachelor-thesis project. This document is the starting point for whoever
continues the work. Detailed docs (in Czech) are in `README.md`,
`server/README.md` and `server/deploy/README.md`; the architecture diagram is
`docs/architektura.svg` / `docs/architektura.png`.

No passwords or keys are stored in the repository. Wi-Fi credentials live in
`brana_*/secrets.h` (git-ignored, created from `secrets.example.h`); the server
admin password and optional API key live in `/etc/casomira.env` on the server.

---

## 1. What the project does

Times runners with passive UHF RFID tags:

```
runner tag ──UHF──> START gate ─┐                       ┌─> public results (browser)
                                ├─Wi-Fi/HTTP──> server ─┤
runner tag ──UHF──> FINISH gate ┘   (FastAPI+SQLite)    └─> admin (browser, password)
        START <──ESP-NOW (one-time clock sync)──> FINISH
```

- **Gates** (two identical devices): LilyGO **T-SIM7670G-ESP32S3 (H707)** board
  + **R200** UHF reader (EU band, multi-poll). Each gate detects passages
  (time = read with the strongest RSSI), stores them in internal flash (CSV),
  sends them to the server and shows the last ones on an optional 20×4 I2C LCD.
- **Start gate** keeps the **newest** passage within its window; **finish gate**
  keeps the **oldest** (first crossing). Both suppress duplicate reads.
- **Clock sync**: before the race the finish gate syncs its clock to the start
  gate over ESP-NOW (NTP-style, best-of-30), so race time = `finish.time_ms −
  start.time_ms` straight from gate clocks.
- **Server** (Raspberry Pi 3 or Ubuntu): receives passages, stores them in
  SQLite, computes results per section and overall, serves a public results
  page and a password-protected admin page.
- Only tags whose EPC ends with ASCII `UNI000`–`UNI999` are accepted
  (runner ID = last 6 bytes of the EPC).

## 2. Repository layout

| Path | Content |
|---|---|
| `brana_start/brana_start.ino` | start-gate sketch (only configuration) |
| `brana_cil/brana_cil.ino` | finish-gate sketch (only configuration) |
| `libraries/Casomira/src/` | shared firmware (Arduino library) |
| `server/` | FastAPI server, web UI, tests, simulator, deployment |
| `docs/` | architecture diagram |
| `R200 user protocol V2.3.3.pdf` | reader protocol documentation |

Firmware modules: `R200` (reader driver/parser), `PassageTracker` (passages,
dedup window, start/finish modes), `PassageLog` (thread-safe queue with
independent consumers FLASH / SERVER / SCREEN), `FlashStore` (LittleFS CSV),
`ServerClient` (HTTP POST), `WifiConn`, `TimeSync` (ESP-NOW), `Lcd2004`
(own PCF8574/HD44780 driver), `GateApp` (tasks, wiring, serial commands).

Server modules: `main.py` (public API + app factory), `admin.py` (login and
admin API), `results.py` (results computation), `db.py` (schema, migrations),
`deps.py`, `static/` (index.html, admin.html, common.js/css).

## 3. Finished

Firmware (ESP32-S3):
- R200 driver: frame parser, multi-poll, region EU, TX power, auto-restart of polling.
- Multi-runner tracking, peak-RSSI timestamp, dedup window; start = newest,
  finish = oldest passage; `UNI000–UNI999` filter.
- Dual-core split: **core 1** = measurement task only (UART → parser → tracker,
  priority 10, 1 ms polling); **core 0** = Wi-Fi, ESP-NOW, flash, HTTP, LCD,
  serial commands. Measurement task never prints (log queue).
- Flash storage (LittleFS on the `ffat` partition, fallback `spiffs`); writes
  are deferred while any tag is in the antenna field (max 15 s).
- Server upload in batches of ≤10 from a separate FreeRTOS task, ack only on
  HTTP 200, retry on failure, idempotent key `(gate, session, seq)`.
- ESP-NOW one-time clock sync; passages carry a `sync` ID.
- 20×4 I2C LCD: header (gate, count, Wi-Fi, sync, tags in field) + last 3 passages.
- Serial commands: `info`, `sync`, `dump`, `clear`.

Server:
- Passage ingest, results per section and overall (sum), synced-clock race
  time with fallback estimate (`≈`).
- Multiple races (one active), sections (gate pair + optional time window,
  single-gate laps), soft delete/restore/move of passages, runners per race
  with bulk import.
- Admin login (password from env, hashed session token in HttpOnly/SameSite cookie).
- Passages visible only in admin; public page shows results only.
- Automatic DB migrations from older schema versions.
- Deployment as systemd service (`server/deploy/install.sh`), tested on Ubuntu 24.04.
- 29 pytest tests.

## 4. In progress / not verified

**Nothing is half-implemented in the code**, but the firmware has **never been
compiled or run on real hardware** in this workflow – the build environment had
no access to the ESP32 toolchain. All firmware was verified only by compiling it
for the host with stub headers and running simulated tests (real threads instead
of FreeRTOS tasks, emulated R200 frames, emulated LCD, UDP instead of ESP-NOW).

Still to verify on hardware:
- Build in Arduino IDE (ESP32 core 2.x vs 3.x differences, e.g. ESP-NOW
  callback signature – both variants are handled with `#if`).
- R200 UART levels (3.3 V vs 5 V) and power supply; LCD I2C level shifting.
- ESP-NOW sync accuracy and Wi-Fi/ESP-NOW channel coexistence in the field.
- Timestamp jitter with real tags (repeat passes with one tag, watch `time_ms`).
- Task stack sizes (check `info` after ~1 h of operation).
- Server deployment on an actual Raspberry Pi 3 (only Ubuntu 24.04 container tested).

## 5. Key decisions and why

| Decision | Reason |
|---|---|
| Passage time = read with max RSSI | the runner is closest to the antenna at peak signal |
| Dedup window per gate; start keeps newest, finish keeps oldest | runners may cross the start repeatedly before starting; at the finish only the first crossing counts and runners linger near the antenna |
| Shared code as Arduino library + two thin sketches | one codebase for both gates; sketches differ only in config |
| ESP32-S3, measurement alone on core 1 | Wi-Fi, HTTP, flash and USB logging cannot delay timestamps |
| Deferred flash writes | a flash write stalls **both** cores (cache disabled) |
| `Tools → Events Run On: Core 0` | Arduino network-event task has priority 19 > measurement (10) |
| R200 on IO41/IO42, UART2 | free pins on H707 header; IO17/18 are modem RESET/PWRKEY; UART1 is reserved for the SIM7670G modem |
| LCD on IO2/IO1 | board's default I2C (LilyGO `BOARD_SDA/SCL_PIN`) |
| Own LCD driver | no external library to install; line-at-once I2C writes |
| Queue with independent consumers + ack | flash, server and LCD each progress independently; Wi-Fi outage doesn't block flash |
| Idempotent key `(gate, session, seq)`; random `session` per boot | safe resend after failures; seq restarts after reboot |
| One-time ESP-NOW sync (start = master) | exact race time without relying on network latency or server clock |
| FastAPI + SQLite | minimal code, no DB server, runs on Raspberry Pi 3 |
| Soft delete of passages | restorable; a gate cannot re-insert a deleted passage |
| Sections = gate pair + time window | supports stages with one moved gate pair, multiple pairs, or laps |

## 6. Known problems / limitations

- **Firmware untested on hardware** (see section 4).
- **Clock drift**: after the one-time sync, ESP32 crystals can drift tens of
  ppm → up to tens of ms over a 2-hour race. No drift correction yet.
- **Gates must not reboot after sync** (clocks reset). After a reboot the
  finish gate retries sync automatically; until then results fall back to estimates.
- **Start passage is held in RAM for the window (10 s)** before it is stored;
  a power loss in that window loses it.
- Flash writes are postponed up to 15 s; a continuous stream of runners can
  still force a write while tags are in the field (short timestamp delay, tens of ms).
- Timestamp resolution ≈ 1 ms (polling), plus UART RX timeout.
- Start antenna must not cover the waiting area (peak RSSI would be wrong).
- Raspberry Pi has no RTC: wall-clock times shown on the web depend on the Pi
  clock; do not let NTP jump it during a race (synced race times are unaffected).
- `/api/status` and `/api/races` still expose passage **counts** publicly (not the passages).
- The **T-SIM7670G-S3-Standard (H802)** board has a different pinout; IO41/42
  are taken there – pins would need to change.
- HTTP only (no TLS) on the local network; admin cookie is not `Secure`.

## 7. How to run and test

### Firmware (Arduino IDE)
1. File → Preferences → **Sketchbook location = repository root** (so the IDE
   finds `libraries/Casomira`).
2. In `brana_start/` and `brana_cil/` copy `secrets.example.h` → `secrets.h`
   and fill Wi-Fi SSID/password and `SERVER_URL` (e.g. `http://<server-ip>:8000/api/passages`).
3. Board settings: **ESP32S3 Dev Module**, USB CDC On Boot = Enabled, Flash
   Size = 16MB, Partition Scheme = **16M Flash (3MB APP/9.9MB FATFS)**,
   PSRAM = OPI PSRAM, **Events Run On = Core 0**.
4. Wiring: R200 TX→IO41, R200 RX←IO42, GND; LCD SDA→IO2, SCL→IO1 (via I2C
   level shifter if the LCD runs at 5 V). Power the R200 separately.
5. Before a race: power on start gate, then finish gate (in radio range), wait
   for `Sync: HOTOVO` on the finish gate's serial output; move gates without
   powering them off.

### Server (development)
```bash
cd server
python -m venv venv && . venv/bin/activate
pip install -r requirements-dev.txt
CASOMIRA_ADMIN_PASSWORD=<choose-one> uvicorn main:app --host 0.0.0.0 --port 8000
```
- Public results: `http://localhost:8000`, admin: `http://localhost:8000/admin`.
- Simulate two gates without hardware: `python simulate_gate.py --runners 10`
  (`--no-sync` for unsynced gates).
- Tests: `pytest tests` (29 tests).

### Server (production, Raspberry Pi OS 64-bit / Ubuntu)
```bash
sudo bash server/deploy/install.sh
```
Installs a systemd service, creates `/etc/casomira.env` with a generated admin
password (printed once; read it from that file later), opens port 8000 in ufw.
See `server/deploy/README.md` (static IP, Pi hotspot, backups, updates).

## 8. Next steps

1. **Hardware bring-up**: compile both sketches, check R200 communication
   (`Čtečka:` line on boot), region/power read-back, LCD detection, flash mount.
2. Measure timestamp jitter and ESP-NOW sync accuracy with real tags; tune
   `windowMs`, `tagLostMs`, TX power and antenna placement.
3. Check `info` for stack high-water marks after long runs; adjust stack sizes.
4. Optional: clock-drift correction (sync again after the race, scale times linearly).
5. Optional: persist the held start passage earlier, or shorten the start window.
6. Optional: LTE upload via the on-board SIM7670G modem (UART1 is kept free for it).
7. Optional: hide passage counts from public endpoints; CSV/PDF export of results.
8. Deploy and test the server on the actual Raspberry Pi 3.
