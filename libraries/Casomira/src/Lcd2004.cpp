#include "Lcd2004.h"

static const uint8_t PIN_RS = 0x01;
static const uint8_t PIN_E  = 0x04;
static const uint8_t ROW_OFFSET[Lcd2004::ROWS] = {0x00, 0x40, 0x14, 0x54};  // adresy řádků 20x4

bool Lcd2004::probe(uint8_t addr) {
  Wire.beginTransmission(addr);
  return Wire.endTransmission() == 0;
}

bool Lcd2004::begin(int8_t sdaPin, int8_t sclPin, uint8_t address) {
  Wire.begin(sdaPin, sclPin, 100000);   // PCF8574 je stavěný na 100 kHz
  Wire.setTimeOut(20);                  // odpojený displej nesmí dlouho blokovat

  _addr = 0;
  if (address) {
    if (probe(address)) _addr = address;
  } else {
    // nejčastější adresy napřed, pak zbytek rozsahů PCF8574 / PCF8574A
    const uint8_t first[] = {0x27, 0x3F};
    for (uint8_t a : first) if (!_addr && probe(a)) _addr = a;
    for (uint8_t a = 0x20; !_addr && a <= 0x27; a++) if (probe(a)) _addr = a;
    for (uint8_t a = 0x38; !_addr && a <= 0x3F; a++) if (probe(a)) _addr = a;
  }
  if (!_addr) return false;

  init4bit();
  for (uint8_t r = 0; r < ROWS; r++) _shown[r][0] = '\x01';  // vynutit první zápis
  return true;
}

// Pošle půlbajty (horní 4 bity) jedním I2C přenosem: pro každý data, E=1, E=0.
void Lcd2004::writeNibbles(const uint8_t *nibbles, size_t count, bool rs) {
  Wire.beginTransmission(_addr);
  for (size_t i = 0; i < count; i++) {
    uint8_t v = (nibbles[i] & 0xF0) | _backlight | (rs ? PIN_RS : 0);
    Wire.write(v);
    Wire.write(v | PIN_E);   // E – displej převezme data na sestupné hraně
    Wire.write(v);
  }
  Wire.endTransmission();
  // každý I2C bajt trvá ~90 µs, takže i nejpomalejší běžný příkaz HD44780
  // (37 µs) je hotový dřív, než přijde další – není potřeba čekat navíc
}

void Lcd2004::command(uint8_t cmd) {
  uint8_t n[2] = {(uint8_t)(cmd & 0xF0), (uint8_t)(cmd << 4)};
  writeNibbles(n, 2, false);
}

// Inicializace HD44780 do 4bitového režimu (podle datasheetu)
void Lcd2004::init4bit() {
  delay(50);
  uint8_t n3 = 0x30, n2 = 0x20;
  writeNibbles(&n3, 1, false); delay(5);
  writeNibbles(&n3, 1, false); delayMicroseconds(200);
  writeNibbles(&n3, 1, false); delayMicroseconds(200);
  writeNibbles(&n2, 1, false);   // od teď 4bitový režim
  command(0x28);                 // 4 bity, 2 "logické" řádky (u 20x4 = 4 řádky), znak 5x8
  command(0x0C);                 // displej zapnout, kurzor vypnout
  command(0x06);                 // po zápisu posunout kurzor doprava
  clear();
}

void Lcd2004::clear() {
  if (!_addr) return;
  command(0x01);
  delay(2);                      // smazání trvá až 1,52 ms
  for (uint8_t r = 0; r < ROWS; r++) memset(_shown[r], ' ', COLS), _shown[r][COLS] = 0;
}

void Lcd2004::backlight(bool on) {
  _backlight = on ? 0x08 : 0x00;
  if (!_addr) return;
  Wire.beginTransmission(_addr);
  Wire.write(_backlight);
  Wire.endTransmission();
}

void Lcd2004::printLine(uint8_t row, const char *text) {
  if (!_addr || row >= ROWS) return;

  // doplnit mezerami na 20 znaků; znaky mimo ASCII (čeština) displej nemá
  char line[COLS + 1];
  size_t len = strlen(text);
  for (uint8_t i = 0; i < COLS; i++) {
    char c = i < len ? text[i] : ' ';
    line[i] = (c >= 0x20 && c <= 0x7E) ? c : '?';
  }
  line[COLS] = 0;
  if (memcmp(line, _shown[row], COLS) == 0) return;   // beze změny – nic neposílat

  command(0x80 | ROW_OFFSET[row]);                     // kurzor na začátek řádku
  uint8_t n[COLS * 2];
  for (uint8_t i = 0; i < COLS; i++) {
    n[2 * i] = line[i] & 0xF0;
    n[2 * i + 1] = (uint8_t)(line[i] << 4);
  }
  writeNibbles(n, COLS * 2, true);                     // 120 B jedním přenosem
  memcpy(_shown[row], line, COLS + 1);
}
