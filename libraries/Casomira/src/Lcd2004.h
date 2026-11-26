#pragma once

#include <Arduino.h>
#include <Wire.h>

// Ovladač znakového LCD 20x4 (řadič HD44780) s I2C převodníkem PCF8574 –
// běžný modul "LCD 2004 I2C". Bez externí knihovny.
//
// Zapojení PCF8574 -> HD44780 (u těchto modulů standardní):
//   P0 = RS, P1 = RW, P2 = E, P3 = podsvícení, P4–P7 = D4–D7
//
// Displej se ovládá ve 4bitovém režimu; každý znak = 2 půlbajty, každý
// půlbajt = 3 zápisy do PCF8574 (data, E=1, E=0). Celý řádek (20 znaků) se
// posílá jedním I2C přenosem (120 B) – při 100 kHz trvá cca 11 ms.
// Proto se smí volat jen mimo úlohu měření (v systémové úloze na jádře 0).
class Lcd2004 {
public:
  static const uint8_t COLS = 20;
  static const uint8_t ROWS = 4;

  // Spustí I2C a najde displej. address = 0 -> vyzkouší běžné adresy
  // (0x27, 0x3F a celé rozsahy 0x20–0x27, 0x38–0x3F). Vrací false, když
  // displej neodpovídá.
  bool begin(int8_t sdaPin, int8_t sclPin, uint8_t address = 0);

  bool ready() const { return _addr != 0; }
  uint8_t address() const { return _addr; }

  // Zapíše celý řádek (doplní mezerami / ořízne na 20 znaků).
  // Když se text nezměnil, nic neposílá.
  void printLine(uint8_t row, const char *text);

  void clear();
  void backlight(bool on);

private:
  bool probe(uint8_t addr);
  void writeNibbles(const uint8_t *nibbles, size_t count, bool rs);
  void command(uint8_t cmd);
  void init4bit();

  uint8_t _addr = 0;
  uint8_t _backlight = 0x08;
  char    _shown[ROWS][COLS + 1] = {};
};
