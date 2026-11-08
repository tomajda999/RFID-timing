#pragma once

#include <Arduino.h>
#include "Passage.h"

// Fronta dokončených průchodů v RAM (kruhový buffer) s nezávislými
// "čtenáři" – jeden pro zápis do flash, druhý pro webový server.
//
//            push()                      peek()/ack()
//   Tracker ───────> [ … | 41 | 42 | 43 ] ───────> flash     (kurzor u 43)
//                                         ───────> server    (kurzor u 41)
//
// Každý čtenář má vlastní kurzor. Záznam si přečte přes peek(), zpracuje
// ho (zapíše do flash / odešle) a teprve když se to povede, zavolá ack(seq).
// Když zápis nebo odeslání selže, ack() se nezavolá a záznam zůstane
// ve frontě pro další pokus. Výpadek Wi-Fi tak nezdrží zápis do flash.
//
// Když se fronta zaplní, nejstarší záznam se přepíše. Čtenář, který ho
// ještě nezpracoval, o něj přijde – počítá se v dropped(). Proto se do
// flash zapisuje průběžně: pak je i po přetečení vše aspoň ve flash
// a na server se to dá dohrát odtud.
class PassageLog {
public:
  enum Consumer : uint8_t { FLASH = 0, SERVER = 1, CONSUMER_COUNT = 2 };

  static const uint16_t CAPACITY = 256;  // počet záznamů v RAM (~14 kB)

  // Přidá průchod, přidělí mu pořadové číslo seq (od 1) a vrátí ho
  uint32_t push(const Passage &p);

  // Vrátí nejstarší záznam, který čtenář ještě nepotvrdil. false = nic není
  bool peek(Consumer c, Passage &out);

  // Vrátí index-tý nepotvrzený záznam (0 = nejstarší) – pro odesílání dávek.
  // ack(seq posledního záznamu dávky) pak potvrdí celou dávku najednou.
  bool peekAt(Consumer c, uint32_t index, Passage &out);

  // Potvrdí, že záznam se zadaným seq (z peek()) byl úspěšně zpracován
  void ack(Consumer c, uint32_t seq);

  uint32_t pending(Consumer c) const;                    // čeká na zpracování
  uint32_t dropped(Consumer c) const { return _dropped[c]; }  // ztraceno přetečením
  uint32_t total() const { return _head; }               // celkem průchodů

private:
  uint32_t oldest() const { return _head > CAPACITY ? _head - CAPACITY : 0; }
  void     catchUp(Consumer c);

  Passage  _buf[CAPACITY];
  uint32_t _head = 0;                        // počet vložených záznamů
  uint32_t _cursor[CONSUMER_COUNT] = {0};    // počet zpracovaných záznamů
  uint32_t _dropped[CONSUMER_COUNT] = {0};
};
