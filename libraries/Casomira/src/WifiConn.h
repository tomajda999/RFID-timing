#pragma once

#include <Arduino.h>

// Připojení ESP32 k Wi-Fi síti (režim stanice) s automatickým
// znovupřipojením. Nic neblokuje: begin() jen zahájí připojování a loop()
// stav hlídá – čtení štítků tak běží dál, i když Wi-Fi zrovna nejede.
// Průchody se mezitím hromadí ve frontě PassageLog a odešlou se,
// jakmile je síť zase k dispozici.
class WifiConn {
public:
  // ssid, password – přihlašovací údaje (viz secrets.h)
  // hostname       – jméno zařízení v síti (např. "casomira-finish")
  void begin(const char *ssid, const char *password, const char *hostname);

  // Volat v každém průchodu loop() – hlídá spojení a vypisuje změny stavu
  void loop();

  bool connected() const;
  bool enabled() const { return _ssid && _ssid[0]; }  // prázdné SSID = bez Wi-Fi

private:
  static const uint32_t RETRY_MS = 15000;  // jak dlouho čekat na připojení, než to zkusit znovu

  void connect();

  const char *_ssid = nullptr;
  const char *_password = nullptr;
  bool        _wasConnected = false;
  uint32_t    _lastAttemptMs = 0;
};
