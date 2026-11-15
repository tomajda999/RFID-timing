// Časomíra – čtení UHF štítků závodníků čtečkou R200 na ESP32-C3
// pomocí opakované inventury (multi poll, příkaz 0x27)
//
// Zapojení:  R200 TX -> GPIO20 (RX ESP32)
//            R200 RX <- GPIO21 (TX ESP32)
//            GND společná
//
// Arduino IDE: Tools -> USB CDC On Boot -> Enabled
// (GPIO20/21 jsou na C3 výchozí piny UART0, Serial proto musí jít přes USB)

#include "R200.h"
#include "Passage.h"
#include "PassageTracker.h"
#include "PassageLog.h"
#include "WifiConn.h"
#include "FlashStore.h"
#include "ServerClient.h"
#include "secrets.h"   // WIFI_SSID, WIFI_PASSWORD, SERVER_URL – vytvoř podle secrets.example.h

#ifndef SERVER_URL       // starší secrets.h bez serveru -> odesílání vypnuto
#define SERVER_URL     ""
#endif
#ifndef SERVER_API_KEY
#define SERVER_API_KEY ""
#endif

#define R200_RX_PIN   20
#define R200_TX_PIN   21
#define R200_BAUD     115200

const uint8_t  READER_REGION     = R200::REGION_EUROPE;  // EU pásmo 865–868 MHz
const uint16_t READER_POWER_CDBM = 2600;   // vysílací výkon v setinách dBm (2600 = 26 dBm)

const uint16_t MULTI_POLL_COUNT  = 65535;  // počet inventur v jednom běhu (max)
const uint32_t READER_IDLE_MS    = 2000;   // čtečka tak dlouho mlčí -> spustit multi poll znovu
const uint32_t TAG_LOST_MS       = 1000;   // po jaké době bez čtení je průchod dokončen
const uint32_t LOCKOUT_MS        = 30000;  // jak dlouho po průchodu se štítek ignoruje

const char GATE_ID[] = "FINISH";           // ID brány v ukládaných datech ("START" / "FINISH")
const char HOSTNAME[] = "casomira-finish"; // jméno ESP32 v síti
const char PASSAGES_FILE[] = "/passages.csv";  // soubor s průchody ve flash
const uint32_t FLASH_RETRY_MS = 5000;      // po chybě zápisu do flash zkusit znovu za
const uint32_t SERVER_RETRY_MS = 5000;     // po chybě odeslání na server zkusit znovu za
const uint8_t  SERVER_BATCH = 10;          // max. průchodů v jednom HTTP požadavku
const uint32_t NET_TASK_STACK = 8192;      // velikost zásobníku síťové úlohy v bajtech
const uint32_t NET_TASK_PERIOD_MS = 50;    // jak často síťová úloha kontroluje frontu

R200           reader(Serial1);
PassageTracker tracker(TAG_LOST_MS, LOCKOUT_MS);
PassageLog     passageLog;
WifiConn       wifi;
FlashStore     flash;
ServerClient   server;

uint32_t sessionId = 0;    // náhodné ID relace – mění se při každém startu ESP32
uint32_t lastRestart = 0;  // kdy byl naposledy spuštěn multi poll
uint32_t foreignReads = 0; // počet čtení cizích štítků (mimo UNI000–UNI999)
uint32_t lastFlashFail = 0;
bool     flashFailed = false;
uint32_t lastServerFail = 0;   // používá jen síťová úloha
bool     serverFailed = false;  // používá jen síťová úloha
TaskHandle_t netTask = nullptr;

