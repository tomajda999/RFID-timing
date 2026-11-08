#pragma once

#include <Arduino.h>

// Ovladač UHF RFID čtečky R200 (protokol V2.3.3)
// Rámec: AA | Type | Cmd | PL(MSB) | PL(LSB) | Data... | Checksum | DD
// Checksum = nejnižší bajt součtu Type..poslední bajt dat

class R200 {
public:
  // Typy rámců
  static const uint8_t FRAME_HEADER       = 0xAA;
  static const uint8_t FRAME_END          = 0xDD;
  static const uint8_t TYPE_COMMAND       = 0x00;
  static const uint8_t TYPE_RESPONSE      = 0x01;
  static const uint8_t TYPE_NOTIFICATION  = 0x02;

  // Kódy příkazů
  static const uint8_t CMD_GET_INFO       = 0x03;
  static const uint8_t CMD_SET_REGION     = 0x07;
  static const uint8_t CMD_GET_REGION     = 0x08;
  static const uint8_t CMD_SINGLE_POLL    = 0x22;
  static const uint8_t CMD_MULTI_POLL     = 0x27;
  static const uint8_t CMD_STOP_POLL      = 0x28;
  static const uint8_t CMD_GET_POWER      = 0xB7;
  static const uint8_t CMD_SET_POWER      = 0xB6;
  static const uint8_t CMD_ERROR          = 0xFF;

  // Chybové kódy
  static const uint8_t ERR_INVENTORY_FAIL = 0x15;  // žádný štítek / chyba CRC

  // Kódy regionů (pracovní oblast, příkaz 0x07/0x08)
  static const uint8_t REGION_CHINA_900   = 0x01;
  static const uint8_t REGION_US          = 0x02;
  static const uint8_t REGION_EUROPE      = 0x03;
  static const uint8_t REGION_CHINA_800   = 0x04;
  static const uint8_t REGION_KOREA       = 0x06;

  static const uint8_t MAX_EPC_LEN        = 62;
  static const uint8_t ID_LEN             = 6;   // ID závodníka = posledních 6 bajtů EPC
  static const uint16_t MAX_DATA_LEN      = 255;
  static const uint16_t RX_BUFFER_SIZE    = 4096;  // přijímací buffer UARTu (B)

  struct Tag {
    uint8_t  epc[MAX_EPC_LEN];
    uint8_t  epcLen;
    uint16_t pc;
    int8_t   rssi;         // dBm
    uint32_t timestampMs;  // čas přečtení – millis() ESP32 při příjmu rámce
  };

  typedef void (*TagCallback)(const Tag &tag);

  explicit R200(HardwareSerial &serial);

  void begin(uint32_t baud, int8_t rxPin, int8_t txPin);

  // Musí se volat co nejčastěji v loop() – zpracovává příchozí bajty
  void loop();

  void onTag(TagCallback cb) { _tagCallback = cb; }

  // Příkazy
  void requestHardwareVersion();
  void singlePoll();
  void startMultiPoll(uint16_t count);
  void stopMultiPoll();
  void setRegion(uint8_t region);   // REGION_EUROPE apod.
  void requestRegion();
  void requestPower();
  void setPower(uint16_t centiDbm);  // např. 2000 = 20 dBm

  // Poslední přijaté informace
  const char *hardwareVersion() const { return _hwVersion; }
  int16_t powerCentiDbm() const { return _power; }
  int16_t region() const { return _region; }  // -1 = zatím neznámý
  uint8_t lastError() const { return _lastError; }
  uint32_t lastFrameMillis() const { return _lastFrameMs; }  // čas posledního platného rámce

  static void epcToString(const Tag &tag, char *out, size_t outLen);
  static void epcToAscii(const Tag &tag, char *out, size_t outLen);
  static void bytesToHex(const uint8_t *data, uint8_t len, char *out, size_t outLen);
  static void bytesToAscii(const uint8_t *data, uint8_t len, char *out, size_t outLen);
  static void epcIdToAscii(const uint8_t *epc, uint8_t len, char *out, size_t outLen);
  static const char *regionName(int16_t region);

private:
  enum ParseState {
    WAIT_HEADER,
    READ_TYPE,
    READ_CMD,
    READ_PL_MSB,
    READ_PL_LSB,
    READ_DATA,
    READ_CHECKSUM,
    READ_END
  };

  void sendCommand(uint8_t cmd, const uint8_t *data, uint16_t len);
  void parseByte(uint8_t b);
  void handleFrame();
  void handleTagNotification();

  HardwareSerial &_serial;
  TagCallback     _tagCallback = nullptr;

  ParseState _state = WAIT_HEADER;
  uint8_t    _type = 0;
  uint8_t    _cmd = 0;
  uint16_t   _pl = 0;
  uint16_t   _index = 0;
  uint8_t    _sum = 0;
  uint8_t    _data[MAX_DATA_LEN];

  char    _hwVersion[32] = "";
  int16_t _power = -1;
  int16_t _region = -1;
  uint8_t _lastError = 0;
  uint32_t _lastFrameMs = 0;
};
