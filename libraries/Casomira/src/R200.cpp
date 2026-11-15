#include "R200.h"

// Konstruktor – jen si zapamatuje, přes který hardwarový UART (Serial1)
// se čtečkou komunikujeme. Samotný UART se zatím nespouští.
R200::R200(HardwareSerial &serial) : _serial(serial) {}

// Spustí UART se zadanou rychlostí na zvolených pinech (8 datových bitů,
// bez parity, 1 stop bit) a vynuluje parser, aby čekal na začátek rámce.
// Přijímací buffer je zvětšený (výchozí 256 B vystačí jen na ~22 ms dat
// při 115200 Bd) – zápis do flash nebo Wi-Fi může loop() na chvíli zdržet
// a čtení štítků se mezitím nesmí ztratit. Musí se nastavit před begin().
void R200::begin(uint32_t baud, int8_t rxPin, int8_t txPin) {
  _serial.setRxBufferSize(RX_BUFFER_SIZE);
  _serial.begin(baud, SERIAL_8N1, rxPin, txPin);
  _state = WAIT_HEADER;
}

// Vybere z bufferu UARTu všechny bajty, které od čtečky zatím přišly,
// a postupně je předá parseru. Volá se v každém průchodu loop() – když se
// volá málo často, buffer UARTu přeteče a rámce se ztratí.
void R200::loop() {
  while (_serial.available()) {
    parseByte((uint8_t)_serial.read());
  }
}

// ---------------------------------------------------------------- příkazy

// Pošle příkaz 0x03 s parametrem 0x00 = "dej mi verzi hardwaru".
// Odpověď přijde asynchronně, zpracuje ji handleFrame() a uloží do _hwVersion.
// Rámec: AA 00 03 00 01 00 04 DD
void R200::requestHardwareVersion() {
  const uint8_t param = 0x00;  // 0x00 = HW verze, 0x01 = SW verze, 0x02 = výrobce
  sendCommand(CMD_GET_INFO, &param, 1);
}

// Pošle příkaz 0x22 – čtečka jednou proběhne inventuru (jedno "zeptání se"
// štítků v poli). Každý nalezený štítek pošle jako notifikační rámec.
// Rámec: AA 00 22 00 00 22 DD
void R200::singlePoll() {
  sendCommand(CMD_SINGLE_POLL, nullptr, 0);
}

// Pošle příkaz 0x27 – čtečka sama provede inventuru count-krát za sebou
// (0–65535) a každý přečtený štítek posílá jako notifikaci. ESP32 tedy
// nemusí posílat příkaz pro každé čtení. První bajt parametru je podle
// dokumentace rezervovaný a má hodnotu 0x22, následuje počet (MSB, LSB).
// Pro count = 10000: AA 00 27 00 03 22 27 10 83 DD
void R200::startMultiPoll(uint16_t count) {
  const uint8_t params[3] = {0x22, (uint8_t)(count >> 8), (uint8_t)(count & 0xFF)};
  sendCommand(CMD_MULTI_POLL, params, 3);
}

// Pošle příkaz 0x28 – okamžitě ukončí běžící opakovanou inventuru.
// Rámec: AA 00 28 00 00 28 DD
void R200::stopMultiPoll() {
  sendCommand(CMD_STOP_POLL, nullptr, 0);
}

// Pošle příkaz 0x07 – nastaví pracovní oblast (region), tj. frekvenční
// pásmo, ve kterém čtečka vysílá. V EU je povolené pásmo 865–868 MHz,
// proto REGION_EUROPE (0x03). Čtečka odpoví rámcem s parametrem 0x00 = OK.
// Pro Evropu: AA 00 07 00 01 03 0B DD
void R200::setRegion(uint8_t region) {
  sendCommand(CMD_SET_REGION, &region, 1);
}

// Pošle příkaz 0x08 – zeptá se na aktuální region.
// Odpověď zpracuje handleFrame() a uloží do _region.
// Rámec: AA 00 08 00 00 08 DD
void R200::requestRegion() {
  sendCommand(CMD_GET_REGION, nullptr, 0);
}

// Pošle příkaz 0xB7 – zeptá se na aktuální vysílací výkon.
// Odpověď zpracuje handleFrame() a uloží do _power (v setinách dBm).
void R200::requestPower() {
  sendCommand(CMD_GET_POWER, nullptr, 0);
}

