// Časomíra – STARTOVNÍ brána
// UHF RFID čtečka R200 + LilyGO T-SIM7670G-S3 (ESP32-S3)
//
// Platí NEJNOVĚJŠÍ průchod: když závodník projde startem víckrát během
// ochranného okna (např. se před startem vrátí), uloží se jen poslední
// průchod. Průchod se uloží a odešle až po uplynutí okna bez dalšího čtení.
//
// Synchronizace času: HLAVNÍ brána. Její hodiny jsou referenční, cílová
// brána se s nimi po zapnutí jednou synchronizuje přes ESP-NOW.
//
// Zapojení (LilyGO T-SIM7670G-S3, konektor s piny IO41 / IO42):
//   R200 TX  ->  IO41  (RX ESP32, UART2)
//   R200 RX  <-  IO42  (TX ESP32, UART2)
//   R200 GND  -  GND
//   R200 VCC  -  samostatný zdroj (viz README), ne pin 3V3 desky
//
// LCD 20x4 s I2C převodníkem (PCF8574), volitelný – bez něj brána funguje:
//   LCD SDA  -  IO2,  LCD SCL  -  IO1,  LCD GND  -  GND,  LCD VCC  -  5 V
//   (převodník má pull-up odpory na 5 V – mezi LCD a desku dej převodník
//    úrovní I2C 5 V <-> 3,3 V, viz README)
// Nepoužívat: IO9/10/11/17/18/3 (modem SIM7670G), IO4/5 (baterie, solár),
// IO12 (LED), IO13/14/21/47 (microSD), IO35/36/37 (PSRAM), IO19/20 (USB),
// IO0/3/45/46 (start čipu). Volné jsou ještě IO1/2/6/7/8/15/16/38/39/40/48.
//
// Měření běží samostatně na jádře 1, Wi-Fi, flash a server na jádře 0
// (viz GateApp.cpp).
//
// Arduino IDE (nastavení podle LilyGO pro T-SIM7670G-ESP32S3, H707):
//              Tools -> Board -> ESP32S3 Dev Module
//              Tools -> USB CDC On Boot -> Enabled
//              Tools -> Flash Size -> 16MB (128Mb)
//              Tools -> Partition Scheme -> 16M Flash (3MB APP/9.9MB FATFS)
//              Tools -> PSRAM -> OPI PSRAM
//              Tools -> Events Run On -> Core 0   (události Wi-Fi mimo jádro měření)
//              Tools -> Arduino Runs On -> Core 1 (výchozí, může zůstat)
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

  cfg.rxPin = 41;                              // R200 TX -> IO41
  cfg.txPin = 42;                              // R200 RX <- IO42

  cfg.lcdEnabled = true;                       // LCD 20x4 přes I2C
  cfg.lcdSda = 2;                              // SDA -> IO2
  cfg.lcdScl = 1;                              // SCL -> IO1
  cfg.lcdAddress = 0;                          // 0 = najít sám (0x27 / 0x3F)
  cfg.powerCentiDbm = 2600;                    // 26 dBm

  gateSetup(cfg);
}

void loop() {
  gateLoop();
}
