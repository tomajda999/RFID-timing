#include "GateApp.h"
#include <stdarg.h>
#include "Passage.h"
#include "PassageLog.h"
#include "WifiConn.h"
#include "FlashStore.h"
#include "ServerClient.h"
#include "TimeSync.h"
#include "Lcd2004.h"

// Společný program brány – dříve R200_reader.ino. Nastavení dodává sketch
// (brana_start / brana_cil) přes GateConfig.

static const uint16_t MULTI_POLL_COUNT  = 65535;  // počet inventur v jednom běhu (max)
static const uint32_t READER_IDLE_MS    = 2000;   // čtečka tak dlouho mlčí -> spustit multi poll znovu
static const char PASSAGES_FILE[] = "/passages.csv";  // soubor s průchody ve flash
static const uint32_t FLASH_RETRY_MS = 5000;      // po chybě zápisu do flash zkusit znovu za
static const uint32_t SERVER_RETRY_MS = 5000;     // po chybě odeslání na server zkusit znovu za
static const uint8_t  SERVER_BATCH = 10;          // max. průchodů v jednom HTTP požadavku
static const uint32_t NET_TASK_STACK = 8192;      // velikost zásobníku síťové úlohy v bajtech
static const uint32_t NET_TASK_PERIOD_MS = 50;    // jak často síťová úloha kontroluje frontu
static const uint32_t FLASH_MAX_DEFER_MS = 15000; // zápis do flash odložit nejvýš o tuto dobu

// ------------------------------------------------------------------ rozdělení na jádra
//
// Kód je pro ESP32-S3 (LilyGO T-SIM7670G-S3), který má 2 jádra. Měření
// (čtečka, časové značky, tracker) běží samo na jádře 1 s vysokou prioritou,
// nic jiného ho tam nepřerušuje. Vše ostatní – Wi-Fi a jeho ovladač, ESP-NOW,
// zápis do flash, odesílání na server, výpisy do Serial – běží na jádře 0
// (tam je i Wi-Fi ovladač ESP32).
//
//   jádro 1:  timingTask   (priorita 10)  UART -> R200 -> filtr -> tracker -> fronta průchodů
//   jádro 0:  systemTask   (priorita 2)   Wi-Fi, sync, flash, příkazy, výpisy
//             networkTask  (priorita 1)   HTTP na server
//
// Úlohy si předávají data jen přes fronty chráněné zámkem (PassageLog,
// fronta výpisů) a pár 32bitových příznaků (zápis/čtení je atomické).
#if !CONFIG_IDF_TARGET_ESP32S3 || CONFIG_FREERTOS_UNICORE
#error "Kód je pro ESP32-S3 (2 jádra) – v Arduino IDE zvol desku ESP32S3 Dev Module"
#endif
static const BaseType_t CORE_TIMING = 1;   // jen měření
static const BaseType_t CORE_SYSTEM = 0;   // Wi-Fi a vše ostatní

// Arduino IDE: Tools -> Events Run On. Úloha "arduino_events" (události Wi-Fi,
// priorita 19 – vyšší než měření) by na jádře 1 přerušovala měření při každém
// připojení/odpojení Wi-Fi. Musí běžet na jádře 0.
#if defined(ARDUINO_EVENT_RUNNING_CORE) && ARDUINO_EVENT_RUNNING_CORE == 1
#warning "Tools -> Events Run On: nastav Core 0 (události Wi-Fi jinak přerušují měření na jádře 1)"
#define EVENTS_ON_TIMING_CORE 1
#endif
static const UBaseType_t PRIO_TIMING = 10;
static const UBaseType_t PRIO_SYSTEM = 2;
static const UBaseType_t PRIO_NET    = 1;
static const uint32_t TIMING_STACK = 6144;
static const uint32_t SYSTEM_STACK = 8192;

static GateConfig cfg;   // kopie nastavení ze sketche

// UART2: na LilyGO T-SIM7670G-S3 je Serial1 (UART1) vyhrazený pro modem SIM7670G
static R200           reader(Serial2);
static PassageTracker tracker;
static PassageLog     passageLog;
static WifiConn       wifi;
static FlashStore     flash;
static ServerClient   server;
static Lcd2004        lcd;