// Pošle příkaz 0xB6 – nastaví vysílací výkon v setinách dBm
// (2000 = 20 dBm). Vyšší výkon = větší dosah čtení, ale i vyšší odběr.
void R200::setPower(uint16_t centiDbm) {
  const uint8_t params[2] = {(uint8_t)(centiDbm >> 8), (uint8_t)(centiDbm & 0xFF)};
  sendCommand(CMD_SET_POWER, params, 2);
}

// Sestaví a odešle kompletní příkazový rámec:
//   AA | 00 | cmd | délka(MSB) | délka(LSB) | data... | checksum | DD
// Checksum je součet všech bajtů od typu rámce po poslední bajt dat,
// z něhož se bere jen nejnižší bajt – proto stačí sčítat do uint8_t,
// přetečení udělá "& 0xFF" samo.
void R200::sendCommand(uint8_t cmd, const uint8_t *data, uint16_t len) {
  uint8_t sum = TYPE_COMMAND + cmd + (uint8_t)(len >> 8) + (uint8_t)(len & 0xFF);

  _serial.write(FRAME_HEADER);
  _serial.write(TYPE_COMMAND);
  _serial.write(cmd);
  _serial.write((uint8_t)(len >> 8));
  _serial.write((uint8_t)(len & 0xFF));
  for (uint16_t i = 0; i < len; i++) {
    _serial.write(data[i]);
    sum += data[i];
  }
  _serial.write(sum);
  _serial.write(FRAME_END);
}

// ---------------------------------------------------------------- parser

// Stavový automat, který z proudu bajtů skládá rámce. Každý přijatý bajt
// posune automat o krok dál:
//   WAIT_HEADER   – čeká na 0xAA (vše ostatní, např. smetí po resetu, zahodí)
//   READ_TYPE     – typ rámce (01 odpověď, 02 notifikace)
//   READ_CMD      – kód příkazu, ke kterému rámec patří
//   READ_PL_*     – dva bajty délky dat
//   READ_DATA     – samotná data, ukládají se do _data
//   READ_CHECKSUM – porovná přijatý checksum se spočítaným, při chybě rámec zahodí
//   READ_END      – musí přijít 0xDD, pak se rámec předá do handleFrame()
// Díky tomu nevadí, když rámec přijde rozdělený do více volání loop().
void R200::parseByte(uint8_t b) {
  switch (_state) {
    case WAIT_HEADER:
      if (b == FRAME_HEADER) {
        _sum = 0;
        _state = READ_TYPE;
      }
      break;

    case READ_TYPE:
      _type = b;
      _sum += b;
      _state = READ_CMD;
      break;

    case READ_CMD:
      _cmd = b;
      _sum += b;
      _state = READ_PL_MSB;
      break;

    case READ_PL_MSB:
      _pl = (uint16_t)b << 8;
      _sum += b;
      _state = READ_PL_LSB;
      break;

    case READ_PL_LSB:
      _pl |= b;
      _sum += b;
      _index = 0;
      if (_pl > MAX_DATA_LEN) {
        _state = WAIT_HEADER;  // nesmyslná délka – zahodit
      } else {
        _state = (_pl == 0) ? READ_CHECKSUM : READ_DATA;
      }
      break;

    case READ_DATA:
      _data[_index++] = b;
      _sum += b;
      if (_index >= _pl) _state = READ_CHECKSUM;
      break;

    case READ_CHECKSUM:
      _state = (b == _sum) ? READ_END : WAIT_HEADER;
      break;

    case READ_END:
      if (b == FRAME_END) handleFrame();
      _state = WAIT_HEADER;
      break;
  }
}

// Zavolá se pro každý kompletní a platný rámec. Podle typu a kódu příkazu
// rozhodne, co s ním: notifikace o štítku pošle do handleTagNotification(),
// odpovědi na dotazy uloží do proměnných (verze, výkon, chyba).
// Zároveň si poznamená čas – podle něj .ino pozná, že čtečka ještě "žije".
void R200::handleFrame() {
  _lastFrameMs = millis();

  if (_type == TYPE_NOTIFICATION &&
      (_cmd == CMD_SINGLE_POLL || _cmd == CMD_MULTI_POLL)) {
    handleTagNotification();
    return;
  }

  if (_type != TYPE_RESPONSE) return;

  switch (_cmd) {
    case CMD_GET_INFO:
      // data[0] = typ informace, zbytek = ASCII text (např. "M100 V1.00")
      if (_pl >= 1 && _data[0] == 0x00) {
        uint16_t n = min<uint16_t>(_pl - 1, sizeof(_hwVersion) - 1);
        memcpy(_hwVersion, &_data[1], n);
        _hwVersion[n] = '\0';
      }
      break;

    case CMD_GET_REGION:
      if (_pl >= 1) _region = _data[0];
      break;

    case CMD_GET_POWER:
      if (_pl >= 2) _power = ((int16_t)_data[0] << 8) | _data[1];
      break;

    case CMD_ERROR:
      // chybový rámec – data[0] je chybový kód (0x15 = žádný štítek v poli)
      if (_pl >= 1) _lastError = _data[0];
      break;
  }
}

