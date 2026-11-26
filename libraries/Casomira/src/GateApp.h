#pragma once

#include <Arduino.h>
#include "R200.h"
#include "PassageTracker.h"
#include "TimeSync.h"

// Společný program brány časomíry (start i cíl). Sketch brana_start /
// brana_cil jen vyplní GateConfig a zavolá gateSetup() a gateLoop().
//
// Co brána dělá:
//   čtečka R200 (multi poll) -> filtr UNI000–UNI999 -> PassageTracker
//   (průchody, ochrana proti duplicitám) -> fronta -> flash (CSV)
//                                                  -> server (síťová úloha)
struct GateConfig {
  // --- brána
  const char *gateId   = "FINISH";        // "START" / "FINISH" – posílá se na server
  const char *hostname = "casomira";      // jméno ESP32 v síti
  PassageTracker::Mode mode = PassageTracker::KEEP_FIRST;
  uint32_t tagLostMs = 1000;              // průchod skončil po této době bez čtení
  uint32_t windowMs  = 30000;             // ochranné okno proti duplicitám

  // --- synchronizace času přes ESP-NOW (viz TimeSync.h)
  TimeSync::Role syncRole = TimeSync::OFF; // MASTER = referenční čas, SLAVE = přizpůsobí se

  // --- síť (secrets.h)
  const char *wifiSsid     = "";
  const char *wifiPassword = "";
  const char *serverUrl    = "";          // prázdné = neodesílat
  const char *serverApiKey = "";

  // --- čtečka R200 (LilyGO T-SIM7670G-S3, UART2 – UART1 patří modemu)
  int8_t   rxPin = 41;                    // R200 TX -> GPIO41 (RX ESP32)
  int8_t   txPin = 42;                    // R200 RX <- GPIO42 (TX ESP32)
  uint32_t baud  = 115200;
  uint8_t  region = R200::REGION_EUROPE;  // EU pásmo 865–868 MHz
  uint16_t powerCentiDbm = 2600;          // vysílací výkon (2600 = 26 dBm)

  // --- LCD 20x4 s I2C převodníkem PCF8574 (LilyGO: I2C na IO2 / IO1)
  bool     lcdEnabled = true;
  int8_t   lcdSda     = 2;                // SDA -> IO2
  int8_t   lcdScl     = 1;                // SCL -> IO1
  uint8_t  lcdAddress = 0;                // 0 = najít automaticky (obvykle 0x27 nebo 0x3F)
};

void gateSetup(const GateConfig &config);
void gateLoop();
