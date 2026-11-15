#pragma once

#include <Arduino.h>

// Jeden dokončený průchod závodníka bránou – základní záznam, který se
// ukládá do flash paměti i posílá na server. Má pevnou velikost a neobsahuje
// žádné ukazatele, takže se dá bez problémů kopírovat do fronty.
//
// Jednoznačný klíč záznamu je trojice (brána, relace, seq):
//   - brána   – ID brány (např. "START", "FINISH")
//   - relace  – náhodné číslo vygenerované při každém startu ESP32
//               (seq se po resetu číslují znovu od 1, relace je odliší)
//   - seq     – pořadové číslo průchodu v rámci relace
// Server podle tohoto klíče pozná duplicitu, když se stejný záznam
// pošle znovu (např. po výpadku Wi-Fi), a může ho bezpečně ignorovat.

static const uint8_t PASSAGE_EPC_MAX = 32;  // běžné štítky mají EPC 12 B

struct Passage {
  uint32_t seq;                   // pořadové číslo (přiděluje PassageLog)
  uint8_t  epc[PASSAGE_EPC_MAX];  // EPC štítku (bajty)
  uint8_t  epcLen;
  uint32_t timeMs;                // čas průchodu = čtení s nejsilnějším RSSI
  uint32_t firstMs;               // první čtení štítku
  uint32_t lastMs;                // poslední čtení štítku
  int8_t   peakRssi;              // nejsilnější RSSI (dBm)
  uint16_t readCount;             // počet čtení během průchodu
  uint32_t syncId;                // ID synchronizace času (0 = časy jen z místních
                                  // hodin brány); stejné syncId = společná časová základna
};

// Hlavička CSV souboru – pořadí sloupců odpovídá passageToCsv()
extern const char PASSAGE_CSV_HEADER[];

// Převede průchod na jeden řádek CSV (bez znaku konce řádku).
// Vrací délku textu, nebo 0, když se nevejde do bufferu.
size_t passageToCsv(const Passage &p, const char *gateId, uint32_t sessionId,
                    char *out, size_t outLen);

// Převede průchod na JSON objekt pro odeslání na webový server.
// sentMs = millis() v okamžiku odeslání – server z rozdílu sentMs - timeMs
// dopočítá skutečný čas průchodu.
// Vrací délku textu, nebo 0, když se nevejde do bufferu.
size_t passageToJson(const Passage &p, const char *gateId, uint32_t sessionId,
                     uint32_t sentMs, char *out, size_t outLen);

// ID závodníka jako text (ASCII z posledních 6 bajtů EPC). Znaky, které by rozbily CSV nebo
// JSON (čárka, uvozovky, zpětné lomítko), nahradí '_'.
void passageIdText(const Passage &p, char *out, size_t outLen);

// Ověří, že EPC patří závodníkovi: ID (posledních 6 bajtů EPC) má tvar
// UNI000 až UNI999 – předpona RUNNER_ID_PREFIX a za ní 3 číslice.
// Úvodní bajty EPC (před ID) se nekontrolují.
static const char RUNNER_ID_PREFIX[] = "UNI";
bool isRunnerEpc(const uint8_t *epc, uint8_t len);

// Převede ms od startu ESP32 na text "hh:mm:ss.mmm"
void formatTimeMs(uint32_t ms, char *out, size_t outLen);
