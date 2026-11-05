// Kontinuální čtení jednoho UHF štítku čtečkou R200 na ESP32-C3
// pomocí opakované inventury (multi poll, příkaz 0x27)
//
// Zapojení:  R200 TX -> GPIO20 (RX ESP32)
//            R200 RX <- GPIO21 (TX ESP32)
//            GND společná
//
// Arduino IDE: Tools -> USB CDC On Boot -> Enabled
// (GPIO20/21 jsou na C3 výchozí piny UART0, Serial proto musí jít přes USB)

#include "R200.h"

#define R200_RX_PIN   20
#define R200_TX_PIN   21
#define R200_BAUD     115200

const uint8_t  READER_REGION     = R200::REGION_EUROPE;  // EU pásmo 865–868 MHz
const uint16_t READER_POWER_CDBM = 2600;   // vysílací výkon v setinách dBm (2600 = 26 dBm)

const uint16_t MULTI_POLL_COUNT  = 65535;  // počet inventur v jednom běhu (max)
const uint32_t READER_IDLE_MS    = 2000;   // čtečka tak dlouho mlčí -> spustit multi poll znovu
const uint32_t TAG_LOST_MS       = 1000;   // po jaké době bez čtení je štítek "pryč"
const uint32_t REPORT_INTERVAL_MS = 1000;  // jak často vypsat souhrn čtení

R200 reader(Serial1);

char     lastEpc[2 * R200::MAX_EPC_LEN + 1] = "";
char     lastAscii[R200::MAX_EPC_LEN + 1] = "";  // EPC jako ASCII text
uint32_t firstSeen = 0;    // časová značka prvního čtení štítku
uint32_t lastSeen = 0;     // časová značka posledního čtení štítku
int8_t   peakRssi = 0;     // nejsilnější RSSI během průchodu (dBm, blíž nule = silnější)
uint32_t peakTime = 0;     // časová značka čtení s nejsilnějším RSSI
int8_t   lastRssi = 0;
uint32_t readCount = 0;    // počet čtení od posledního souhrnu
uint32_t lastReport = 0;
uint32_t lastRestart = 0;  // kdy byl naposledy spuštěn multi poll

// Převede ms od startu ESP32 na text "hh:mm:ss.mmm"
void formatTime(uint32_t ms, char *out, size_t outLen) {
  snprintf(out, outLen, "%02lu:%02lu:%02lu.%03lu",
           (unsigned long)(ms / 3600000UL),
           (unsigned long)(ms / 60000UL % 60),
           (unsigned long)(ms / 1000UL % 60),
           (unsigned long)(ms % 1000));
}

// Volá knihovna pro každé přečtení štítku. Multi poll čte desítky krát
// za sekundu, proto se nevypisuje každé čtení, jen nový štítek a souhrn.
void onTag(const R200::Tag &tag) {
  char epc[sizeof(lastEpc)];
  R200::epcToString(tag, epc, sizeof(epc));

  if (strcmp(epc, lastEpc) != 0) {
    char t[16];
    formatTime(tag.timestampMs, t, sizeof(t));
    R200::epcToAscii(tag, lastAscii, sizeof(lastAscii));
    Serial.printf("[%s] Nový štítek: ID=\"%s\"  RSSI=%d dBm\n", t, lastAscii, tag.rssi);
    strcpy(lastEpc, epc);
    firstSeen = tag.timestampMs;
    peakRssi = tag.rssi;
    peakTime = tag.timestampMs;
    readCount = 0;
  }

  // nejsilnější čtení = okamžik, kdy byl štítek nejblíž anténě;
  // při shodě RSSI zůstává první čtení s touto hodnotou
  if (tag.rssi > peakRssi) {
    peakRssi = tag.rssi;
    peakTime = tag.timestampMs;
  }
  lastRssi = tag.rssi;
  lastSeen = tag.timestampMs;
  readCount++;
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

  reader.begin(R200_BAUD, R200_RX_PIN, R200_TX_PIN);
  reader.onTag(onTag);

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

  if (lastEpc[0] && millis() - lastReport >= REPORT_INTERVAL_MS) {
    lastReport = millis();
    if (readCount) {
      char t[16];
      formatTime(lastSeen, t, sizeof(t));
      Serial.printf("[%s]   ID=\"%s\"  %lu čtení/s  RSSI=%d dBm  (max %d dBm)\n",
                    t, lastAscii, (unsigned long)readCount, lastRssi, peakRssi);
      readCount = 0;
    }
  }

  if (lastEpc[0] && millis() - lastSeen > TAG_LOST_MS) {
    char t1[16], t2[16], tp[16];
    formatTime(firstSeen, t1, sizeof(t1));
    formatTime(lastSeen, t2, sizeof(t2));
    formatTime(peakTime, tp, sizeof(tp));
    Serial.printf("Štítek \"%s\" odešel z dosahu (první čtení %s, poslední %s)\n",
                  lastAscii, t1, t2);
    Serial.printf(">>> PRŮCHOD: ID=\"%s\"  čas=%s  RSSI max=%d dBm\n",
                  lastAscii, tp, peakRssi);
    lastEpc[0] = '\0';
    lastAscii[0] = '\0';
  }
}