// Rozebere data notifikace o přečteném štítku:
//   RSSI(1 B) | PC(2 B) | EPC(n B) | CRC(2 B)
// RSSI je bajt se znaménkem přímo v dBm (0xC9 = -55 dBm, čím blíž nule,
// tím silnější signál). Délka EPC se dopočítá z celkové délky dat.
// Časová značka je okamžik, kdy ESP32 přijalo celý rámec (millis() z
// handleFrame()), tedy ms od startu ESP32.
// Výsledek předá uživatelskému callbacku nastavenému přes onTag().
void R200::handleTagNotification() {
  if (_pl < 5) return;

  Tag tag;
  tag.timestampMs = _lastFrameMs;
  tag.rssi = (int8_t)_data[0];
  tag.pc = ((uint16_t)_data[1] << 8) | _data[2];
  tag.epcLen = min<uint16_t>(_pl - 5, MAX_EPC_LEN);
  memcpy(tag.epc, &_data[3], tag.epcLen);

  _lastError = 0;
  if (_tagCallback) _tagCallback(tag);
}

// Pomocná funkce: převede bajty EPC na čitelný hex řetězec
// (např. "30751FEB705C5904E3D50D70") do bufferu out o velikosti outLen.
void R200::epcToString(const Tag &tag, char *out, size_t outLen) {
  bytesToHex(tag.epc, tag.epcLen, out, outLen);
}

// Totéž pro libovolné pole bajtů (používá se i pro uložené průchody).
void R200::bytesToHex(const uint8_t *data, uint8_t len, char *out, size_t outLen) {
  if (outLen == 0) return;
  size_t pos = 0;
  for (uint8_t i = 0; i < len && pos + 2 < outLen; i++) {
    pos += snprintf(out + pos, outLen - pos, "%02X", data[i]);
  }
  out[pos] = '\0';
}

// Pomocná funkce: vrátí ID závodníka jako ASCII text. ID tvoří posledních
// ID_LEN (6) bajtů EPC, úvodní bajty se ignorují, např.
// 00 00 00 00 00 00 55 4E 49 30 30 34 -> "UNI004".
void R200::epcToAscii(const Tag &tag, char *out, size_t outLen) {
  epcIdToAscii(tag.epc, tag.epcLen, out, outLen);
}

// Totéž pro pole bajtů EPC (používá se i pro uložené průchody).
// Když je EPC kratší než ID_LEN, vezme se celé.
void R200::epcIdToAscii(const uint8_t *epc, uint8_t len, char *out, size_t outLen) {
  uint8_t n = (len > ID_LEN) ? ID_LEN : len;
  bytesToAscii(epc + (len - n), n, out, outLen);
}

// Převede libovolné pole bajtů na ASCII text. Nulové bajty na konci
// (výplň) se vynechají, ostatní netisknutelné bajty se nahradí '.'.
void R200::bytesToAscii(const uint8_t *data, uint8_t len, char *out, size_t outLen) {
  if (outLen == 0) return;

  while (len > 0 && data[len - 1] == 0x00) len--;  // oříznout výplň

  size_t pos = 0;
  for (uint8_t i = 0; i < len && pos + 1 < outLen; i++) {
    uint8_t ch = data[i];
    out[pos++] = (ch >= 0x20 && ch <= 0x7E) ? (char)ch : '.';
  }
  out[pos] = '\0';
}

// Pomocná funkce: vrátí název regionu podle kódu (pro výpis).
const char *R200::regionName(int16_t region) {
  switch (region) {
    case REGION_CHINA_900: return "China 900 MHz";
    case REGION_US:        return "US";
    case REGION_EUROPE:    return "Europe";
    case REGION_CHINA_800: return "China 800 MHz";
    case REGION_KOREA:     return "Korea";
    case -1:               return "neznámý";
    default:               return "jiný";
  }
}
