// Časomíra – STARTOVNÍ brána
// UHF RFID čtečka R200 + ESP32-S3 (funguje i na ESP32-C3)
//
// Platí NEJNOVĚJŠÍ průchod: když závodník projde startem víckrát během
// ochranného okna (např. se před startem vrátí), uloží se jen poslední
// průchod. Průchod se uloží a odešle až po uplynutí okna bez dalšího čtení.
//
// Synchronizace času: HLAVNÍ brána. Její hodiny jsou referenční, cílová
// brána se s nimi po zapnutí jednou synchronizuje přes ESP-NOW.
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

  cfg.gateId   = "START";
  cfg.hostname = "casomira-start";
  cfg.mode     = PassageTracker::KEEP_LAST;    // platí nejnovější průchod
  cfg.windowMs = 10000;                        // průchody bližší než 10 s se sloučí
  cfg.tagLostMs = 1000;                        // průchod skončil po 1 s bez čtení
  cfg.syncRole = TimeSync::MASTER;             // čas startu je referenční pro obě brány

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
