#pragma once

#include <Arduino.h>
#include "R200.h"
#include "Passage.h"

// Sleduje více štítků najednou a z jejich čtení skládá průchody.
//
// Každý štítek v poli antény má vlastní slot v tabulce. Slot prochází stavy:
//
//   FREE ──první čtení──> ACTIVE ──lostMs bez čtení──> LOCKED ──lockoutMs──> FREE
//                          │  (sbírá čtení,                │  (čtení se ignorují
//                          │   hledá max RSSI)             │   a prodlužují zámek)
//                          └── průchod dokončen ───────────┘
//                              -> callback onPassage()
//
// Zámek (LOCKED) brání tomu, aby se jeden průchod započítal víckrát –
// např. když závodník za cílem zůstane stát u antény. Každé čtení během
// zámku ho prodlouží, takže nový průchod vznikne až po lockoutMs ticha.
class PassageTracker {
public:
  static const uint8_t MAX_SLOTS = 32;  // max. štítků současně v poli + v zámku

  enum ReadResult {
    READ_NEW,         // první čtení – začal nový průchod
    READ_UPDATED,     // další čtení probíhajícího průchodu
    READ_LOCKED,      // štítek je v zámku po dokončeném průchodu – ignorováno
    READ_TABLE_FULL   // tabulka je plná – čtení ztraceno
  };

  typedef void (*PassageCallback)(const Passage &p);

  // lostMs    – po jaké době bez čtení je průchod dokončen
  // lockoutMs – jak dlouho po průchodu se štítek ignoruje
  PassageTracker(uint32_t lostMs, uint32_t lockoutMs);

  void onPassage(PassageCallback cb) { _callback = cb; }

  // Zpracuje jedno čtení štítku (volat z callbacku R200::onTag)
  ReadResult onRead(const R200::Tag &tag);

  // Dokončí průchody, které už lostMs nebyly čteny, a uvolní prošlé zámky.
  // Volat pravidelně v loop() s aktuálním millis().
  void update(uint32_t nowMs);

  uint8_t  activeCount() const;                         // štítky právě v poli
  uint32_t tableFullCount() const { return _tableFull; }  // ztracená čtení

private:
  enum SlotState : uint8_t { FREE, ACTIVE, LOCKED };

  struct Slot {
    SlotState state;
    uint8_t   epc[PASSAGE_EPC_MAX];
    uint8_t   epcLen;
    uint32_t  firstMs;
    uint32_t  lastMs;
    uint32_t  peakMs;
    uint32_t  lockUntilMs;
    int8_t    peakRssi;
    uint16_t  readCount;
  };

  int  findSlot(const uint8_t *epc, uint8_t len) const;
  int  allocSlot();
  void finish(Slot &s);

  Slot     _slots[MAX_SLOTS];
  uint32_t _lostMs;
  uint32_t _lockoutMs;
  uint32_t _tableFull = 0;
  PassageCallback _callback = nullptr;
};
