// =============================================================================
// flashlog.cpp  -  Log circular na flash interna
// =============================================================================
#include "flashlog.h"

#include <esp_partition.h>
#include <stdlib.h>
#include <string.h>

#include "eventlog.h"
#include "timeutil.h"

static const uint32_t SECTOR_SIZE = 4096;                 // unidade minima de apagamento
static const uint32_t HDR_SIZE = 16;                      // cabecalho de cada setor
static const uint32_t REC_SIZE = sizeof(LogRecord);       // 212 (v0.13.0)
static const uint32_t REC_PER_SECTOR = (SECTOR_SIZE - HDR_SIZE) / REC_SIZE;  // 19
// v0.13.0: o registro mudou de 180 para 212 bytes, entao o layout dos setores mudou.
// Magic novo = setores do layout antigo ("LOG2") sao ignorados e o log recomeca do 1.
static const uint32_t MAGIC = 0x4C4F4733UL;               // "LOG3"
static const uint32_t RAM_CAPACITY = 120;                 // anel de emergencia em RAM

// Cabecalho de setor: "firstSeq" e o numero do primeiro registro desse setor.
// Os setores do anel sao usados em ordem, entao o setor seguinte comeca em
// firstSeq + REC_PER_SECTOR: da para achar o setor de qualquer registro por conta.
struct SectorHeader {
  uint32_t magic;
  uint32_t firstSeq;
  uint32_t reserved;
  uint32_t crc;  // CRC32 dos 12 bytes anteriores
};
static_assert(sizeof(SectorHeader) == HDR_SIZE, "cabecalho deve ter 16 bytes");

static SemaphoreHandle_t mtx = nullptr;
struct LogLock {
  LogLock() { xSemaphoreTake(mtx, portMAX_DELAY); }
  ~LogLock() { xSemaphoreGive(mtx); }
};

static const esp_partition_t *part = nullptr;
static uint32_t numSectors = 0;
static uint32_t *firstSeqOf = nullptr;  // por setor: firstSeq, ou 0 = setor invalido/livre
static uint32_t curSector = 0;          // setor onde se grava agora
static uint32_t curSlot = 0;            // proximo espaco livre dentro dele
static uint32_t newestSeq = 0;          // ultimo registro gravado (0 = vazio)
static uint32_t oldestSeq = 0;          // primeiro registro ainda existente
static bool ramMode = false;
static LogRecord *ramBuf = nullptr;
static uint32_t statAppended = 0, statErased = 0, statTorn = 0;

// -----------------------------------------------------------------------------
// CRC32 (polinomio padrao 0xEDB88320). Lento, mas so roda sobre 180 bytes.
// -----------------------------------------------------------------------------
static uint32_t crc32buf(const void *data, size_t n) {
  const uint8_t *d = (const uint8_t *)data;
  uint32_t c = 0xFFFFFFFFu;
  for (size_t i = 0; i < n; i++) {
    c ^= d[i];
    for (int k = 0; k < 8; k++) c = (c & 1) ? (c >> 1) ^ 0xEDB88320u : (c >> 1);
  }
  return ~c;
}

static bool flashRead(uint32_t off, void *dst, size_t n) {
  return esp_partition_read(part, off, dst, n) == ESP_OK;
}
static bool flashWrite(uint32_t off, const void *src, size_t n) {
  return esp_partition_write(part, off, src, n) == ESP_OK;
}

static bool recordOk(const LogRecord &r, uint32_t expectedSeq) {
  return r.seq == expectedSeq && r.crc == crc32buf(&r, offsetof(LogRecord, crc));
}

static bool isErased(const void *p, size_t n) {
  const uint8_t *b = (const uint8_t *)p;
  for (size_t i = 0; i < n; i++) if (b[i] != 0xFF) return false;
  return true;
}

static bool readHeader(uint32_t sector, SectorHeader &h) {
  if (!flashRead(sector * SECTOR_SIZE, &h, sizeof(h))) return false;
  if (h.magic != MAGIC) return false;
  if (h.crc != crc32buf(&h, 12)) return false;
  return h.firstSeq >= 1;
}

