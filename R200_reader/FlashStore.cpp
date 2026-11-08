#include "FlashStore.h"
#include <LittleFS.h>

bool FlashStore::begin(const char *path, const char *csvHeader) {
  _path = path;
  _header = csvHeader;

  // true = když se oddíl nepodaří připojit (první spuštění), naformátovat ho
  if (!LittleFS.begin(true)) {
    Serial.println("Flash: LittleFS se nepodařilo připojit – zkontroluj Partition Scheme");
    _ready = false;
    return false;
  }

  _ready = LittleFS.exists(_path) || createFile();
  if (_ready) {
    Serial.printf("Flash: %s  %u B, obsazeno %u / %u B\n", _path,
                  (unsigned)fileSize(), (unsigned)usedBytes(), (unsigned)totalBytes());
  }
  return _ready;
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
