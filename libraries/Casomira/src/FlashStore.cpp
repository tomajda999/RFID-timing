#include "FlashStore.h"
#include <LittleFS.h>

bool FlashStore::begin(const char *path, const char *csvHeader) {
  _path = path;
  _header = csvHeader;

  // Datový oddíl: LilyGO doporučuje schéma "16M Flash (3MB APP/9.9MB FATFS)",
  // kde se oddíl jmenuje "ffat"; jiná schémata ho mají jako "spiffs".
  // Zkusí se oba – LittleFS ho při prvním spuštění sám naformátuje.
  // (true = když se oddíl nepodaří připojit, naformátovat ho)
  if (!LittleFS.begin(true, "/littlefs", 10, "ffat") &&
      !LittleFS.begin(true, "/littlefs", 10, "spiffs")) {
    Serial.println("Flash: LittleFS se nepodařilo připojit – zkontroluj Partition Scheme "
                   "(\"16M Flash (3MB APP/9.9MB FATFS)\")");
    _ready = false;
    return false;
  }

  // soubor ze starší verze (jiné sloupce CSV) odložit stranou, ať se nemíchají
  if (LittleFS.exists(_path) && !headerMatches()) {
    char old[48];
    for (int i = 1; i < 100; i++) {
      snprintf(old, sizeof(old), "%s.old%d", _path, i);
      if (!LittleFS.exists(old)) break;
    }
    LittleFS.rename(_path, old);
    Serial.printf("Flash: soubor se starým formátem přejmenován na %s\n", old);
  }

  _ready = LittleFS.exists(_path) || createFile();
  if (_ready) {
    Serial.printf("Flash: %s  %u B, obsazeno %u / %u B\n", _path,
                  (unsigned)fileSize(), (unsigned)usedBytes(), (unsigned)totalBytes());
  }
  return _ready;
}

// Porovná první řádek souboru s aktuální hlavičkou CSV
bool FlashStore::headerMatches() {
  File f = LittleFS.open(_path, FILE_READ);
  if (!f) return false;
  char line[128];
  size_t n = 0;
  while (f.available() && n < sizeof(line) - 1) {
    int c = f.read();
    if (c == '\n' || c == '\r' || c < 0) break;
    line[n++] = (char)c;
  }
  line[n] = '\0';
  f.close();
  return strcmp(line, _header) == 0;
}

bool FlashStore::createFile() {
  File f = LittleFS.open(_path, FILE_WRITE);
  if (!f) return false;
  f.println(_header);
  f.close();
  return true;
}

bool FlashStore::append(const char *line) {
  if (!_ready) return false;

  File f = LittleFS.open(_path, FILE_APPEND);
  if (!f) return false;
  size_t len = strlen(line);
  size_t written = f.printf("%s\n", line);  // řádek i konec řádku jedním zápisem
  f.close();  // zavření zapíše data i metadata souboru do flash
  return written == len + 1;
}

void FlashStore::dump(Print &out) {
  if (!_ready) return;
  File f = LittleFS.open(_path, FILE_READ);
  if (!f) return;
  uint8_t buf[128];
  while (f.available()) {
    size_t n = f.read(buf, sizeof(buf));
    out.write(buf, n);
  }
  f.close();
}

bool FlashStore::clear() {
  if (!_ready) return false;
  LittleFS.remove(_path);
  return createFile();
}

size_t FlashStore::fileSize() const {
  if (!_ready) return 0;
  File f = LittleFS.open(_path, FILE_READ);
  if (!f) return 0;
  size_t s = f.size();
  f.close();
  return s;
}

size_t FlashStore::usedBytes() const  { return _ready ? LittleFS.usedBytes() : 0; }
size_t FlashStore::totalBytes() const { return _ready ? LittleFS.totalBytes() : 0; }
