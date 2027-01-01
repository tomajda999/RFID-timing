Repozitář k bakalářce

![Architektura systému](docs/architektura.png)

Schéma architektury: [`docs/architektura.svg`](docs/architektura.svg) (vektorové) a
[`docs/architektura.png`](docs/architektura.png) (3200 × 2000 px).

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

### Měření na samostatném jádře (ESP32-S3)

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
- Příkaz `info` ukáže jádra úloh a volné místo v jejich zásobnících.

### Deska LilyGO T-SIM7670G-ESP32S3 (H707) a zapojení R200

| R200 | deska | poznámka |
|---|---|---|
| TX | **IO41** | RX ESP32, UART2 (`Serial2`) |
| RX | **IO42** | TX ESP32, UART2 |
| GND | GND | společná zem |
| VCC | samostatný zdroj | ne z pinu 3V3 desky (proudové špičky čtečky) |

UART1 (`Serial1`) je na desce vyhrazený pro modem SIM7670G. Obsazené piny
(nepoužívat): IO9/10/11/17/18/3 modem, IO4/5 baterie a solár, IO12 LED,
IO13/14/21/47 microSD, IO35–37 PSRAM, IO19/20 USB, IO0/3/45/46 start čipu.
Volné: IO1/2/6/7/8/15/16/38/39/40/41/42/48. Napětí na RX pinu max. 3,3 V –
má-li R200 5V logiku, dej na jeho TX dělič napětí.

Arduino IDE (podle LilyGO): Board **ESP32S3 Dev Module**, USB CDC On Boot →
Enabled, Flash Size → 16MB, Partition Scheme → **16M Flash (3MB APP/9.9MB FATFS)**
(oddíl použije LittleFS, ~9,9 MB pro průjezdy), PSRAM → OPI PSRAM,
**Events Run On → Core 0** (úloha událostí Wi-Fi má prioritu 19 – na jádře 1
by přerušovala měření), Arduino Runs On → Core 1 (výchozí; `loop()` jen spí).

### LCD displej 20x4 (I2C, volitelný)

| LCD (převodník PCF8574) | deska |
|---|---|
| SDA | **IO2** |
| SCL | **IO1** |
| VCC | 5 V |
| GND | GND |

IO1/IO2 jsou na desce LilyGO výchozí I2C (`BOARD_SDA_PIN` / `BOARD_SCL_PIN`).
Adresu displeje (obvykle 0x27 nebo 0x3F) brána najde sama; bez displeje
funguje normálně. Ovladač je vlastní (`Lcd2004.h/.cpp`), žádná knihovna se
neinstaluje. Displej se obsluhuje na jádře 0 – měření nezdržuje.

```
FINISH #128  WS P1     brána, počet průjezdů, W = Wi-Fi, S = čas synchronizován,
>UNI004 00:12:34.56    P = čipů v poli; 3 poslední průjezdy (nejnovější nahoře,
 UNI017 00:12:31.02    čas podle hodin brány – po synchronizaci společný čas)
 UNI002 00:12:20.77
```

**Napájení a úrovně:** modul LCD 2004 potřebuje 5 V a jeho převodník má
pull-up odpory SDA/SCL na 5 V – piny ESP32 snesou jen 3,3 V. Mezi displej
a desku dej obousměrný převodník úrovní I2C (modul s BSS138), nebo z převodníku
odpájej pull-up odpory a dej 4,7 kΩ na 3,3 V. Kontrast nastav trimrem na
zadní straně displeje.

Pozor: verze **T-SIM7670G-S3-Standard (H802)** má jiné zapojení (IO41/42
jsou tam kamera a modem) – pro ni je potřeba zvolit jiné piny.

### Arduino IDE

1. **File → Preferences → Sketchbook location** nastav na složku repozitáře
   (`RFID-timing`). IDE pak najde knihovnu `libraries/Casomira`.
   (Případně zkopíruj `libraries/Casomira` do `Dokumenty/Arduino/libraries`.)
2. Otevři `brana_start/brana_start.ino` nebo `brana_cil/brana_cil.ino`.
3. V dané složce zkopíruj `secrets.example.h` jako `secrets.h` a vyplň.
4. Nastavení desky viz „Deska LilyGO T-SIM7670G-ESP32S3“ výše.

## Zpracování průchodů (`libraries/Casomira/src/`)

```
R200 ──UART──> R200 (ovladač) ──Tag──> PassageTracker ──Passage──> PassageLog ──┬──> flash ESP32 (CSV)
                                       (více štítků,              (fronta v RAM, └──> webový server (JSON)
                                        max RSSI, ochranné okno)   2 nezávislí čtenáři)
```

| Soubor | Účel |
|---|---|
| `Lcd2004.h/.cpp` | ovladač LCD 20x4 přes I2C (PCF8574 + HD44780) |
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

- Arduino IDE: **Tools -> Partition Scheme → 16M Flash (3MB APP/9.9MB FATFS)**;
  oddíl `ffat` použije LittleFS (~9,9 MB = přes 100 000 průjezdů).
  Funguje i schéma s oddílem `spiffs`.
- Při prvním spuštění se oddíl sám naformátuje.
- Příkazy v Serial Monitoru (konec řádku „Newline“):
  `info` – obsazení flash, `dump` – vypíše CSV, `clear` – smaže průchody.

## Server

Lokální webový server s databází je ve složce [`server/`](server/README.md)
(Python, FastAPI, SQLite). Brány na něj posílají průchody, webové rozhraní
zobrazuje průchody živě a výsledky. Adresu serveru nastav v `secrets.h`
(`SERVER_URL`).
