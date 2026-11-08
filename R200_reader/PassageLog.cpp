#include "PassageLog.h"

// Záznamy se číslují od 1. Záznam se seq = n leží v _buf[(n - 1) % CAPACITY].
// _head = seq posledního vloženého, _cursor[c] = seq posledního potvrzeného.

uint32_t PassageLog::push(const Passage &p) {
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
  return peekAt(c, 0, out);
}

bool PassageLog::peekAt(Consumer c, uint32_t index, Passage &out) {
  catchUp(c);
  if (index >= _head - _cursor[c]) return false;
  out = _buf[(_cursor[c] + index) % CAPACITY];
  return true;
}

// Potvrzuje se podle seq, ne "o jeden dál" – kdyby mezi peek() a ack()
// fronta přetekla, kurzor se tak neposune na špatný záznam.
void PassageLog::ack(Consumer c, uint32_t seq) {
  if (seq > _cursor[c] && seq <= _head) _cursor[c] = seq;
}

uint32_t PassageLog::pending(Consumer c) const {
  uint32_t from = _cursor[c] < oldest() ? oldest() : _cursor[c];
  return _head - from;
}
