#pragma once

#include <Arduino.h>

// Trvalé ukládání průchodů do interní flash paměti ESP32 (souborový
// systém LittleFS). Průchody se připisují jako řádky do CSV souboru,
// který přežije restart i výpadek napájení.
//
// LittleFS používá datový oddíl flash (v Arduino IDE: Tools -> Partition
// Scheme "16M Flash (3MB APP/9.9MB FATFS)" = 9,9 MB pro data – oddíl "ffat"
// se použije pro LittleFS). Jeden průchod zabere cca 85 B, vejde se tedy
// přes 100 000 průchodů.
//
// Soubor se po každém zápisu zavře – data jsou tak hned bezpečně ve flash
// a při výpadku napájení se ztratí nanejvýš právě zapisovaný řádek.
class FlashStore {
public:
  // Připojí souborový systém (při prvním spuštění ho naformátuje)
  // a když soubor neexistuje, vytvoří ho s hlavičkou CSV.
  bool begin(const char *path, const char *csvHeader);

  // Připíše jeden řádek na konec souboru. false = zápis selhal (plná flash…)
  bool append(const char *line);

  // Vypíše celý soubor (např. do Serial)
  void dump(Print &out);

  // Smaže všechny uložené průchody a založí nový soubor s hlavičkou
  bool clear();

  bool   ready() const { return _ready; }
  size_t fileSize() const;
  size_t usedBytes() const;
  size_t totalBytes() const;

private:
  bool createFile();
  bool headerMatches();

  const char *_path = nullptr;
  const char *_header = nullptr;
  bool        _ready = false;
};
