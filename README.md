Repozitář k bakalářce

## Časomíra – zpracování průchodů (`R200_reader/`)

```
R200 ──UART──> R200 (ovladač) ──Tag──> PassageTracker ──Passage──> PassageLog ──┬──> SD karta (CSV)
                                       (více štítků,              (fronta v RAM, └──> webový server (JSON)
                                        max RSSI, zámek)           2 nezávislí čtenáři)
```

| Soubor | Účel |
|---|---|
| `R200.h/.cpp` | komunikace se čtečkou, každé čtení = `Tag` s časovou značkou |
| `PassageTracker.h/.cpp` | tabulka štítků v poli; průchod = čtení s nejsilnějším RSSI; zámek proti dvojímu započtení |
| `Passage.h/.cpp` | záznam průchodu + převod na CSV řádek a JSON |
| `PassageLog.h/.cpp` | kruhová fronta průchodů; SD a server mají vlastní kurzor a potvrzují (`ack`) až úspěšný zápis/odeslání |

Jednoznačný klíč průchodu: `(gate, session, seq)` – `session` je náhodné číslo
z každého startu ESP32, server podle klíče zahodí duplicitně odeslané záznamy.

CSV: `gate,session,seq,id,epc,time_ms,first_ms,last_ms,rssi_max,reads`

## Wi-Fi

1. Zkopíruj `R200_reader/secrets.example.h` jako `R200_reader/secrets.h`.
2. Vyplň `WIFI_SSID` a `WIFI_PASSWORD` (ESP32 umí jen 2,4 GHz sítě).
3. `secrets.h` je v `.gitignore` – heslo se do repozitáře nedostane.

ESP32 se připojuje na pozadí a při výpadku se samo připojí znovu. Čtení
štítků i zápis na SD běží bez ohledu na Wi-Fi; průchody pro server čekají
ve frontě a odešlou se po připojení.