// Volá knihovna R200 pro každé přečtení štítku – předá ho trackeru.
// Multi poll čte desítky krát za sekundu, vypisuje se jen začátek průchodu.
void onTag(const R200::Tag &tag) {
  // jen štítky závodníků (UNI000–UNI999); ostatní se zahodí hned tady,
  // takže nezabírají tabulku štítků a neukládají se do flash ani na server
  if (!isRunnerEpc(tag.epc, tag.epcLen)) {
    foreignReads++;
    return;
  }

  PassageTracker::ReadResult r = tracker.onRead(tag);

  if (r == PassageTracker::READ_NEW) {
    char t[16], id[R200::MAX_EPC_LEN + 1];
    formatTimeMs(tag.timestampMs, t, sizeof(t));
    R200::epcToAscii(tag, id, sizeof(id));
    Serial.printf("[%s] Štítek v poli: ID=\"%s\"  RSSI=%d dBm\n", t, id, tag.rssi);
  } else if (r == PassageTracker::READ_TABLE_FULL) {
    Serial.println("VAROVÁNÍ: tabulka štítků je plná, čtení ztraceno");
  }
}

// Volá tracker, když je průchod dokončen – uloží ho do fronty
void onPassage(const Passage &p) {
  uint32_t seq = passageLog.push(p);

  char id[PASSAGE_EPC_MAX + 1], t[16];
  passageIdText(p, id, sizeof(id));
  formatTimeMs(p.timeMs, t, sizeof(t));
  Serial.printf(">>> PRŮCHOD #%lu: ID=\"%s\"  čas=%s  RSSI max=%d dBm  (%u čtení)\n",
                (unsigned long)seq, id, t, p.peakRssi, p.readCount);
}

// Zapíše nové průchody z fronty do souboru v interní flash.
// Záznam se potvrdí (ack) až po úspěšném zápisu. Když zápis selže
// (např. plná flash), záznamy zůstanou ve frontě a zkusí se za FLASH_RETRY_MS.
void processFlashQueue() {
  if (flashFailed && millis() - lastFlashFail < FLASH_RETRY_MS) return;

  Passage p;
  char line[200];
  while (passageLog.peek(PassageLog::FLASH, p)) {
    bool ok = passageToCsv(p, GATE_ID, sessionId, line, sizeof(line)) &&
              flash.append(line);
    if (!ok) {
      flashFailed = true;
      lastFlashFail = millis();
      Serial.printf("CHYBA: zápis průchodu #%lu do flash selhal (obsazeno %u / %u B)\n",
                    (unsigned long)p.seq, (unsigned)flash.usedBytes(),
                    (unsigned)flash.totalBytes());
      return;
    }
    flashFailed = false;
    Serial.printf("  FLASH <- %s\n", line);
    passageLog.ack(PassageLog::FLASH, p.seq);
  }
}

// Odešle čekající průchody na server – až SERVER_BATCH najednou jako JSON
// pole. Běží v síťové úloze (networkTask), ne v loop(). Záznamy se potvrdí (ack) až po odpovědi 200, jinak zůstanou ve
// frontě a zkusí se znovu za SERVER_RETRY_MS. Duplicitní odeslání nevadí,
// server je podle (gate, session, seq) pozná a přeskočí.
void processServerQueue() {
  if (!server.enabled() || !wifi.connected()) return;
  if (serverFailed && millis() - lastServerFail < SERVER_RETRY_MS) return;
  if (passageLog.pending(PassageLog::SERVER) == 0) return;

  static Passage batch[SERVER_BATCH];
  static char body[SERVER_BATCH * 260 + 4];
  uint8_t count = passageLog.peekBatch(PassageLog::SERVER, batch, SERVER_BATCH);
  if (!count) return;

  // JSON se skládá z kopií záznamů – fronta mezitím není zamčená
  size_t len = 0;
  uint32_t sentMs = millis();
  body[len++] = '[';
  for (uint8_t i = 0; i < count; i++) {
    if (i) body[len++] = ',';
    size_t n = passageToJson(batch[i], GATE_ID, sessionId, sentMs,
                             body + len, sizeof(body) - len - 2);
    if (!n) {             // nevešlo se (nemělo by nastat) – poslat jen to, co je hotové
      if (i) len--;       // odebrat čárku
      count = i;
      break;
    }
    len += n;
  }
  body[len++] = ']';
  body[len] = '\0';
  if (!count) return;
  uint32_t lastSeq = batch[count - 1].seq;

  int code = server.post(body, len);

  if (code == 200) {
    passageLog.ack(PassageLog::SERVER, lastSeq);
    serverFailed = false;
    Serial.printf("  WEB <- %u průchodů odesláno (do #%lu)\n", count, (unsigned long)lastSeq);
  } else if (code == 400 || code == 413 || code == 422) {
    // server data odmítl jako neplatná – opakování by nepomohlo a frontu
    // by zablokovalo. Data zůstávají uložená ve flash.
    passageLog.ack(PassageLog::SERVER, lastSeq);
    Serial.printf("CHYBA: server odmítl průchody do #%lu (HTTP %d), přeskočeno\n",
                  (unsigned long)lastSeq, code);
  } else {
    serverFailed = true;
    lastServerFail = millis();
    Serial.printf("CHYBA: odeslání na server selhalo (%d%s), čeká %lu průchodů\n", code,
                  code == 401 ? " – špatný API klíč" : (code < 0 ? " – server nedostupný" : ""),
                  (unsigned long)passageLog.pending(PassageLog::SERVER));
  }
}