static uint32_t sessionId = 0;    // náhodné ID relace – mění se při každém startu ESP32
static uint32_t lastRestart = 0;  // kdy byl naposledy spuštěn multi poll
static volatile uint32_t foreignReads = 0; // počet čtení cizích štítků (mimo UNI000–UNI999)
static uint32_t lastFlashFail = 0;
static bool     flashFailed = false;
static uint32_t lastServerFail = 0;   // používá jen síťová úloha
static bool     serverFailed = false;  // používá jen síťová úloha
static TaskHandle_t netTask = nullptr;
static TaskHandle_t timingTaskH = nullptr;
static TaskHandle_t systemTaskH = nullptr;

// příznaky mezi jádry (32bitové / bool – čtení a zápis jsou atomické)
static volatile uint8_t  activeTags = 0;       // štítky právě v poli (zapisuje úloha měření)
static volatile bool     pauseRequest = false; // jádro 0 žádá pozastavení čtení (příkaz dump)
static volatile bool     readerPaused = false; // úloha měření potvrdila pozastavení
static bool     flashWaiting = false;          // čekají průchody na zápis do flash?
static uint32_t flashWaitingSince = 0;         // od kdy (platí jen při flashWaiting)

// ------------------------------------------------------------------ výpisy
// Úloha měření nevypisuje do Serial sama – výpis přes USB může blokovat.
// Zprávu jen vloží do fronty (bez čekání) a vypíše ji systémová úloha.
struct LogMsg { char text[160]; };
static QueueHandle_t logQueue = nullptr;
static volatile uint32_t logDropped = 0;

static void logf(const char *fmt, ...) {
  LogMsg m;
  va_list ap;
  va_start(ap, fmt);
  vsnprintf(m.text, sizeof(m.text), fmt, ap);
  va_end(ap);
  if (!logQueue || xQueueSend(logQueue, &m, 0) != pdTRUE) logDropped++;
}

static void drainLog() {
  LogMsg m;
  while (logQueue && xQueueReceive(logQueue, &m, 0) == pdTRUE) Serial.print(m.text);
}

// Volá knihovna R200 pro každé přečtení štítku – předá ho trackeru.
// Běží v úloze měření (jádro 1).
// Multi poll čte desítky krát za sekundu, vypisuje se jen začátek průchodu.
static void onTag(const R200::Tag &tag) {
  // jen štítky závodníků (UNI000–UNI999); ostatní se zahodí hned tady,
  // takže nezabírají tabulku štítků a neukládají se do flash ani na server
  if (!isRunnerEpc(tag.epc, tag.epcLen)) {
    foreignReads++;
    return;
  }

  PassageTracker::ReadResult r = tracker.onRead(tag);

  if (r == PassageTracker::READ_NEW || r == PassageTracker::READ_REPEAT) {
    char t[16], id[R200::MAX_EPC_LEN + 1];
    formatTimeMs(tag.timestampMs, t, sizeof(t));
    R200::epcToAscii(tag, id, sizeof(id));
    if (r == PassageTracker::READ_NEW) {
      logf("[%s] Štítek v poli: ID=\"%s\"  RSSI=%d dBm\n", t, id, tag.rssi);
    } else {
      logf("[%s] Štítek znovu v poli: ID=\"%s\" – platit bude tento novější průchod\n", t, id);
    }
  } else if (r == PassageTracker::READ_TABLE_FULL) {
    logf("VAROVÁNÍ: tabulka štítků je plná, čtení ztraceno\n");
  }
}

// Volá tracker, když je průchod dokončen – uloží ho do fronty (úloha měření)
static void onPassage(const Passage &src) {
  // časy z místních hodin brány převést na společný čas bran (po synchronizaci)
  Passage p = src;
  if (timeSync.synced()) {
    p.timeMs  = timeSync.toSyncedMs(p.timeMs);
    p.firstMs = timeSync.toSyncedMs(p.firstMs);
    p.lastMs  = timeSync.toSyncedMs(p.lastMs);
    p.syncId  = timeSync.syncId();
  }
  uint32_t seq = passageLog.push(p);

  char id[PASSAGE_EPC_MAX + 1], t[16];
  passageIdText(p, id, sizeof(id));
  formatTimeMs(p.timeMs, t, sizeof(t));
  logf(">>> %s #%lu: ID=\"%s\"  čas=%s  RSSI max=%d dBm  (%u čtení)\n",
       cfg.gateId, (unsigned long)seq, id, t, p.peakRssi, p.readCount);
}

