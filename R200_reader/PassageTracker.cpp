#include "PassageTracker.h"

PassageTracker::PassageTracker(uint32_t lostMs, uint32_t lockoutMs)
    : _lostMs(lostMs), _lockoutMs(lockoutMs) {
  for (uint8_t i = 0; i < MAX_SLOTS; i++) _slots[i].state = FREE;
}

// Najde slot (aktivní nebo v zámku) se stejným EPC, jinak -1
int PassageTracker::findSlot(const uint8_t *epc, uint8_t len) const {
  for (uint8_t i = 0; i < MAX_SLOTS; i++) {
    const Slot &s = _slots[i];
    if (s.state != FREE && s.epcLen == len && memcmp(s.epc, epc, len) == 0) {
      return i;
    }
  }
  return -1;
}

// Najde volný slot. Když žádný není, obětuje slot v zámku, kterému zámek
// vyprší nejdřív (horší by bylo zahodit čtení probíhajícího průchodu).
int PassageTracker::allocSlot() {
  int victim = -1;
  for (uint8_t i = 0; i < MAX_SLOTS; i++) {
    if (_slots[i].state == FREE) return i;
    if (_slots[i].state == LOCKED &&
        (victim < 0 ||
         (int32_t)(_slots[i].lockUntilMs - _slots[victim].lockUntilMs) < 0)) {
      victim = i;
    }
  }
  return victim;
}

PassageTracker::ReadResult PassageTracker::onRead(const R200::Tag &tag) {
  uint8_t len = min<uint8_t>(tag.epcLen, PASSAGE_EPC_MAX);
  int idx = findSlot(tag.epc, len);

  if (idx >= 0) {
    Slot &s = _slots[idx];

    if (s.state == LOCKED) {
      s.lockUntilMs = tag.timestampMs + _lockoutMs;  // stále u antény -> prodloužit
      return READ_LOCKED;
    }

    // ACTIVE – další čtení probíhajícího průchodu.
    // Při shodě RSSI zůstává první čtení s touto hodnotou.
    s.lastMs = tag.timestampMs;
    if (s.readCount < 0xFFFF) s.readCount++;
    if (tag.rssi > s.peakRssi) {
      s.peakRssi = tag.rssi;
      s.peakMs = tag.timestampMs;
    }
    return READ_UPDATED;
  }

  idx = allocSlot();
  if (idx < 0) {
    _tableFull++;
    return READ_TABLE_FULL;
  }

  Slot &s = _slots[idx];
  s.state = ACTIVE;
  memcpy(s.epc, tag.epc, len);
  s.epcLen = len;
  s.firstMs = s.lastMs = s.peakMs = tag.timestampMs;
  s.peakRssi = tag.rssi;
  s.readCount = 1;
  return READ_NEW;
}

// Průchod skončil – sestaví záznam, předá ho dál a zamkne slot
void PassageTracker::finish(Slot &s) {
  Passage p;
  p.seq = 0;  // přidělí PassageLog::push()
  memcpy(p.epc, s.epc, s.epcLen);
  p.epcLen = s.epcLen;
  p.timeMs = s.peakMs;
  p.firstMs = s.firstMs;
  p.lastMs = s.lastMs;
  p.peakRssi = s.peakRssi;
  p.readCount = s.readCount;

  s.state = LOCKED;
  s.lockUntilMs = s.lastMs + _lockoutMs;

  if (_callback) _callback(p);
}

void PassageTracker::update(uint32_t nowMs) {
  for (uint8_t i = 0; i < MAX_SLOTS; i++) {
    Slot &s = _slots[i];
    if (s.state == ACTIVE && nowMs - s.lastMs > _lostMs) {
      finish(s);
    } else if (s.state == LOCKED && (int32_t)(nowMs - s.lockUntilMs) >= 0) {
      s.state = FREE;
    }
  }
}

uint8_t PassageTracker::activeCount() const {
  uint8_t n = 0;
  for (uint8_t i = 0; i < MAX_SLOTS; i++) {
    if (_slots[i].state == ACTIVE) n++;
  }
  return n;
}