static bool writeHeader(uint32_t sector, uint32_t firstSeq) {
  SectorHeader h;
  h.magic = MAGIC;
  h.firstSeq = firstSeq;
  h.reserved = 0;
  h.crc = crc32buf(&h, 12);
  return flashWrite(sector * SECTOR_SIZE, &h, sizeof(h));
}

static void recomputeOldest() {
  oldestSeq = 0;
  for (uint32_t s = 0; s < numSectors; s++) {
    uint32_t v = firstSeqOf[s];
    if (v != 0 && (oldestSeq == 0 || v < oldestSeq)) oldestSeq = v;
  }
}

// Comeca um log novo: apaga so o setor 0 (os demais ficam invalidos ate serem usados).
static bool formatFresh() {
  memset(firstSeqOf, 0, numSectors * sizeof(uint32_t));
  curSector = 0;
  curSlot = 0;
  newestSeq = 0;
  if (esp_partition_erase_range(part, 0, SECTOR_SIZE) != ESP_OK) return false;
  if (!writeHeader(0, 1)) return false;
  firstSeqOf[0] = 1;
  recomputeOldest();
  return true;
}

// Passa para o proximo setor do anel, apagando-o (os registros mais antigos
// que estavam la sao descartados: e o "sobrescrever o mais antigo").
static bool advanceSector() {
  uint32_t next = (curSector + 1) % numSectors;
  uint32_t nextFirst = firstSeqOf[curSector] + REC_PER_SECTOR;
  firstSeqOf[next] = 0;  // enquanto apaga, o setor nao vale
  if (esp_partition_erase_range(part, next * SECTOR_SIZE, SECTOR_SIZE) != ESP_OK) return false;
  if (!writeHeader(next, nextFirst)) return false;
  firstSeqOf[next] = nextFirst;
  curSector = next;
  curSlot = 0;
  statErased++;
  recomputeOldest();
  return true;
}

// Le o estado gravado na flash (apos reinicio ou queda de energia).
static bool scanFlash() {
  uint32_t bestSeq = 0;
  int32_t best = -1;
  for (uint32_t s = 0; s < numSectors; s++) {
    SectorHeader h;
    if (readHeader(s, h)) {
      firstSeqOf[s] = h.firstSeq;
      if (h.firstSeq > bestSeq) { bestSeq = h.firstSeq; best = (int32_t)s; }
    } else {
      firstSeqOf[s] = 0;
    }
  }
  if (best < 0) return formatFresh();  // particao nova ou so lixo

  curSector = (uint32_t)best;
  curSlot = REC_PER_SECTOR;  // se nao achar espaco livre, o setor esta cheio
  uint32_t lastValid = 0;
  statTorn = 0;
  for (uint32_t slot = 0; slot < REC_PER_SECTOR; slot++) {
    LogRecord r;
    if (!flashRead(curSector * SECTOR_SIZE + HDR_SIZE + slot * REC_SIZE, &r, REC_SIZE)) continue;
    if (isErased(&r, REC_SIZE)) { curSlot = slot; break; }     // primeiro espaco livre
    if (recordOk(r, bestSeq + slot)) lastValid = r.seq;
    else statTorn++;                                          // gravacao interrompida
  }
  // Se o setor atual ainda nao tem registro valido, o ultimo gravado e o do
  // setor anterior (firstSeq - 1).
  newestSeq = lastValid ? lastValid : (bestSeq > 1 ? bestSeq - 1 : 0);
  recomputeOldest();
  return true;
}

