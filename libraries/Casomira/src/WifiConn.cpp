#include "WifiConn.h"
#include <WiFi.h>
#include <esp_wifi.h>
#include "TimeSync.h"

// Čitelný popis stavu Wi-Fi pro výpis do sériové linky
static const char *statusText(wl_status_t s) {
  switch (s) {
    case WL_CONNECTED:      return "připojeno";
    case WL_NO_SSID_AVAIL:  return "síť nenalezena (špatné SSID nebo slabý signál)";
    case WL_CONNECT_FAILED: return "připojení selhalo (špatné heslo?)";
    case WL_CONNECTION_LOST:return "spojení ztraceno";
    case WL_DISCONNECTED:   return "odpojeno";
    case WL_IDLE_STATUS:    return "čeká";
    default:                return "neznámý stav";
  }
}

void WifiConn::begin(const char *ssid, const char *password, const char *hostname) {
  _ssid = ssid;
  _password = password;

  WiFi.setHostname(hostname);  // musí být před WiFi.mode()/begin()
  WiFi.persistent(false);      // neukládat SSID/heslo do flash při každém WiFi.begin() –
                               // zápis do flash by pozastavil i jádro s měřením
  WiFi.mode(WIFI_STA);         // jen klient, ESP32 nevytváří vlastní síť
  WiFi.setAutoReconnect(true);

  Serial.printf("Wi-Fi: MAC %s, hostname %s\n", WiFi.macAddress().c_str(), hostname);
  if (!enabled()) {
    // bez Wi-Fi sítě: rádio zapnuté jen kvůli ESP-NOW, na pevném kanálu
    WiFi.disconnect();
    esp_wifi_set_channel(TimeSync::ESPNOW_CHANNEL, WIFI_SECOND_CHAN_NONE);
    Serial.printf("Wi-Fi: bez sítě (WIFI_SSID je prázdné), kanál %d\n", TimeSync::ESPNOW_CHANNEL);
    return;
  }
  connect();
}

void WifiConn::connect() {
  Serial.printf("Wi-Fi: připojuji k \"%s\"...\n", _ssid);
  WiFi.disconnect();
  WiFi.begin(_ssid, _password);
  _lastAttemptMs = millis();
}

void WifiConn::loop() {
  if (!enabled()) return;
  bool now = connected();

  // vypsat změnu stavu
  if (now && !_wasConnected) {
    Serial.printf("Wi-Fi: připojeno, IP %s, signál %d dBm\n",
                  WiFi.localIP().toString().c_str(), WiFi.RSSI());
  } else if (!now && _wasConnected) {
    Serial.println("Wi-Fi: spojení ztraceno");
    _lastAttemptMs = millis();  // dát automatickému znovupřipojení čas
  }
  _wasConnected = now;

  // pokud se do RETRY_MS nepřipojí, zkusit to znovu od začátku
  if (!now && millis() - _lastAttemptMs > RETRY_MS) {
    Serial.printf("Wi-Fi: %s\n", statusText(WiFi.status()));
    connect();
  }
}

bool WifiConn::connected() const {
  return WiFi.status() == WL_CONNECTED;
}
