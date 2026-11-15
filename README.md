Repozitář k bakalářce

## Struktura

```
brana_start/brana_start.ino   sketch STARTOVNÍ brány (jen nastavení)
brana_cil/brana_cil.ino       sketch CÍLOVÉ brány (jen nastavení)
libraries/Casomira/src/       společný kód obou bran (Arduino knihovna)
server/                       server s databází a webovým rozhraním
```

## Startovní a cílová brána

| | start (`brana_start`) | cíl (`brana_cil`) |
|---|---|---|
| platí průchod | **nejnovější** | **nejstarší** |
| ochranné okno (výchozí) | 10 s | 30 s |
| další průchody v okně | nahradí podržený průchod | ignorují se (a okno prodlouží) |
| uložení / odeslání | po uplynutí okna bez čtení | hned po opuštění pole antény |

Průchody stejného čipu bližší než ochranné okno se sloučí do jednoho záznamu
(ochrana proti duplicitnímu čtení). Čas průchodu = čtení s nejsilnějším RSSI.

### Arduino IDE

1. **File → Preferences → Sketchbook location** nastav na složku repozitáře
   (`RFID-timing`). IDE pak najde knihovnu `libraries/Casomira`.
   (Případně zkopíruj `libraries/Casomira` do `Dokumenty/Arduino/libraries`.)
2. Otevři `brana_start/brana_start.ino` nebo `brana_cil/brana_cil.ino`.
3. V dané složce zkopíruj `secrets.example.h` jako `secrets.h` a vyplň.
4. **Tools → USB CDC On Boot → Enabled**, **Partition Scheme** s datovým oddílem.

## Zpracování průchodů (`libraries/Casomira/src/`)

```
R200 ──UART──> R200 (ovladač) ──Tag──> PassageTracker ──Passage──> PassageLog ──┬──> flash ESP32 (CSV)
                                       (více štítků,              (fronta v RAM, └──> webový server (JSON)
                                        max RSSI, ochranné okno)   2 nezávislí čtenáři)
```

| Soubor | Účel |
|---|---|
| `GateApp.h/.cpp` | společný program brány (`gateSetup`, `gateLoop`), nastavení `GateConfig` |
| `R200.h/.cpp` | komunikace se čtečkou, každé čtení = `Tag` s časovou značkou |
| `PassageTracker.h/.cpp` | tabulka štítků v poli; průchod = čtení s nejsilnějším RSSI; ochranné okno, režim start (nejnovější) / cíl (nejstarší) |
| `Passage.h/.cpp` | záznam průchodu, převod na CSV a JSON, filtr ID `UNI000–UNI999` |
| `FlashStore.h/.cpp` | ukládání průchodů do souboru `/passages.csv` v interní flash (LittleFS) |
| `ServerClient.h/.cpp` | odesílání průchodů na server (HTTP POST JSON, dávky) – běží v samostatné FreeRTOS úloze, aby čekání na síť neblokovalo čtení štítků |
| `PassageLog.h/.cpp` | kruhová fronta průchodů; flash a server mají vlastní kurzor a potvrzují (`ack`) až úspěšný zápis/odeslání |

Jednoznačný klíč průchodu: `(gate, session, seq)` – `session` je náhodné číslo
z každého startu ESP32, server podle klíče zahodí duplicitně odeslané záznamy.

CSV: `gate,session,seq,id,epc,time_ms,first_ms,last_ms,rssi_max,reads`

## Wi-Fi

1. V `brana_start/` i `brana_cil/` zkopíruj `secrets.example.h` jako `secrets.h`.
2. Vyplň `WIFI_SSID` a `WIFI_PASSWORD` (ESP32 umí jen 2,4 GHz sítě).
3. `secrets.h` je v `.gitignore` – heslo se do repozitáře nedostane.

ESP32 se připojuje na pozadí a při výpadku se samo připojí znovu. Čtení
štítků i zápis do flash běží bez ohledu na Wi-Fi; průchody pro server čekají
ve frontě a odešlou se po připojení.

## Ukládání do interní flash

Průchody se zapisují do `/passages.csv` v interní flash ESP32 (LittleFS)
a přežijí restart i výpadek napájení.

- Arduino IDE: **Tools -> Partition Scheme** musí obsahovat datový oddíl,
  např. „Default 4MB with spiffs“ (~1,5 MB = přes 15 000 průchodů).
- Při prvním spuštění se oddíl sám naformátuje.
- Příkazy v Serial Monitoru (konec řádku „Newline“):
  `info` – obsazení flash, `dump` – vypíše CSV, `clear` – smaže průchody.

## Server

Lokální webový server s databází je ve složce [`server/`](server/README.md)
(Python, FastAPI, SQLite). Brány na něj posílají průchody, webové rozhraní
zobrazuje průchody živě a výsledky. Adresu serveru nastav v `secrets.h`
(`SERVER_URL`).
