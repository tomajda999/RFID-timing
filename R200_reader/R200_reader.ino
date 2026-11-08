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
#include "secrets.h"   // WIFI_SSID, WIFI_PASSWORD – vytvoř podle secrets.example.h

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

R200           reader(Serial1);
PassageTracker tracker(TAG_LOST_MS, LOCKOUT_MS);
PassageLog     passageLog;
WifiConn       wifi;

uint32_t sessionId = 0;    // náhodné ID relace – mění se při každém startu ESP32
uint32_t lastRestart = 0;  // kdy byl naposledy spuštěn multi poll

// Volá knihovna R200 pro každé přečtení štítku – předá ho trackeru.
// Multi poll čte desítky krát za sekundu, vypisuje se jen začátek průchodu.
void onTag(const R200::Tag &tag) {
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

// Zpracuje frontu pro SD kartu.
// ZATÍM jen vypisuje CSV řádek – sem později přijde zápis do souboru:
//   File f = SD.open("/passages.csv", FILE_APPEND);
//   ok = f && f.println(line); f.close();
void processSdQueue() {
  Passage p;
  char line[200];
  while (passageLog.peek(PassageLog::SD_CARD, p)) {
    if (passageToCsv(p, GATE_ID, sessionId, line, sizeof(line))) {
      Serial.printf("  SD  <- %s\n", line);
    }
    bool ok = true;  // výsledek zápisu na SD
    if (!ok) break;  // nepovedlo se – zkusí se znovu v dalším průchodu loop()
    passageLog.ack(PassageLog::SD_CARD, p.seq);
  }
}

// Zpracuje frontu pro webový server.
// ZATÍM jen vypisuje JSON – sem později přijde HTTP POST (HTTPClient),
// ok = odpověď serveru 200/201. Při výpadku Wi-Fi záznamy počkají ve frontě.
void processServerQueue() {
  if (!wifi.connected()) return;  // bez Wi-Fi nic neodesílat, záznamy čekají

  Passage p;
  char json[256];
  if (passageLog.peek(PassageLog::SERVER, p)) {  // max. 1 záznam na průchod loop()
    if (passageToJson(p, GATE_ID, sessionId, json, sizeof(json))) {
      Serial.printf("  WEB <- %s\n", json);
    }
    bool ok = true;  // výsledek odeslání na server
    if (ok) passageLog.ack(PassageLog::SERVER, p.seq);
  }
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

void setup() {
  Serial.begin(115200);
  delay(1000);
  Serial.println("R200 + ESP32-C3 (multi poll)");

  sessionId = esp_random();
  Serial.printf("Brána: %s  relace: %08lX\n", GATE_ID, (unsigned long)sessionId);
  Serial.printf("CSV: %s\n", PASSAGE_CSV_HEADER);

  wifi.begin(WIFI_SSID, WIFI_PASSWORD, HOSTNAME);  // připojuje se na pozadí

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
  processSdQueue();
  processServerQueue();
}