// Zapíše nové průchody z fronty do souboru v interní flash (systémová úloha).
// Záznam se potvrdí (ack) až po úspěšném zápisu. Když zápis selže
// (např. plná flash), záznamy zůstanou ve frontě a zkusí se za FLASH_RETRY_MS.
//
// Zápis do flash na ESP32 na chvíli (až desítky ms při mazání bloku) vypne
// cache a pozastaví OBĚ jádra – tedy i měření. Proto se zápis odkládá, dokud
// je nějaký štítek v poli antény; průchody mezitím čekají v RAM. Nejpozději
// po FLASH_MAX_DEFER_MS se zapíše i tak (souvislý proud závodníků).
static void processFlashQueue() {
  if (flashFailed && millis() - lastFlashFail < FLASH_RETRY_MS) return;
  if (passageLog.pending(PassageLog::FLASH) == 0) {
    flashWaiting = false;
    return;
  }
  if (!flashWaiting) {
    flashWaiting = true;
    flashWaitingSince = millis();
  }

  Passage p;
  char line[200];
  while (passageLog.peek(PassageLog::FLASH, p)) {
    if (activeTags && millis() - flashWaitingSince < FLASH_MAX_DEFER_MS) return;  // někdo je v poli

    bool ok = passageToCsv(p, cfg.gateId, sessionId, line, sizeof(line)) &&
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
  flashWaiting = false;
}

// Odešle čekající průchody na server – až SERVER_BATCH najednou jako JSON
// pole. Běží v síťové úloze (networkTask), ne v loop(). Záznamy se potvrdí (ack) až po odpovědi 200, jinak zůstanou ve
// frontě a zkusí se znovu za SERVER_RETRY_MS. Duplicitní odeslání nevadí,
// server je podle (gate, session, seq) pozná a přeskočí.
static void processServerQueue() {
  if (!server.enabled() || !wifi.connected()) return;
  if (serverFailed && millis() - lastServerFail < SERVER_RETRY_MS) return;
  if (passageLog.pending(PassageLog::SERVER) == 0) return;

  static Passage batch[SERVER_BATCH];
  static char body[SERVER_BATCH * 260 + 4];
  uint8_t count = passageLog.peekBatch(PassageLog::SERVER, batch, SERVER_BATCH);
  if (!count) return;

  // JSON se skládá z kopií záznamů – fronta mezitím není zamčená
  size_t len = 0;
  uint32_t localMs = millis();
  body[len++] = '[';
  for (uint8_t i = 0; i < count; i++) {
    if (i) body[len++] = ',';
    // sent_ms musí být ve stejné časové základně jako časy průchodu
    uint32_t sentMs = batch[i].syncId ? timeSync.toSyncedMs(localMs) : localMs;
    size_t n = passageToJson(batch[i], cfg.gateId, sessionId, sentMs,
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
// čtečky a časové značky čtení se nezpožďují; běží na jádře 0 spolu s Wi-Fi.
// S loop() sdílí jen frontu passageLog (chráněnou zámkem) a objekt wifi
// (jen čtení stavu).
static void networkTask(void *) {
  for (;;) {
    processServerQueue();
    vTaskDelay(pdMS_TO_TICKS(NET_TASK_PERIOD_MS));
  }
}

static void startNetworkTask() {
  if (!server.enabled()) return;
  // jádro 0 (s Wi-Fi), nízká priorita – většinu času čeká na síť nebo spí
  xTaskCreatePinnedToCore(networkTask, "net", NET_TASK_STACK, nullptr, PRIO_NET, &netTask,
                          CORE_SYSTEM);
}

// Čeká zadaný čas a mezitím zpracovává data od čtečky
static void waitAndProcess(uint32_t ms) {
  uint32_t t = millis();
  while (millis() - t < ms) reader.loop();
}

// Zastaví případnou běžící inventuru a spustí novou
static void restartMultiPoll() {
  reader.stopMultiPoll();
  waitAndProcess(50);
  reader.startMultiPoll(MULTI_POLL_COUNT);
  lastRestart = millis();
  logf("Multi poll spuštěn\n");
}

// Nastaví region a vysílací výkon a zpětně je přečte pro kontrolu.
// Volá se, když čtečka nečte (před spuštěním multi pollu).
static void configureReader() {
  reader.setRegion(cfg.region);
  waitAndProcess(100);
  reader.requestRegion();
  waitAndProcess(100);
  Serial.printf("Region: %s", R200::regionName(reader.region()));
  if (reader.region() != cfg.region) {
    Serial.printf("  (CHYBA – požadováno %s, kód chyby 0x%02X)",
                  R200::regionName(cfg.region), reader.lastError());
  }
  Serial.println();

  reader.setPower(cfg.powerCentiDbm);
  waitAndProcess(100);
  reader.requestPower();
  waitAndProcess(100);
  if (reader.powerCentiDbm() < 0) {
    Serial.print("Výkon: neznámý");
  } else {
    Serial.printf("Výkon: %.2f dBm", reader.powerCentiDbm() / 100.0);
  }
  if (reader.powerCentiDbm() != cfg.powerCentiDbm) {
    Serial.printf("  (CHYBA – požadováno %.2f dBm, kód chyby 0x%02X)",
                  cfg.powerCentiDbm / 100.0, reader.lastError());
  }
  Serial.println();
}

// Jednoduché příkazy ze sériové linky (Serial Monitor, konec řádku "Newline"):
//   info  – stav brány, synchronizace, flash a odesílání
//   sync  – (podřízená brána) znovu synchronizovat čas
//   dump  – vypíše všechny uložené průchody (CSV)
//   clear – smaže všechny uložené průchody
static void processSerialCommands() {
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
      Serial.printf("Brána %s: platí %s průchod, ochranné okno %lu s, v poli %u, čeká na okno %u\n",
                    cfg.gateId,
                    tracker.mode() == PassageTracker::KEEP_LAST ? "nejnovější" : "nejstarší",
                    (unsigned long)(tracker.windowMs() / 1000), tracker.activeCount(),
                    tracker.heldCount());
      timeSync.printStatus(Serial);
      if (lcd.ready()) Serial.printf("LCD: adresa 0x%02X\n", lcd.address());
      else Serial.println("LCD: nepřipojen");
      Serial.printf("Flash: %s  %u B, obsazeno %u / %u B, průchodů v této relaci %lu\n",
                    PASSAGES_FILE, (unsigned)flash.fileSize(), (unsigned)flash.usedBytes(),
                    (unsigned)flash.totalBytes(), (unsigned long)passageLog.total());
      Serial.printf("Ignorovaná čtení cizích štítků (mimo %s000–%s999): %lu\n",
                    RUNNER_ID_PREFIX, RUNNER_ID_PREFIX, (unsigned long)foreignReads);
      Serial.printf("Server: čeká na odeslání %lu, ztraceno přetečením fronty %lu\n",
                    (unsigned long)passageLog.pending(PassageLog::SERVER),
                    (unsigned long)passageLog.dropped(PassageLog::SERVER));
      // úlohy: jádro a kolik bajtů zásobníku nebylo nikdy použito
      // (když se blíží nule, zvětšit příslušný *_STACK)
      Serial.printf("Úlohy: měření jádro %d (volný zásobník %u B), systém jádro %d (%u B)",
                    (int)CORE_TIMING, (unsigned)uxTaskGetStackHighWaterMark(timingTaskH),
                    (int)CORE_SYSTEM, (unsigned)uxTaskGetStackHighWaterMark(systemTaskH));
      if (netTask) {
        Serial.printf(", síť jádro %d (%u B)", (int)CORE_SYSTEM,
                      (unsigned)uxTaskGetStackHighWaterMark(netTask));
      }
      Serial.printf("\nZtracené výpisy (plná fronta): %lu\n", (unsigned long)logDropped);
    } else if (strcmp(cmd, "sync") == 0) {
      if (cfg.syncRole == TimeSync::SLAVE) timeSync.start();
      else Serial.println("Sync: příkaz \"sync\" je jen pro podřízenou bránu");
    } else if (strcmp(cmd, "dump") == 0) {
      // výpis velkého souboru trvá a čtení flash pozastavuje i jádro měření –
      // úlohu měření požádáme o pozastavení čtení a počkáme na potvrzení
      pauseRequest = true;
      for (int i = 0; i < 100 && !readerPaused; i++) vTaskDelay(pdMS_TO_TICKS(10));
      drainLog();
      Serial.printf("----- začátek %s -----\n", PASSAGES_FILE);
      flash.dump(Serial);
      Serial.println("----- konec -----");
      pauseRequest = false;
    } else if (strcmp(cmd, "clear") == 0) {
      Serial.println(flash.clear() ? "Flash: průchody smazány" : "Flash: mazání selhalo");
    } else {
      Serial.printf("Neznámý příkaz \"%s\" (info / sync / dump / clear)\n", cmd);
    }
  }
}

// ------------------------------------------------------------------ LCD 20x4
//
//   FINISH #128  WS P1      brána, počet průjezdů, W = Wi-Fi, S = čas
//   >UNI004 00:12:34.56     synchronizován, P = čipů právě v poli
//    UNI017 00:12:31.02     tři poslední průjezdy, nejnovější nahoře
//    UNI002 00:12:20.77     (čas = čas průjezdu podle hodin brány)
//
// Běží v systémové úloze (jádro 0) – I2C přenos řádku trvá ~11 ms.
static const uint32_t LCD_HEADER_MS = 500;   // jak často obnovit hlavičku
static Passage  lcdLast[3];                  // poslední průjezdy, [0] = nejnovější
static uint8_t  lcdCount = 0;
static uint32_t lcdHeaderAt = 0;

static void lcdTime(uint32_t ms, char *out, size_t len) {
  snprintf(out, len, "%02lu:%02lu:%02lu.%02lu",
           (unsigned long)(ms / 3600000UL % 100), (unsigned long)(ms / 60000UL % 60),
           (unsigned long)(ms / 1000UL % 60), (unsigned long)(ms % 1000 / 10));
}

static void updateDisplay() {
  if (!lcd.ready()) return;

  // nové průjezdy z fronty (displej má ve frontě vlastního "čtenáře")
  Passage batch[4];
  bool changed = false;
  uint8_t n;
  while ((n = passageLog.peekBatch(PassageLog::SCREEN, batch, 4)) > 0) {
    for (uint8_t i = 0; i < n; i++) {
      memmove(&lcdLast[1], &lcdLast[0], sizeof(Passage) * 2);
      lcdLast[0] = batch[i];
      if (lcdCount < 3) lcdCount++;
    }
    passageLog.ack(PassageLog::SCREEN, batch[n - 1].seq);
    changed = true;
  }

  uint32_t now = millis();
  if (now - lcdHeaderAt >= LCD_HEADER_MS) {
    lcdHeaderAt = now;
    char h[40];
    snprintf(h, sizeof(h), "%-6.6s #%-4lu %c%c P%u", cfg.gateId,
             (unsigned long)passageLog.total(), wifi.connected() ? 'W' : '-',
             timeSync.synced() ? 'S' : '-', (unsigned)activeTags);
    lcd.printLine(0, h);
  }

  if (!changed) return;
  for (uint8_t i = 0; i < 3; i++) {
    char line[48], t[16], id[PASSAGE_EPC_MAX + 1];
    if (i < lcdCount) {
      passageIdText(lcdLast[i], id, sizeof(id));
      lcdTime(lcdLast[i].timeMs, t, sizeof(t));
      snprintf(line, sizeof(line), "%c%-6.6s %s", i == 0 ? '>' : ' ', id, t);
    } else {
      line[0] = 0;
    }
    lcd.printLine(1 + i, line);
  }
}

// ------------------------------------------------------------------ úlohy

// Úloha MĚŘENÍ (jádro 1, vysoká priorita): jen čtečka a tracker.
// Každou 1 ms (tik FreeRTOS) vybere data z UARTu – časová značka čtení tak
// vznikne nejpozději ~1 ms po příjmu rámce, bez ohledu na Wi-Fi a ostatní.
static void timingTask(void *) {
  for (;;) {
    reader.loop();                       // UART -> parser -> onTag -> tracker
    uint32_t now = millis();

    if (pauseRequest != readerPaused) {  // požadavek ze systémové úlohy (dump)
      if (pauseRequest) {
        reader.stopMultiPoll();
        readerPaused = true;
      } else {
        restartMultiPoll();
        readerPaused = false;
      }
    }

    // multi poll po MULTI_POLL_COUNT inventurách sám skončí – když čtečka
    // delší dobu nic nepošle, spustíme ji znovu
    if (!readerPaused && now - reader.lastFrameMillis() > READER_IDLE_MS &&
        now - lastRestart > READER_IDLE_MS) {
      restartMultiPoll();
    }

    tracker.update(now);
    activeTags = tracker.activeCount();
    vTaskDelay(1);
  }
}

// SYSTÉMOVÁ úloha (jádro 0): Wi-Fi, synchronizace času, flash, příkazy, výpisy.
static void systemTask(void *) {
  for (;;) {
    wifi.loop();
    timeSync.loop();
    processFlashQueue();   // odesílání na server běží v networkTask()
    processSerialCommands();
    updateDisplay();
    drainLog();
    vTaskDelay(pdMS_TO_TICKS(5));
  }
}

void gateSetup(const GateConfig &config) {
  cfg = config;

  Serial.begin(115200);
  delay(1000);
  Serial.printf("Časomíra – brána %s (R200 + LilyGO T-SIM7670G-S3)\n", cfg.gateId);
  logQueue = xQueueCreate(32, sizeof(LogMsg));

  sessionId = esp_random();
  Serial.printf("Brána: %s  relace: %08lX\n", cfg.gateId, (unsigned long)sessionId);
  Serial.printf("Platí %s průchod, ochranné okno %lu s\n",
                cfg.mode == PassageTracker::KEEP_LAST ? "NEJNOVĚJŠÍ" : "NEJSTARŠÍ",
                (unsigned long)(cfg.windowMs / 1000));
  tracker.configure(cfg.mode, cfg.tagLostMs, cfg.windowMs);

  flash.begin(PASSAGES_FILE, PASSAGE_CSV_HEADER);

  if (cfg.lcdEnabled) {
    if (lcd.begin(cfg.lcdSda, cfg.lcdScl, cfg.lcdAddress)) {
      Serial.printf("LCD: nalezen na adrese 0x%02X (SDA IO%d, SCL IO%d)\n",
                    lcd.address(), cfg.lcdSda, cfg.lcdScl);
      char l[24];
      snprintf(l, sizeof(l), "Casomira  %s", cfg.gateId);
      lcd.printLine(0, l);
      lcd.printLine(2, "Startuji...");
    } else {
      Serial.printf("LCD: nenalezen (SDA IO%d, SCL IO%d) – zkontroluj zapojení a napájení\n",
                    cfg.lcdSda, cfg.lcdScl);
    }
  }
  wifi.begin(cfg.wifiSsid, cfg.wifiPassword, cfg.hostname);  // připojuje se na pozadí
  timeSync.begin(cfg.syncRole, sessionId);         // ESP-NOW potřebuje spuštěné Wi-Fi
  server.begin(cfg.serverUrl, cfg.serverApiKey);
  Serial.printf("Server: %s\n", server.enabled() ? cfg.serverUrl : "vypnuto (SERVER_URL v secrets.h)");

  reader.begin(cfg.baud, cfg.rxPin, cfg.txPin);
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

  if (lcd.ready()) {
    lcd.printLine(2, "Cekam na prujezd...");
    lcd.printLine(3, "");
  }

  // od teď běží vše v úlohách: měření na jádře 1, ostatní na jádře 0
  xTaskCreatePinnedToCore(timingTask, "timing", TIMING_STACK, nullptr, PRIO_TIMING,
                          &timingTaskH, CORE_TIMING);
  xTaskCreatePinnedToCore(systemTask, "system", SYSTEM_STACK, nullptr, PRIO_SYSTEM,
                          &systemTaskH, CORE_SYSTEM);
  startNetworkTask();
  Serial.printf("Úlohy: měření na jádře %d (priorita %u), Wi-Fi/flash/server na jádře %d\n",
                (int)CORE_TIMING, (unsigned)PRIO_TIMING, (int)CORE_SYSTEM);
#ifdef EVENTS_ON_TIMING_CORE
  Serial.println("VAROVÁNÍ: události Wi-Fi běží na jádře 1 s vyšší prioritou než měření – "
                 "v Arduino IDE nastav Tools -> Events Run On -> Core 0");
#endif
}

void gateLoop() {
  // Vše běží ve vlastních úlohách (timingTask, systemTask, networkTask).
  // loop() (úloha Arduina na jádře 1, priorita 1) jen spí – úlohu měření
  // s vyšší prioritou nijak neomezuje.
  vTaskDelay(pdMS_TO_TICKS(1000));
}
