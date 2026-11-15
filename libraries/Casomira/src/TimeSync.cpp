#include "TimeSync.h"
#include <WiFi.h>
#include <esp_now.h>
#include <esp_wifi.h>
#include <esp_timer.h>
#include <esp_arduino_version.h>

TimeSync timeSync;

// Zpráva ESP-NOW (posílá se broadcastem – není potřeba znát MAC druhé brány)
struct __attribute__((packed)) SyncMsg {
  uint32_t magic;      // SYNC_MAGIC – odliší zprávy časomíry od cizích
  uint8_t  version;
  uint8_t  type;       // MSG_REQUEST / MSG_RESPONSE
  uint16_t seq;        // číslo dotazu (odpověď ho vrací)
  uint32_t masterId;   // ID relace hlavní brány (v odpovědi)
  int64_t  t1;         // SLAVE: čas odeslání dotazu (µs)
  int64_t  t2;         // MASTER: čas přijetí dotazu (µs)
  int64_t  t3;         // MASTER: čas odeslání odpovědi (µs)
};

static const uint32_t SYNC_MAGIC   = 0x524D5343;  // "CSMR"
static const uint8_t  SYNC_VERSION = 1;
static const uint8_t  MSG_REQUEST  = 1;
static const uint8_t  MSG_RESPONSE = 2;
static const uint8_t  BROADCAST[6] = {0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF};

// Přijatá zpráva i s časem přijetí – z callbacku ESP-NOW (běží v úloze
// Wi-Fi) se předává do loop() přes frontu FreeRTOS.
struct RxItem {
  SyncMsg msg;
  int64_t rxUs;
};
static QueueHandle_t rxQueue = nullptr;

static inline int64_t nowUs() { return esp_timer_get_time(); }

