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

### Synchronizace času (ESP-NOW)

Startovní brána je **hlavní** (její hodiny jsou referenční), cílová
**podřízená**. Podřízená brána se po zapnutí **jednou** synchronizuje:
přes ESP-NOW pošle 30 dotazů, změří posun hodin (princip NTP) a použije
měření s nejkratší odezvou. Přesnost je typicky lepší než 1 ms.

Postup před závodem:
1. Zapni startovní bránu, pak cílovou – obě v dosahu rádia (klidně vedle sebe).
2. Na cílové bráně počkej na `Sync: HOTOVO – posun …` (příkaz `info` ukáže stav).
3. Brány odnes na místo **bez vypnutí** (powerbanka) – po restartu se hodiny
   ESP32 nulují a synchronizace se ztratí. Znovu: příkaz `sync` na cílové bráně.

Brány musí vysílat na stejném kanálu: buď jsou obě připojené ke stejné Wi-Fi,
nebo obě bez Wi-Fi (`WIFI_SSID ""` → kanál 1).

Průchody pak nesou `sync` (ID synchronizace) a časy ve společné časové
základně. Server čas závodníka spočítá přímo z hodin bran
(`time_ms` cíl − `time_ms` start), bez vlivu Wi-Fi a hodin serveru.
Krystal ESP32 se může odchylovat o desítky ppm – za 2 hodiny závodu se hodiny
bran mohou rozejít o desítky ms.

### ESP32-S3: měření na samostatném jádře

| jádro 1 (priorita 10) | jádro 0 |
|---|---|
| úloha **měření**: UART → R200 → filtr UNI → tracker → fronta průjezdů | Wi-Fi + ESP-NOW (ovladač ESP32), synchronizace času |
| hlídání a restart čtení čtečky | zápis do flash, odesílání na server, příkazy, výpisy |

- Úloha měření vybírá data z UARTu každou 1 ms – časová značka vznikne
  nejpozději ~1 ms po příjmu rámce, bez ohledu na Wi-Fi, server a výpisy.
- Úloha měření nic nevypisuje (výpis přes USB může blokovat) – zprávy posílá
  frontou systémové úloze na jádře 0.
- **Zápis do flash pozastaví obě jádra** (vypne cache). Proto se odkládá,
  dokud je nějaký čip v poli antény (nejvýš 15 s); průjezdy mezitím čekají
  v RAM. Wi-Fi neukládá nastavení do flash (`WiFi.persistent(false)`).
- Na jednojádrovém ESP32-C3 běží stejné úlohy na jednom jádře; úloha měření
  má nejvyšší prioritu.
- Příkaz `info` ukáže jádra úloh a volné místo v jejich zásobnících.

**Zapojení ESP32-S3:** R200 TX → GPIO18, R200 RX ← GPIO17, GND.
GPIO19/20 jsou na S3 linky USB – nepoužívat. (ESP32-C3: GPIO20/21.)
Arduino IDE: Board **ESP32S3 Dev Module** (nebo konkrétní deska),
USB CDC On Boot → Enabled, Partition Scheme s datovým oddílem (SPIFFS/LittleFS).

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
| `TimeSync.h/.cpp` | jednorázová synchronizace času bran přes ESP-NOW (hlavní / podřízená brána) |
| `GateApp.h/.cpp` | společný program brány (`gateSetup`, `gateLoop`), nastavení `GateConfig` |
| `R200.h/.cpp` | komunikace se čtečkou, každé čtení = `Tag` s časovou značkou |
| `PassageTracker.h/.cpp` | tabulka štítků v poli; průchod = čtení s nejsilnějším RSSI; ochranné okno, režim start (nejnovější) / cíl (nejstarší) |
| `Passage.h/.cpp` | záznam průchodu, převod na CSV a JSON, filtr ID `UNI000–UNI999` |
| `FlashStore.h/.cpp` | ukládání průchodů do souboru `/passages.csv` v interní flash (LittleFS) |
| `ServerClient.h/.cpp` | odesílání průchodů na server (HTTP POST JSON, dávky) – běží v samostatné FreeRTOS úloze, aby čekání na síť neblokovalo čtení štítků |
| `PassageLog.h/.cpp` | kruhová fronta průchodů; flash a server mají vlastní kurzor a potvrzují (`ack`) až úspěšný zápis/odeslání |

Jednoznačný klíč průchodu: `(gate, session, seq)` – `session` je náhodné číslo
z každého startu ESP32, server podle klíče zahodí duplicitně odeslané záznamy.

CSV: `gate,session,seq,id,epc,time_ms,first_ms,last_ms,rssi_max,reads,sync`
(soubor ve flash se starší hlavičkou se při startu přejmenuje na `passages.csv.oldN`)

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
