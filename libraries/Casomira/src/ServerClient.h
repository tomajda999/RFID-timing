#pragma once

#include <Arduino.h>

// Odesílání průchodů na server časomíry (HTTP POST JSON na /api/passages).
//
// Spojení se drží otevřené (keep-alive), takže v lokální síti trvá jedno
// odeslání typicky jednotky až desítky ms. Odeslání blokuje loop() – data
// od čtečky se mezitím hromadí v RX bufferu UARTu (R200::RX_BUFFER_SIZE),
// proto je timeout krátký.
class ServerClient {
public:
  // url    – např. "http://192.168.1.10:8000/api/passages" (prázdné = vypnuto)
  // apiKey – posílá se v hlavičce X-Api-Key (prázdné = neposílat)
  void begin(const char *url, const char *apiKey);

  bool enabled() const { return _url && _url[0]; }

  // Pošle JSON. Vrací HTTP kód odpovědi, nebo záporné číslo při chybě
  // spojení (server nedostupný, timeout…).
  int post(const char *json, size_t len);

private:
  static const uint16_t TIMEOUT_MS = 1500;

  const char *_url = nullptr;
  const char *_apiKey = nullptr;
};