bool logInit() {
  mtx = xSemaphoreCreateMutex();
  part = esp_partition_find_first(ESP_PARTITION_TYPE_DATA, ESP_PARTITION_SUBTYPE_DATA_SPIFFS, nullptr);
  if (part != nullptr && part->size / SECTOR_SIZE >= EVENT_RESERVED_SECTORS + 8) {
    numSectors = part->size / SECTOR_SIZE - EVENT_RESERVED_SECTORS;  // o fim da particao e do log de eventos
    firstSeqOf = (uint32_t *)calloc(numSectors, sizeof(uint32_t));
  }
  if (firstSeqOf == nullptr) {
    // Plano B: anel pequeno em RAM, para o envio a nuvem continuar funcionando.
    ramMode = true;
    ramBuf = (LogRecord *)calloc(RAM_CAPACITY, sizeof(LogRecord));
    newestSeq = 0;
    oldestSeq = 1;
    Serial.println("[log] AVISO: particao de dados nao encontrada; usando anel em RAM (nao persiste)");
    return false;
  }

  LogLock lock;
  bool ok = scanFlash();
  Serial.printf("[log] flash: particao '%s' %u KB, %u setores, capacidade %u registros\n",
                part->label, (unsigned)(part->size / 1024), (unsigned)numSectors,
                (unsigned)(numSectors * REC_PER_SECTOR));
  Serial.printf("[log] estado: registros %u..%u, ilegiveis no boot: %u\n",
                (unsigned)(newestSeq ? oldestSeq : 0), (unsigned)newestSeq, (unsigned)statTorn);
  return ok;
}

bool logAppend(const InverterReading &r, uint32_t epoch) {
  LogRecord rec;
  memset(&rec, 0, sizeof(rec));
  inverterToValues(r, rec.v);
  rec.epoch = epoch;

  LogLock lock;
  statAppended++;

  if (ramMode) {
    if (ramBuf == nullptr) return false;
    rec.seq = newestSeq + 1;
    rec.crc = crc32buf(&rec, offsetof(LogRecord, crc));
    ramBuf[rec.seq % RAM_CAPACITY] = rec;
    newestSeq = rec.seq;
    oldestSeq = rec.seq > RAM_CAPACITY ? rec.seq - RAM_CAPACITY + 1 : 1;
    return true;
  }

  if (curSlot >= REC_PER_SECTOR) {
    if (!advanceSector()) return false;
  }
  rec.seq = firstSeqOf[curSector] + curSlot;
  rec.crc = crc32buf(&rec, offsetof(LogRecord, crc));
  uint32_t off = curSector * SECTOR_SIZE + HDR_SIZE + curSlot * REC_SIZE;
  bool ok = flashWrite(off, &rec, REC_SIZE);
  curSlot++;  // mesmo se falhou: nao reutiliza um espaco possivelmente meio gravado
  if (!ok) return false;
  newestSeq = rec.seq;
  return true;
}

LogReadResult logRead(uint32_t seq, LogRecord &out) {
  LogLock lock;
  if (newestSeq == 0 || seq > newestSeq) return LogReadResult::NOT_YET;

  if (ramMode) {
    if (ramBuf == nullptr || seq < oldestSeq) return LogReadResult::GONE;
    out = ramBuf[seq % RAM_CAPACITY];
    return recordOk(out, seq) ? LogReadResult::OK : LogReadResult::BAD;
  }

  if (seq < oldestSeq) return LogReadResult::GONE;

  // Localiza o setor por conta (os setores sao consecutivos no anel).
  uint32_t curFirst = firstSeqOf[curSector];
  uint32_t sector = curSector;
  if (seq < curFirst) {
    uint32_t back = (curFirst - seq + REC_PER_SECTOR - 1) / REC_PER_SECTOR;
    sector = (curSector + numSectors - (back % numSectors)) % numSectors;
  }
  uint32_t f = firstSeqOf[sector];
  if (f == 0 || seq < f || seq >= f + REC_PER_SECTOR) {
    // Buraco no anel (setor invalido por falha de energia): busca linear.
    sector = numSectors;
    for (uint32_t s = 0; s < numSectors; s++) {
      if (firstSeqOf[s] != 0 && seq >= firstSeqOf[s] && seq < firstSeqOf[s] + REC_PER_SECTOR) {
        sector = s;
        break;
      }
    }
    if (sector == numSectors) return LogReadResult::BAD;
    f = firstSeqOf[sector];
  }
  uint32_t slot = seq - f;
  if (sector == curSector && slot >= curSlot) return LogReadResult::NOT_YET;
  if (!flashRead(sector * SECTOR_SIZE + HDR_SIZE + slot * REC_SIZE, &out, REC_SIZE)) return LogReadResult::BAD;
  return recordOk(out, seq) ? LogReadResult::OK : LogReadResult::BAD;
}

