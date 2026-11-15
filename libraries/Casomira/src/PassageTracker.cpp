#include "PassageTracker.h"

void PassageTracker::configure(Mode mode, uint32_t lostMs, uint32_t windowMs) {
  _mode = mode;
  _lostMs = lostMs;
  _windowMs = windowMs;
}

// Najde slot (v jakémkoli stavu kromě FREE) se stejným EPC, jinak -1
int PassageTracker::findSlot(const uint8_t *epc, uint8_t len) const {
  for (uint8_t i = 0; i < MAX_SLOTS; i++) {
    const Slot &s = _slots[i];
    if (s.state != FREE && s.epcLen == len && memcmp(s.epc, epc, len) == 0) {
      return i;
    }
  }
  return -1;
}

// Najde volný slot. Když žádný není, uvolní slot, kterému ochranné okno
// skončí nejdřív: přednostně LOCKED (průchod už je uložený, jen hrozí
// duplicita), jinak HELD – jeho podržený průchod se před uvolněním odešle,
// aby se neztratil. Probíhající průchody (ACTIVE) se nikdy neruší.
int PassageTracker::allocSlot() {
  int locked = -1, held = -1;
  for (uint8_t i = 0; i < MAX_SLOTS; i++) {
    const Slot &s = _slots[i];
    if (s.state == FREE) return i;
    if (s.state == LOCKED &&
        (locked < 0 || (int32_t)(s.untilMs - _slots[locked].untilMs) < 0)) locked = i;
    if (s.state == HELD &&
        (held < 0 || (int32_t)(s.untilMs - _slots[held].untilMs) < 0)) held = i;
  }
  if (locked >= 0) return locked;
  if (held >= 0) {
    emit(_slots[held], _slots[held].held);  // předčasně, ale bez ztráty
    return held;
  }
  return -1;
}

void PassageTracker::startRun(Run &r, const R200::Tag &tag) {
  r.firstMs = r.lastMs = r.peakMs = tag.timestampMs;
  r.peakRssi = tag.rssi;
  r.readCount = 1;
}

PassageTracker::ReadResult PassageTracker::onRead(const R200::Tag &tag) {
  uint8_t len = min<uint8_t>(tag.epcLen, PASSAGE_EPC_MAX);
  int idx = findSlot(tag.epc, len);

  if (idx >= 0) {
    Slot &s = _slots[idx];
    switch (s.state) {
      case ACTIVE:
        // další čtení probíhajícího průchodu; při shodě RSSI platí první čtení
        s.cur.lastMs = tag.timestampMs;
        if (s.cur.readCount < 0xFFFF) s.cur.readCount++;
        if (tag.rssi > s.cur.peakRssi) {
          s.cur.peakRssi = tag.rssi;
          s.cur.peakMs = tag.timestampMs;
        }
        return READ_UPDATED;

      case LOCKED:
        // cíl: průchod už je uložený, štítek je stále u antény -> prodloužit zámek
        s.untilMs = tag.timestampMs + _windowMs;
        return READ_IGNORED;

      case HELD:
        // start: štítek se vrátil do pole v ochranném okně -> nový průchod,
        // podržený zůstává, dokud nový neskončí (pak ho nahradí)
        s.state = ACTIVE;
        startRun(s.cur, tag);
        return READ_REPEAT;

      default:
        break;
    }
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
  s.hasHeld = false;
  startRun(s.cur, tag);
  return READ_NEW;
}

// Sestaví záznam průchodu a předá ho dál (callback onPassage)
void PassageTracker::emit(const Slot &s, const Run &r) {
  Passage p;
  p.seq = 0;  // přidělí PassageLog::push()
  memcpy(p.epc, s.epc, s.epcLen);
  p.epcLen = s.epcLen;
  p.timeMs = r.peakMs;
  p.firstMs = r.firstMs;
  p.lastMs = r.lastMs;
  p.peakRssi = r.peakRssi;
  p.readCount = r.readCount;
  p.syncId = 0;  // časy jsou místní; na společný čas je převede GateApp
  if (_callback) _callback(p);
}

void PassageTracker::update(uint32_t nowMs) {
  for (uint8_t i = 0; i < MAX_SLOTS; i++) {
    Slot &s = _slots[i];

    if (s.state == ACTIVE && nowMs - s.cur.lastMs > _lostMs) {
      // průchod skončil – štítek opustil pole antény
      if (_mode == KEEP_FIRST) {
        emit(s, s.cur);              // cíl: první průchod se ukládá hned
        s.state = LOCKED;
      } else {
        s.held = s.cur;              // start: podržet (případně nahradit starší)
        s.hasHeld = true;
        s.state = HELD;
      }
      s.untilMs = s.cur.lastMs + _windowMs;

    } else if (s.state == LOCKED && (int32_t)(nowMs - s.untilMs) >= 0) {
      s.state = FREE;

    } else if (s.state == HELD && (int32_t)(nowMs - s.untilMs) >= 0) {
      emit(s, s.held);               // start: okno uplynulo, platí nejnovější průchod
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

uint8_t PassageTracker::heldCount() const {
  uint8_t n = 0;
  for (uint8_t i = 0; i < MAX_SLOTS; i++) {
    if (_slots[i].state == HELD || (_slots[i].state == ACTIVE && _slots[i].hasHeld)) n++;
  }
  return n;
}
