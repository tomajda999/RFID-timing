#pragma once

#include <Arduino.h>
#include "R200.h"
#include "Passage.h"

// Sleduje více štítků najednou a z jejich čtení skládá průchody.
// Ochrana proti duplicitám: průchody stejného štítku, které od sebe dělí
// méně než windowMs, se sloučí do jednoho záznamu. Který z nich platí,
// určuje režim brány:
//
// KEEP_FIRST – CÍL: platí NEJSTARŠÍ průchod (první proběhnutí cílem).
//
//   FREE ─čtení─> ACTIVE ─lostMs ticha─> průchod ODESLÁN ─> LOCKED ─windowMs ticha─> FREE
//                                                           (další čtení se ignorují
//                                                            a zámek prodlužují)
//
// KEEP_LAST – START: platí NEJNOVĚJŠÍ průchod (poslední proběhnutí startem,
//   např. když se závodník před startem vrátí a projde bránou znovu).
//
//   FREE ─čtení─> ACTIVE ─lostMs ticha─> HELD ─windowMs ticha─> průchod ODESLÁN ─> FREE
//                   ^                     │
//                   └──── další čtení ────┘  (nový průchod; až skončí,
//                                            nahradí podržený)
//
//   Startovní průchod se tedy uloží/odešle až windowMs po posledním čtení.
//
// Čas průchodu je vždy čtení s nejsilnějším RSSI v rámci daného průchodu.
class PassageTracker {
public:
  static const uint8_t MAX_SLOTS = 32;  // max. štítků současně (v poli + v okně)

  enum Mode {
    KEEP_FIRST,   // cíl – platí nejstarší průchod
    KEEP_LAST     // start – platí nejnovější průchod
  };

  enum ReadResult {
    READ_NEW,         // první čtení – začal nový průchod
    READ_UPDATED,     // další čtení probíhajícího průchodu
    READ_REPEAT,      // KEEP_LAST: štítek je zpět v ochranném okně – nový průchod nahradí podržený
    READ_IGNORED,     // KEEP_FIRST: štítek je v ochranném okně – čtení ignorováno
    READ_TABLE_FULL   // tabulka je plná – čtení ztraceno
  };

  typedef void (*PassageCallback)(const Passage &p);

  PassageTracker() {}

  // mode     – KEEP_FIRST (cíl) / KEEP_LAST (start)
  // lostMs   – po jaké době bez čtení průchod skončil (štítek opustil pole)
  // windowMs – ochranné okno: průchody bližší než windowMs se sloučí
  void configure(Mode mode, uint32_t lostMs, uint32_t windowMs);

  void onPassage(PassageCallback cb) { _callback = cb; }

  // Zpracuje jedno čtení štítku (volat z callbacku R200::onTag)
  ReadResult onRead(const R200::Tag &tag);

  // Ukončí průchody, odešle hotové záznamy a uvolní sloty.
  // Volat pravidelně v loop() s aktuálním millis().
  void update(uint32_t nowMs);

  Mode     mode() const { return _mode; }
  uint32_t windowMs() const { return _windowMs; }
  uint8_t  activeCount() const;                           // štítky právě v poli
  uint8_t  heldCount() const;                             // KEEP_LAST: čekající průchody
  uint32_t tableFullCount() const { return _tableFull; }  // ztracená čtení

private:
  enum SlotState : uint8_t { FREE, ACTIVE, LOCKED, HELD };

  // jeden průchod polem antény
  struct Run {
    uint32_t firstMs;
    uint32_t lastMs;
    uint32_t peakMs;
    int8_t   peakRssi;
    uint16_t readCount;
  };

  struct Slot {
    SlotState state;
    uint8_t   epc[PASSAGE_EPC_MAX];
    uint8_t   epcLen;
    Run       cur;      // probíhající (ACTIVE) nebo poslední průchod
    Run       held;     // KEEP_LAST: podržený průchod čekající na konec okna
    bool      hasHeld;
    uint32_t  untilMs;  // konec ochranného okna (LOCKED / HELD)
  };

  static void startRun(Run &r, const R200::Tag &tag);
  int  findSlot(const uint8_t *epc, uint8_t len) const;
  int  allocSlot();
  void emit(const Slot &s, const Run &r);

  Slot     _slots[MAX_SLOTS] = {};
  Mode     _mode = KEEP_FIRST;
  uint32_t _lostMs = 1000;
  uint32_t _windowMs = 30000;
  uint32_t _tableFull = 0;
  PassageCallback _callback = nullptr;
};
