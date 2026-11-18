// Časomíra – CÍLOVÁ brána
// UHF RFID čtečka R200 + ESP32-S3 (funguje i na ESP32-C3)
//
// Platí NEJSTARŠÍ průchod: uloží se první proběhnutí cílem. Další průchody
// stejného čipu během ochranného okna se ignorují (závodník postává za
// cílem u antény) – každé čtení okno prodlouží. Průchod se uloží hned.
//
// Synchronizace času: PODŘÍZENÁ brána. Po zapnutí se jednou synchronizuje
// se startovní bránou přes ESP-NOW (startovní brána musí být zapnutá
// a v dosahu). Po synchronizaci bránu nerestartuj. Znovu: příkaz "sync".
//
// Zapojení ESP32-S3:  R200 TX -> GPIO18 (RX ESP32)
//                     R200 RX <- GPIO17 (TX ESP32)
//                     GND společná
//   (ESP32-C3: GPIO20 / GPIO21. Na S3 GPIO19/20 NEPOUŽÍVAT – jsou to linky USB.)
//
// Na ESP32-S3 běží měření samostatně na jádře 1, Wi-Fi, flash a server
// na jádře 0 (viz GateApp.cpp).
//
// Arduino IDE: Tools -> Board -> ESP32S3 Dev Module (nebo tvoje deska)
//              Tools -> USB CDC On Boot -> Enabled
//              Tools -> Partition Scheme -> s datovým oddílem (např. "Default 4MB with spiffs")
//              Sketchbook location = složka repozitáře (kvůli knihovně libraries/Casomira)

#include <Casomira.h>
#include "secrets.h"   // vytvoř podle secrets.example.h

#ifndef SERVER_URL       // secrets.h bez serveru -> odesílání vypnuto
#define SERVER_URL     ""
#endif
#ifndef SERVER_API_KEY
#define SERVER_API_KEY ""
#endif

void setup() {
  GateConfig cfg;                              // výchozí hodnoty viz GateApp.h

  cfg.gateId   = "FINISH";
  cfg.hostname = "casomira-cil";
  cfg.mode     = PassageTracker::KEEP_FIRST;   // platí nejstarší průchod
  cfg.windowMs = 30000;                        // 30 s po posledním čtení se čip ignoruje
  cfg.tagLostMs = 1000;                        // průchod skončil po 1 s bez čtení
  cfg.syncRole = TimeSync::SLAVE;              // po zapnutí se synchronizuje se startem

  cfg.wifiSsid     = WIFI_SSID;
  cfg.wifiPassword = WIFI_PASSWORD;
  cfg.serverUrl    = SERVER_URL;
  cfg.serverApiKey = SERVER_API_KEY;

#if CONFIG_IDF_TARGET_ESP32S3
  cfg.rxPin = 18;                              // R200 TX -> GPIO18
  cfg.txPin = 17;                              // R200 RX <- GPIO17
#else
  cfg.rxPin = 20;                              // ESP32-C3
  cfg.txPin = 21;
#endif
  cfg.powerCentiDbm = 2600;                    // 26 dBm

  gateSetup(cfg);
}

void loop() {
  gateLoop();
}
