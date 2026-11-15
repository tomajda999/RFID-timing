#include "ServerClient.h"
#include <HTTPClient.h>
#include <WiFi.h>

static WiFiClient client;
static HTTPClient http;

void ServerClient::begin(const char *url, const char *apiKey) {
  _url = url;
  _apiKey = apiKey;
  http.setReuse(true);  // keep-alive – nenavazovat TCP spojení pro každý požadavek
  http.setConnectTimeout(TIMEOUT_MS);
  http.setTimeout(TIMEOUT_MS);
}

int ServerClient::post(const char *json, size_t len) {
  if (!enabled()) return -1;
  if (!http.begin(client, _url)) return -1;

  http.addHeader("Content-Type", "application/json");
  if (_apiKey && _apiKey[0]) http.addHeader("X-Api-Key", _apiKey);

  int code = http.POST((uint8_t *)json, len);
  if (code > 0) http.getString();  // přečíst odpověď, aby šlo spojení znovu použít
  http.end();                      // při setReuse(true) spojení nezavře
  return code;
}
