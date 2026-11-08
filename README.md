Repozitář k bakalářce

## Časomíra – zpracování průchodů (`R200_reader/`)

```
R200 ──UART──> R200 (ovladač) ──Tag──> PassageTracker ──Passage──> PassageLog ──┬──> flash ESP32 (CSV)
                                       (více štítků,              (fronta v RAM, └──> webový server (JSON)
                                        max RSSI, zámek)           2 nezávislí čtenáři)
```

| Soubor | Účel |
|---|---|
| `R200.h/.cpp` | komunikace se čtečkou, každé čtení = `Tag` s časovou značkou |
| `PassageTracker.h/.cpp` | tabulka štítků v poli; průchod = čtení s nejsilnějším RSSI; zámek proti dvojímu započtení |
| `Passage.h/.cpp` | záznam průchodu + převod na CSV řádek a JSON |
| `FlashStore.h/.cpp` | ukládání průchodů do souboru `/passages.csv` v interní flash (LittleFS) |
| `ServerClient.h/.cpp` | odesílání průchodů na server (HTTP POST JSON, dávky) – běží v samostatné FreeRTOS úloze, aby čekání na síť neblokovalo čtení štítků |
| `PassageLog.h/.cpp` | kruhová fronta průchodů; flash a server mají vlastní kurzor a potvrzují (`ack`) až úspěšný zápis/odeslání |

Jednoznačný klíč průchodu: `(gate, session, seq)` – `session` je náhodné číslo
z každého startu ESP32, server podle klíče zahodí duplicitně odeslané záznamy.

CSV: `gate,session,seq,id,epc,time_ms,first_ms,last_ms,rssi_max,reads`

## Wi-Fi

1. Zkopíruj `R200_reader/secrets.example.h` jako `R200_reader/secrets.h`.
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
