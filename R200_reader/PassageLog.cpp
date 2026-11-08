#include "PassageLog.h"

// Záznamy se číslují od 1. Záznam se seq = n leží v _buf[(n - 1) % CAPACITY].
// _head = seq posledního vloženého, _cursor[c] = seq posledního potvrzeného.

uint32_t PassageLog::push(const Passage &p) {
  std::lock_guard<std::mutex> lock(_mutex);
  Passage &slot = _buf[_head % CAPACITY];
  slot = p;
  slot.seq = ++_head;
  return slot.seq;
}

// Když čtenář zaostal o víc než CAPACITY záznamů, nejstarší už byly
// přepsány – posune se na nejstarší dostupný a ztrátu započítá.
void PassageLog::catchUp(Consumer c) {
  if (_cursor[c] < oldest()) {
    _dropped[c] += oldest() - _cursor[c];
    _cursor[c] = oldest();
  }
}

bool PassageLog::peek(Consumer c, Passage &out) {
  return peekBatch(c, &out, 1) == 1;
}

uint8_t PassageLog::peekBatch(Consumer c, Passage *out, uint8_t max) {
  std::lock_guard<std::mutex> lock(_mutex);
  catchUp(c);
  uint32_t avail = _head - _cursor[c];
  uint8_t n = avail < max ? (uint8_t)avail : max;
  for (uint8_t i = 0; i < n; i++) {
    out[i] = _buf[(_cursor[c] + i) % CAPACITY];
  }
  return n;
}

// Potvrzuje se podle seq, ne "o jeden dál" – kdyby mezi peek() a ack()
// fronta přetekla, kurzor se tak neposune na špatný záznam.
void PassageLog::ack(Consumer c, uint32_t seq) {
  std::lock_guard<std::mutex> lock(_mutex);
  if (seq > _cursor[c] && seq <= _head) _cursor[c] = seq;
}

uint32_t PassageLog::pending(Consumer c) const {
  std::lock_guard<std::mutex> lock(_mutex);
  uint32_t from = _cursor[c] < oldest() ? oldest() : _cursor[c];
  return _head - from;
}

uint32_t PassageLog::dropped(Consumer c) const {
  std::lock_guard<std::mutex> lock(_mutex);
  return _dropped[c];
}

uint32_t PassageLog::total() const {
  std::lock_guard<std::mutex> lock(_mutex);
  return _head;
}