// Callback ESP-NOW: hned zaznamenat čas přijetí a předat do fronty.
// Podpis se liší podle verze Arduino core pro ESP32 (2.x / 3.x).
#if ESP_ARDUINO_VERSION_MAJOR >= 3
static void onRecv(const esp_now_recv_info_t *, const uint8_t *data, int len) {
#else
static void onRecv(const uint8_t *, const uint8_t *data, int len) {
#endif
  int64_t rx = nowUs();
  if (len != (int)sizeof(SyncMsg) || !rxQueue) return;
  RxItem item;
  memcpy(&item.msg, data, sizeof(SyncMsg));
  if (item.msg.magic != SYNC_MAGIC || item.msg.version != SYNC_VERSION) return;
  item.rxUs = rx;
  xQueueSend(rxQueue, &item, 0);
}

bool TimeSync::begin(Role role, uint32_t sessionId) {
  _role = role;
  _sessionId = sessionId;
  if (role == OFF) return true;

  if (role == MASTER) {
    // hlavní brána je referencí sama sobě
    _offsetUs = 0;
    _offsetMs = 0;
    _syncId = sessionId;
    _synced = true;
  }

  // ESP-NOW potřebuje zapnuté Wi-Fi v režimu stanice (zařídí WifiConn)
  rxQueue = xQueueCreate(16, sizeof(RxItem));
  if (esp_now_init() != ESP_OK) {
    Serial.println("Sync: ESP-NOW se nepodařilo spustit");
    _role = OFF;
    return false;
  }
  esp_now_register_recv_cb(onRecv);

  esp_now_peer_info_t peer = {};
  memcpy(peer.peer_addr, BROADCAST, 6);
  peer.channel = 0;                 // 0 = aktuální kanál Wi-Fi
  peer.ifidx = WIFI_IF_STA;
  peer.encrypt = false;
  esp_now_add_peer(&peer);

  Serial.printf("Sync: %s, kanál %d\n",
                role == MASTER ? "HLAVNÍ brána (referenční čas)" : "podřízená brána",
                WiFi.channel());
  if (role == SLAVE) start();
  return true;
}

void TimeSync::start() {
  if (_role != SLAVE) return;
  _synced = false;
  _running = true;
  _samples = 0;
  _bestRttUs = UINT32_MAX;
  _firstReplyMs = 0;
  _masterId = 0;
  _conflict = false;
  _requestsOnChannel = 0;
  _lastStatusMs = millis();
  Serial.println("Sync: hledám hlavní bránu...");
}

void TimeSync::sendRequest() {
  SyncMsg m = {};
  m.magic = SYNC_MAGIC;
  m.version = SYNC_VERSION;
  m.type = MSG_REQUEST;
  m.seq = ++_seq;
  m.t1 = nowUs();                   // čas těsně před odesláním
  _t1[m.seq % 16] = m.t1;
  esp_now_send(BROADCAST, (const uint8_t *)&m, sizeof(m));
}

// MASTER: odpovědět – t2 = čas přijetí (z callbacku), t3 = těsně před odesláním.
// Zdržení mezi t2 a t3 (např. zápis do flash) výsledek neovlivní, odečte se.
void TimeSync::handleRequest(const SyncMsg &req, int64_t rxUs) {
  SyncMsg m = req;
  m.type = MSG_RESPONSE;
  m.masterId = _sessionId;
  m.t2 = rxUs;
  m.t3 = nowUs();
  esp_now_send(BROADCAST, (const uint8_t *)&m, sizeof(m));
}

// SLAVE: vyhodnotit jedno měření
void TimeSync::handleResponse(const SyncMsg &m, int64_t t4) {
  if (!_running) return;
  int64_t t1 = _t1[m.seq % 16];
  if (t1 != m.t1) return;           // odpověď na jiný (starý) dotaz

  if (_masterId == 0) {
    _masterId = m.masterId;
    _firstReplyMs = millis();
    Serial.printf("Sync: hlavní brána nalezena (relace %08lX), měřím...\n",
                  (unsigned long)_masterId);
  } else if (m.masterId != _masterId) {
    _conflict = true;               // dvě hlavní brány – chyba nastavení
  }

  int64_t rtt = (t4 - m.t1) - (m.t3 - m.t2);
  if (rtt < 0) rtt = 0;
  int64_t offset = ((m.t2 - m.t1) + (m.t3 - t4)) / 2;

  _samples++;
  if ((uint32_t)rtt < _bestRttUs) {   // ponechat měření s nejkratší odezvou
    _bestRttUs = (uint32_t)rtt;
    _offsetUs = offset;
  }
}

void TimeSync::finish() {
  _running = false;
  if (_conflict) {
    Serial.println("Sync: CHYBA – odpověděly dvě hlavní brány, zkontroluj nastavení "
                   "(jen jedna brána smí být MASTER). Opakuj příkazem \"sync\".");
    return;
  }
  if (_samples < SAMPLES_MIN) {
    Serial.printf("Sync: CHYBA – jen %u měření, opakuji...\n", _samples);
    start();
    return;
  }
  _offsetMs = (int32_t)((_offsetUs >= 0 ? _offsetUs + 500 : _offsetUs - 500) / 1000);
  _syncId = _masterId;
  _synced = true;
  Serial.printf("Sync: HOTOVO – posun %+.3f ms, odezva %.3f ms (přesnost lepší než ±%.3f ms), "
                "%u měření\n",
                _offsetUs / 1000.0, _bestRttUs / 1000.0, _bestRttUs / 2000.0, _samples);
  Serial.println("Sync: bránu už nerestartuj, jinak se synchronizace ztratí.");
}

// Bez připojené Wi-Fi zkoušet postupně kanály 1–13, dokud se hlavní
// brána neozve (s Wi-Fi je kanál daný přístupovým bodem).
void TimeSync::nextChannel() {
  if (WiFi.status() == WL_CONNECTED) return;
  uint8_t ch = WiFi.channel() % 13 + 1;
  esp_wifi_set_channel(ch, WIFI_SECOND_CHAN_NONE);
}

void TimeSync::loop() {
  if (_role == OFF) return;

  RxItem item;
  while (rxQueue && xQueueReceive(rxQueue, &item, 0) == pdTRUE) {
    if (_role == MASTER && item.msg.type == MSG_REQUEST) handleRequest(item.msg, item.rxUs);
    if (_role == SLAVE && item.msg.type == MSG_RESPONSE) handleResponse(item.msg, item.rxUs);
  }

  if (_role != SLAVE || !_running) return;

  uint32_t now = millis();
  if (_samples >= SAMPLES_WANTED ||
      (_firstReplyMs && now - _firstReplyMs > COLLECT_MAX_MS)) {
    finish();
    return;
  }

  if (now - _lastRequestMs >= REQUEST_MS) {
    _lastRequestMs = now;
    if (_masterId == 0 && ++_requestsOnChannel > 10) {
      _requestsOnChannel = 0;
      nextChannel();
    }
    sendRequest();
  }

  if (_masterId == 0 && now - _lastStatusMs > 5000) {
    _lastStatusMs = now;
    Serial.printf("Sync: hlavní brána neodpovídá (kanál %d) – je zapnutá a ve stejné síti?\n",
                  WiFi.channel());
  }
}

uint32_t TimeSync::toSyncedMs(uint32_t localMs) const {
  if (!_synced) return localMs;
  // přetečení uint32 (po 49 dnech) je v pořádku – server počítá modulo 2^32
  return localMs + (uint32_t)_offsetMs;
}

void TimeSync::printStatus(Print &out) const {
  switch (_role) {
    case OFF:
      out.println("Sync: vypnuto");
      break;
    case MASTER:
      out.printf("Sync: HLAVNÍ brána, ID synchronizace %08lX\n", (unsigned long)_syncId);
      break;
    case SLAVE:
      if (_synced) {
        out.printf("Sync: synchronizováno s %08lX, posun %+.3f ms, odezva %.3f ms\n",
                   (unsigned long)_syncId, _offsetUs / 1000.0, _bestRttUs / 1000.0);
      } else {
        out.printf("Sync: NESYNCHRONIZOVÁNO%s\n", _running ? " (probíhá)" : "");
      }
      break;
  }
}
