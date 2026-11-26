#pragma once

#include <Arduino.h>
#include <mutex>
#include "Passage.h"

// Fronta dokončených průchodů v RAM (kruhový buffer) s nezávislými
// "čtenáři" – zápis do flash, webový server a LCD displej.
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
//
// Fronta je bezpečná pro více úloh (FreeRTOS tasků): do fronty zapisuje
// loop() a odesílání na server běží v samostatné úloze. Každá metoda
// drží zámek (mutex) jen po dobu kopírování záznamu, tj. mikrosekundy.
// peek() proto vrací KOPII záznamu – s ní se pak dá pracovat bez zámku.
class PassageLog {
public:
  enum Consumer : uint8_t { FLASH = 0, SERVER = 1, SCREEN = 2, CONSUMER_COUNT = 3 };

  static const uint16_t CAPACITY = 256;  // počet záznamů v RAM (~14 kB)

  // Přidá průchod, přidělí mu pořadové číslo seq (od 1) a vrátí ho
  uint32_t push(const Passage &p);

  // Vrátí nejstarší záznam, který čtenář ještě nepotvrdil. false = nic není
  bool peek(Consumer c, Passage &out);

  // Zkopíruje až max nejstarších nepotvrzených záznamů do out[] (jedním
  // zamčením – dávka je vždy souvislá) a vrátí jejich počet. Pro odesílání
  // dávek; ack(seq posledního záznamu) pak potvrdí celou dávku najednou.
  uint8_t peekBatch(Consumer c, Passage *out, uint8_t max);

  // Potvrdí, že záznam se zadaným seq (z peek()) byl úspěšně zpracován
  void ack(Consumer c, uint32_t seq);

  uint32_t pending(Consumer c) const;   // čeká na zpracování
  uint32_t dropped(Consumer c) const;   // ztraceno přetečením
  uint32_t total() const;               // celkem průchodů

private:
  // volají se jen se zamčeným _mutex
  uint32_t oldest() const { return _head > CAPACITY ? _head - CAPACITY : 0; }
  void     catchUp(Consumer c);

  mutable std::mutex _mutex;

  Passage  _buf[CAPACITY];
  uint32_t _head = 0;                        // počet vložených záznamů
  uint32_t _cursor[CONSUMER_COUNT] = {0};    // počet zpracovaných záznamů
  uint32_t _dropped[CONSUMER_COUNT] = {0};
};