// Síťová úloha (FreeRTOS task) – odesílání na server běží mimo loop().
// Čekání na odpověď serveru (až 1,5 s) tak neblokuje zpracování dat ze
// čtečky a časové značky čtení se nezpožďují. ESP32-C3 má jedno jádro:
// zatímco tato úloha čeká na síť, plánovač mezitím spouští loop().
// S loop() sdílí jen frontu passageLog (chráněnou zámkem) a objekt wifi
// (jen čtení stavu).
void networkTask(void *) {
  for (;;) {
    processServerQueue();
    vTaskDelay(pdMS_TO_TICKS(NET_TASK_PERIOD_MS));
  }
}

void startNetworkTask() {
  if (!server.enabled()) return;
  // priorita 1 = stejná jako loop(); úlohy se střídají a síťová úloha
  // většinu času stejně jen čeká na síť nebo spí ve vTaskDelay()
  xTaskCreate(networkTask, "net", NET_TASK_STACK, nullptr, 1, &netTask);
}

// Čeká zadaný čas a mezitím zpracovává data od čtečky
void waitAndProcess(uint32_t ms) {
  uint32_t t = millis();
  while (millis() - t < ms) reader.loop();
}

// Zastaví případnou běžící inventuru a spustí novou
void restartMultiPoll() {
  reader.stopMultiPoll();
  waitAndProcess(50);
  reader.startMultiPoll(MULTI_POLL_COUNT);
  lastRestart = millis();
  Serial.println("Multi poll spuštěn");
}

// Nastaví region a vysílací výkon a zpětně je přečte pro kontrolu.
// Volá se, když čtečka nečte (před spuštěním multi pollu).
void configureReader() {
  reader.setRegion(READER_REGION);
  waitAndProcess(100);
  reader.requestRegion();
  waitAndProcess(100);
  Serial.printf("Region: %s", R200::regionName(reader.region()));
  if (reader.region() != READER_REGION) {
    Serial.printf("  (CHYBA – požadováno %s, kód chyby 0x%02X)",
                  R200::regionName(READER_REGION), reader.lastError());
  }
  Serial.println();

  reader.setPower(READER_POWER_CDBM);
  waitAndProcess(100);
  reader.requestPower();
  waitAndProcess(100);
  if (reader.powerCentiDbm() < 0) {
    Serial.print("Výkon: neznámý");
  } else {
    Serial.printf("Výkon: %.2f dBm", reader.powerCentiDbm() / 100.0);
  }
  if (reader.powerCentiDbm() != READER_POWER_CDBM) {
    Serial.printf("  (CHYBA – požadováno %.2f dBm, kód chyby 0x%02X)",
                  READER_POWER_CDBM / 100.0, reader.lastError());
  }
  Serial.println();
}

