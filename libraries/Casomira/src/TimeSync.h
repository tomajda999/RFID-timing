#pragma once

#include <Arduino.h>

struct SyncMsg;  // zpráva ESP-NOW, definovaná v TimeSync.cpp

// Jednorázová synchronizace času mezi branami přes ESP-NOW.
//
// Hlavní brána (MASTER, výchozí START) má referenční čas = svůj millis().
// Podřízená brána (SLAVE, výchozí FINISH) si po startu změří, o kolik se
// její hodiny liší, a od té doby přepočítává své časy na čas hlavní brány.
// Časy průchodů z obou bran jsou pak ve stejné časové základně a čas
// závodníka = cíl − start přímo z hodin bran (nezávisle na Wi-Fi a serveru).
//
// Měření (stejný princip jako NTP), opakuje se SAMPLES_WANTED×:
//
//   SLAVE  t1 ──── dotaz ────> t2  MASTER
//          t4 <─── odpověď ─── t3
//
//   posun  = ((t2 − t1) + (t3 − t4)) / 2      čas_master = čas_slave + posun
//   odezva = (t4 − t1) − (t3 − t2)            doba letu tam a zpět
//
// Použije se vzorek s nejkratší odezvou – u něj je zpoždění v obou směrech
// nejpodobnější a výsledek nejpřesnější (typicky lépe než 1 ms).
//
// Synchronizace proběhne JEDNOU po zapnutí podřízené brány (opakovat jde
// příkazem "sync"). Po ní se brány už nesmí restartovat – po restartu se
// hodiny ESP32 nulují. Krystal ESP32 se může odchylovat až o desítky ppm,
// za 2 hodiny tedy hodiny bran mohou rozejít o desítky ms.
//
// Rádio: ESP-NOW vysílá na kanálu Wi-Fi. Brány musí být na stejném kanálu:
// buď obě připojené ke stejné Wi-Fi síti, nebo obě bez Wi-Fi (WIFI_SSID ""),
// pak používají kanál ESPNOW_CHANNEL.
class TimeSync {
public:
  enum Role : uint8_t { OFF, MASTER, SLAVE };

  static const uint8_t  ESPNOW_CHANNEL  = 1;    // kanál, když brána nemá Wi-Fi
  static const uint8_t  SAMPLES_WANTED  = 30;   // počet měření
  static const uint8_t  SAMPLES_MIN     = 5;    // minimum pro platný výsledek
  static const uint32_t REQUEST_MS      = 50;   // interval dotazů
  static const uint32_t COLLECT_MAX_MS  = 5000; // max. délka měření od první odpovědi

  // sessionId – náhodné ID relace brány; u MASTER se stane ID synchronizace
  bool begin(Role role, uint32_t sessionId);

  // Volat v každém průchodu loop(): MASTER odpovídá na dotazy,
  // SLAVE posílá dotazy a vyhodnocuje měření.
  void loop();

  // SLAVE: spustit synchronizaci (znovu)
  void start();

  Role     role() const { return _role; }
  bool     synced() const { return _synced; }
  uint32_t syncId() const { return _synced ? _syncId : 0; }  // 0 = bez synchronizace
  int64_t  offsetUs() const { return _offsetUs; }
  uint32_t rttUs() const { return _bestRttUs; }

  // Převede místní čas (millis()) na společný čas bran
  uint32_t toSyncedMs(uint32_t localMs) const;

  void printStatus(Print &out) const;

private:
  void sendRequest();
  void handleRequest(const SyncMsg &m, int64_t rxUs);
  void handleResponse(const SyncMsg &m, int64_t rxUs);
  void finish();
  void nextChannel();

  Role     _role = OFF;
  uint32_t _sessionId = 0;

  // výsledek
  // _synced, _syncId a _offsetMs čte i síťová úloha – 32bitové hodnoty se
  // na ESP32 zapisují/čtou najednou (atomicky), proto volatile stačí
  volatile bool     _synced = false;
  volatile uint32_t _syncId = 0;
  volatile int32_t  _offsetMs = 0;   // posun zaokrouhlený na ms (pro převod časů)
  int64_t  _offsetUs = 0;            // přesný posun (pro výpis)
  uint32_t _bestRttUs = 0;

  // SLAVE – průběh měření
  bool     _running = false;
  uint16_t _seq = 0;
  int64_t  _t1[16] = {};        // čas odeslání dotazu podle seq % 16
  uint8_t  _samples = 0;
  uint32_t _firstReplyMs = 0;
  uint32_t _lastRequestMs = 0;
  uint32_t _lastStatusMs = 0;
  uint16_t _requestsOnChannel = 0;
  uint32_t _masterId = 0;       // ID hlavní brány z první odpovědi
  bool     _conflict = false;   // odpověděly dvě různé hlavní brány
};

extern TimeSync timeSync;
