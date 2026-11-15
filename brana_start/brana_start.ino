// Časomíra – STARTOVNÍ brána
// UHF RFID čtečka R200 + ESP32-C3
//
// Platí NEJNOVĚJŠÍ průchod: když závodník projde startem víckrát během
// ochranného okna (např. se před startem vrátí), uloží se jen poslední
// průchod. Průchod se uloží a odešle až po uplynutí okna bez dalšího čtení.
//
// Synchronizace času: HLAVNÍ brána. Její hodiny jsou referenční, cílová
// brána se s nimi po zapnutí jednou synchronizuje přes ESP-NOW.
//
// Zapojení:  R200 TX -> GPIO20 (RX ESP32)
//            R200 RX <- GPIO21 (TX ESP32)
//            GND společná
//
// Arduino IDE: Tools -> USB CDC On Boot -> Enabled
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

  cfg.rxPin = 20;
  cfg.txPin = 21;
  cfg.powerCentiDbm = 2600;                    // 26 dBm

  gateSetup(cfg);
}

void loop() {
  gateLoop();
}
