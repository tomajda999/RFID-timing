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

  // --- čtečka R200 (výchozí piny podle čipu)
#if CONFIG_IDF_TARGET_ESP32S3
  int8_t   rxPin = 18;                    // R200 TX -> RX ESP32 (GPIO18)
  int8_t   txPin = 17;                    // R200 RX <- TX ESP32 (GPIO17)
#else
  int8_t   rxPin = 20;                    // ESP32-C3: R200 TX -> GPIO20
  int8_t   txPin = 21;                    //           R200 RX <- GPIO21
#endif
  uint32_t baud  = 115200;
  uint8_t  region = R200::REGION_EUROPE;  // EU pásmo 865–868 MHz
  uint16_t powerCentiDbm = 2600;          // vysílací výkon (2600 = 26 dBm)
};

void gateSetup(const GateConfig &config);
void gateLoop();
