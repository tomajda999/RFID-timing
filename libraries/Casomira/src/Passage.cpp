#include "Passage.h"
#include "R200.h"

const char PASSAGE_CSV_HEADER[] =
    "gate,session,seq,id,epc,time_ms,first_ms,last_ms,rssi_max,reads,sync";

// ID synchronizace jako text: 8 hex znaků, prázdné když brána není synchronizovaná
static void syncText(uint32_t syncId, char *out, size_t outLen) {
  if (syncId) snprintf(out, outLen, "%08lX", (unsigned long)syncId);
  else out[0] = '\0';
}

void passageIdText(const Passage &p, char *out, size_t outLen) {
  R200::epcIdToAscii(p.epc, p.epcLen, out, outLen);
  for (char *c = out; *c; c++) {
    if (*c == ',' || *c == '"' || *c == '\\') *c = '_';
  }
}

// snprintf vrací délku, kterou by text měl – když je >= velikosti
// bufferu, text se nevešel a byl by useknutý -> vrátíme 0 jako chybu.
static size_t checkLen(int n, size_t outLen) {
  return (n > 0 && (size_t)n < outLen) ? (size_t)n : 0;
}

size_t passageToCsv(const Passage &p, const char *gateId, uint32_t sessionId,
                    char *out, size_t outLen) {
  char id[PASSAGE_EPC_MAX + 1];
  char epc[2 * PASSAGE_EPC_MAX + 1];
  passageIdText(p, id, sizeof(id));
  R200::bytesToHex(p.epc, p.epcLen, epc, sizeof(epc));

  char sync[9];
  syncText(p.syncId, sync, sizeof(sync));

  int n = snprintf(out, outLen, "%s,%08lX,%lu,%s,%s,%lu,%lu,%lu,%d,%u,%s",
                   gateId, (unsigned long)sessionId, (unsigned long)p.seq,
                   id, epc,
                   (unsigned long)p.timeMs, (unsigned long)p.firstMs,
                   (unsigned long)p.lastMs, p.peakRssi, p.readCount, sync);
  return checkLen(n, outLen);
}

size_t passageToJson(const Passage &p, const char *gateId, uint32_t sessionId,
                     uint32_t sentMs, char *out, size_t outLen) {
  char id[PASSAGE_EPC_MAX + 1];
  char epc[2 * PASSAGE_EPC_MAX + 1];
  passageIdText(p, id, sizeof(id));
  R200::bytesToHex(p.epc, p.epcLen, epc, sizeof(epc));
  char sync[9];
  syncText(p.syncId, sync, sizeof(sync));

  int n = snprintf(out, outLen,
                   "{\"gate\":\"%s\",\"session\":\"%08lX\",\"seq\":%lu,"
                   "\"id\":\"%s\",\"epc\":\"%s\",\"time_ms\":%lu,"
                   "\"first_ms\":%lu,\"last_ms\":%lu,\"rssi_max\":%d,\"reads\":%u,"
                   "\"sent_ms\":%lu,\"sync\":\"%s\"}",
                   gateId, (unsigned long)sessionId, (unsigned long)p.seq,
                   id, epc,
                   (unsigned long)p.timeMs, (unsigned long)p.firstMs,
                   (unsigned long)p.lastMs, p.peakRssi, p.readCount,
                   (unsigned long)sentMs, sync);
  return checkLen(n, outLen);
}

bool isRunnerEpc(const uint8_t *epc, uint8_t len) {
  const uint8_t prefixLen = sizeof(RUNNER_ID_PREFIX) - 1;     // 3 ("UNI")
  const uint8_t idLen = R200::ID_LEN;                         // 6
  if (len < idLen) return false;

  const uint8_t *id = epc + (len - idLen);                    // posledních 6 bajtů
  if (memcmp(id, RUNNER_ID_PREFIX, prefixLen) != 0) return false;
  for (uint8_t i = prefixLen; i < idLen; i++) {
    if (id[i] < '0' || id[i] > '9') return false;
  }
  return true;
}

void formatTimeMs(uint32_t ms, char *out, size_t outLen) {
  snprintf(out, outLen, "%02lu:%02lu:%02lu.%03lu",
           (unsigned long)(ms / 3600000UL),
           (unsigned long)(ms / 60000UL % 60),
           (unsigned long)(ms / 1000UL % 60),
           (unsigned long)(ms % 1000));
}