// Jednoduché příkazy ze sériové linky (Serial Monitor, konec řádku "Newline"):
//   info  – velikost souboru a obsazení flash
//   dump  – vypíše všechny uložené průchody (CSV)
//   clear – smaže všechny uložené průchody
void processSerialCommands() {
  static char cmd[16];
  static uint8_t len = 0;

  while (Serial.available()) {
    char c = (char)Serial.read();
    if (c != '\n' && c != '\r') {
      if (len < sizeof(cmd) - 1) cmd[len++] = c;
      continue;
    }
    if (len == 0) continue;
    cmd[len] = '\0';
    len = 0;

    if (strcmp(cmd, "info") == 0) {
      Serial.printf("Flash: %s  %u B, obsazeno %u / %u B, průchodů v této relaci %lu\n",
                    PASSAGES_FILE, (unsigned)flash.fileSize(), (unsigned)flash.usedBytes(),
                    (unsigned)flash.totalBytes(), (unsigned long)passageLog.total());
      Serial.printf("Ignorovaná čtení cizích štítků (mimo %s000–%s999): %lu\n",
                    RUNNER_ID_PREFIX, RUNNER_ID_PREFIX, (unsigned long)foreignReads);
      Serial.printf("Server: čeká na odeslání %lu, ztraceno přetečením fronty %lu\n",
                    (unsigned long)passageLog.pending(PassageLog::SERVER),
                    (unsigned long)passageLog.dropped(PassageLog::SERVER));
      if (netTask) {
        // kolik bajtů zásobníku síťové úlohy nebylo nikdy použito –
        // když se blíží nule, zvětšit NET_TASK_STACK
        Serial.printf("Síťová úloha: volný zásobník min. %u B z %lu B\n",
                      (unsigned)uxTaskGetStackHighWaterMark(netTask),
                      (unsigned long)NET_TASK_STACK);
      }
    } else if (strcmp(cmd, "dump") == 0) {
      // výpis velkého souboru trvá – čtení po dobu výpisu zastavíme,
      // aby nepřetekl buffer UARTu čtečky
      reader.stopMultiPoll();
      Serial.printf("----- začátek %s -----\n", PASSAGES_FILE);
      flash.dump(Serial);
      Serial.println("----- konec -----");
      restartMultiPoll();
    } else if (strcmp(cmd, "clear") == 0) {
      Serial.println(flash.clear() ? "Flash: průchody smazány" : "Flash: mazání selhalo");
    } else {
      Serial.printf("Neznámý příkaz \"%s\" (info / dump / clear)\n", cmd);
    }
  }
}

void setup() {
  Serial.begin(115200);
  delay(1000);
  Serial.println("R200 + ESP32-C3 (multi poll)");

  sessionId = esp_random();
  Serial.printf("Brána: %s  relace: %08lX\n", GATE_ID, (unsigned long)sessionId);

  flash.begin(PASSAGES_FILE, PASSAGE_CSV_HEADER);
  wifi.begin(WIFI_SSID, WIFI_PASSWORD, HOSTNAME);  // připojuje se na pozadí
  server.begin(SERVER_URL, SERVER_API_KEY);
  Serial.printf("Server: %s\n", server.enabled() ? SERVER_URL : "vypnuto (SERVER_URL v secrets.h)");

  reader.begin(R200_BAUD, R200_RX_PIN, R200_TX_PIN);
  reader.onTag(onTag);
  tracker.onPassage(onPassage);

  // čtečka mohla zůstat v inventuře z doby před resetem ESP32
  reader.stopMultiPoll();
  waitAndProcess(100);

  // ověření komunikace
  reader.requestHardwareVersion();
  waitAndProcess(500);

  if (reader.hardwareVersion()[0]) {
    Serial.printf("Čtečka: %s\n", reader.hardwareVersion());
  } else {
    Serial.println("Čtečka neodpovídá – zkontroluj zapojení RX/TX a baudrate");
  }

  configureReader();
  restartMultiPoll();
  startNetworkTask();
}

void loop() {
  reader.loop();

  // multi poll po MULTI_POLL_COUNT inventurách sám skončí – když čtečka
  // delší dobu nic nepošle, spustíme ji znovu
  if (millis() - reader.lastFrameMillis() > READER_IDLE_MS &&
      millis() - lastRestart > READER_IDLE_MS) {
    restartMultiPoll();
  }

  wifi.loop();
  tracker.update(millis());
  processFlashQueue();   // odesílání na server běží v networkTask()
  processSerialCommands();
}
