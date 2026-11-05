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

const uint16_t MULTI_POLL_COUNT  = 65535;  // počet inventur v jednom běhu (max)
const uint32_t READER_IDLE_MS    = 2000;   // čtečka tak dlouho mlčí -> spustit multi poll znovu
const uint32_t TAG_LOST_MS       = 1000;   // po jaké době bez čtení je štítek "pryč"
const uint32_t REPORT_INTERVAL_MS = 1000;  // jak často vypsat souhrn čtení

R200 reader(Serial1);

char     lastEpc[2 * R200::MAX_EPC_LEN + 1] = "";
char     lastAscii[R200::MAX_EPC_LEN + 1] = "";  // EPC jako ASCII text
uint32_t lastSeen = 0;
int8_t   lastRssi = 0;
uint32_t readCount = 0;    // počet čtení od posledního souhrnu
uint32_t lastReport = 0;
uint32_t lastRestart = 0;  // kdy byl naposledy spuštěn multi poll

// Volá knihovna pro každé přečtení štítku. Multi poll čte desítky krát
// za sekundu, proto se nevypisuje každé čtení, jen nový štítek a souhrn.
void onTag(const R200::Tag &tag) {
  char epc[sizeof(lastEpc)];
  R200::epcToString(tag, epc, sizeof(epc));

  if (strcmp(epc, lastEpc) != 0) {
    R200::epcToAscii(tag, lastAscii, sizeof(lastAscii));
    Serial.printf("Nový štítek: ID=\"%s\"  EPC=%s  PC=0x%04X  RSSI=%d dBm\n",
                  lastAscii, epc, tag.pc, tag.rssi);
    strcpy(lastEpc, epc);
    readCount = 0;
  }
  lastRssi = tag.rssi;
  lastSeen = millis();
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
      Serial.printf("  ID=\"%s\"  EPC=%s  %lu čtení/s  RSSI=%d dBm\n",
                    lastAscii, lastEpc, (unsigned long)readCount, lastRssi);
      readCount = 0;
    }
  }

  if (lastEpc[0] && millis() - lastSeen > TAG_LOST_MS) {
    Serial.printf("Štítek \"%s\" (%s) odešel z dosahu\n", lastAscii, lastEpc);
    lastEpc[0] = '\0';
    lastAscii[0] = '\0';
  }
}