uint32_t logOldestSeq() {
  LogLock lock;
  return newestSeq ? oldestSeq : 0;
}

uint32_t logNewestSeq() {
  LogLock lock;
  return newestSeq;
}

uint32_t logFindSeqFromEpoch(uint32_t epoch) {
  uint32_t oldest = logOldestSeq();
  uint32_t newest = logNewestSeq();
  if (oldest == 0) return 0;
  LogRecord r;

  // 1) Salta de setor em setor ate achar um com hora >= epoch.
  uint32_t prevGood = oldest;
  for (uint32_t seq = oldest; seq <= newest; seq += REC_PER_SECTOR) {
    bool got = false;
    for (uint32_t k = 0; k < REC_PER_SECTOR && seq + k <= newest; k++) {
      if (logRead(seq + k, r) == LogReadResult::OK) { got = true; break; }
    }
    if (!got) continue;
    if (r.epoch >= epoch) break;
    prevGood = seq;
  }
  // 2) Varre registro a registro a partir do setor anterior.
  for (uint32_t s = prevGood; s <= newest; s++) {
    if (logRead(s, r) == LogReadResult::OK && r.epoch >= epoch) return s;
  }
  return 0;
}

bool logEraseAll() {
  LogLock lock;
  if (ramMode) {
    newestSeq = 0;
    oldestSeq = 1;
    return true;
  }
  // Invalida o cabecalho de cada setor gravando zeros por cima (a flash deixa
  // levar bits de 1 para 0 sem apagar). E instantaneo; o apagamento fisico
  // acontece quando o setor for reutilizado.
  uint8_t zeros[HDR_SIZE];
  memset(zeros, 0, sizeof(zeros));
  for (uint32_t s = 0; s < numSectors; s++) {
    firstSeqOf[s] = 0;
    flashWrite(s * SECTOR_SIZE, zeros, sizeof(zeros));
  }
  return formatFresh();
}

LogStats logGetStats() {
  LogStats st = {};
  {
    LogLock lock;
    st.persistent = !ramMode;
    st.partitionSize = part ? part->size : 0;
    st.sectors = ramMode ? 0 : numSectors;
    st.capacity = ramMode ? RAM_CAPACITY : numSectors * REC_PER_SECTOR;
    st.newestSeq = newestSeq;
    st.oldestSeq = newestSeq ? oldestSeq : 0;
    st.appended = statAppended;
    st.erasedSectors = statErased;
    st.torn = statTorn;
  }
  LogRecord r;
  if (st.oldestSeq) {
    for (uint32_t s = st.oldestSeq; s <= st.newestSeq && s < st.oldestSeq + 64; s++)
      if (logRead(s, r) == LogReadResult::OK) { st.oldestEpoch = r.epoch; break; }
    for (uint32_t s = st.newestSeq; s >= st.oldestSeq && s + 64 > st.newestSeq; s--) {
      if (logRead(s, r) == LogReadResult::OK) { st.newestEpoch = r.epoch; break; }
      if (s == 0) break;
    }
  }
  return st;
}

String logRecordToCsv(const LogRecord &r) {
  String s((unsigned long)r.seq);
  s += ",";
  s += timeFormatLocal(r.epoch);
  for (int i = 0; i < INVERTER_FIELD_COUNT; i++) {
    char b[24];
    snprintf(b, sizeof(b), ",%.2f", r.v[i]);
    s += b;
  }
  return s;
}
