// =============================================================================
// eventlog.cpp  -  Registro permanente de eventos (2 aneis na flash interna)
// =============================================================================
#include "eventlog.h"

#include <esp_partition.h>
#include <esp_system.h>
#include <freertos/queue.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "flashlog.h"
#include "timeutil.h"

#ifndef FW_VERSION
#define FW_VERSION "0.0.0"
#endif

static const uint32_t SECTOR_SIZE = 4096;
static const uint32_t HDR_SIZE = 16;
static const uint32_t REC_SIZE = sizeof(EventRecord);                       // 64
static const uint32_t REC_PER_SECTOR = (SECTOR_SIZE - HDR_SIZE) / REC_SIZE;  // 63
static const uint32_t MAGIC = 0x45565431UL;                                 // "EVT1"
static const time_t VALID_TIME_MIN = 1700000000;
static const uint32_t QUEUE_LEN = 24;

struct SectorHeader {
  uint32_t magic;
  uint32_t firstSeq;
  uint32_t ringId;   // 0 = critico, 1 = geral (evita confundir aneis se o layout mudar)
  uint32_t crc;      // CRC32 dos 12 bytes anteriores
};
static_assert(sizeof(SectorHeader) == HDR_SIZE, "cabecalho deve ter 16 bytes");

struct Ring {
  uint32_t id;
  uint32_t firstSector;    // indice absoluto do 1o setor do anel na particao
  uint32_t count;          // setores do anel
  uint32_t *firstSeqOf;    // por setor (relativo ao anel): firstSeq ou 0 = invalido
  uint32_t curSector;      // relativo
  uint32_t curSlot;
  uint32_t newest;         // 0 = vazio
  uint32_t oldest;
};

static Ring rings[2];
static const esp_partition_t *part = nullptr;
static SemaphoreHandle_t mtx = nullptr;
static QueueHandle_t queue = nullptr;
static volatile bool writerBusy = false;
static volatile uint32_t droppedCount = 0;
static uint32_t erasedSectors = 0;
static bool enabled = false;
static uint32_t lastDataEpochAtBoot = 0;

struct EvLock {
  EvLock() { xSemaphoreTake(mtx, portMAX_DELAY); }
  ~EvLock() { xSemaphoreGive(mtx); }
};

static uint32_t crc32buf(const void *data, size_t n) {
  const uint8_t *d = (const uint8_t *)data;
  uint32_t c = 0xFFFFFFFFu;
  for (size_t i = 0; i < n; i++) {
    c ^= d[i];
    for (int k = 0; k < 8; k++) c = (c & 1) ? (c >> 1) ^ 0xEDB88320u : (c >> 1);
  }
  return ~c;
}

static bool flashRead(uint32_t off, void *dst, size_t n) { return esp_partition_read(part, off, dst, n) == ESP_OK; }
static bool flashWrite(uint32_t off, const void *src, size_t n) { return esp_partition_write(part, off, src, n) == ESP_OK; }
static uint32_t absOff(const Ring &r, uint32_t relSector) { return (r.firstSector + relSector) * SECTOR_SIZE; }

static bool isErased(const void *p, size_t n) {
  const uint8_t *b = (const uint8_t *)p;
  for (size_t i = 0; i < n; i++) if (b[i] != 0xFF) return false;
  return true;
}

static bool recordOk(const EventRecord &e, uint32_t expectedSeq) {
  return e.seq == expectedSeq && e.crc == crc32buf(&e, offsetof(EventRecord, crc));
}

static bool readHeader(const Ring &r, uint32_t rel, SectorHeader &h) {
  if (!flashRead(absOff(r, rel), &h, sizeof(h))) return false;
  if (h.magic != MAGIC || h.ringId != r.id) return false;
  if (h.crc != crc32buf(&h, 12)) return false;
  return h.firstSeq >= 1;
}

static bool writeHeader(const Ring &r, uint32_t rel, uint32_t firstSeq) {
  SectorHeader h;
  h.magic = MAGIC;
  h.firstSeq = firstSeq;
  h.ringId = r.id;
  h.crc = crc32buf(&h, 12);
  return flashWrite(absOff(r, rel), &h, sizeof(h));
}

static void recomputeOldest(Ring &r) {
  r.oldest = 0;
  for (uint32_t s = 0; s < r.count; s++) {
    uint32_t v = r.firstSeqOf[s];
    if (v != 0 && (r.oldest == 0 || v < r.oldest)) r.oldest = v;
  }
}

static bool formatRing(Ring &r) {
  memset(r.firstSeqOf, 0, r.count * sizeof(uint32_t));
  r.curSector = 0;
  r.curSlot = 0;
  r.newest = 0;
  if (esp_partition_erase_range(part, absOff(r, 0), SECTOR_SIZE) != ESP_OK) return false;
  if (!writeHeader(r, 0, 1)) return false;
  r.firstSeqOf[0] = 1;
  recomputeOldest(r);
  return true;
}

static bool advanceRing(Ring &r) {
  uint32_t next = (r.curSector + 1) % r.count;
  uint32_t nextFirst = r.firstSeqOf[r.curSector] + REC_PER_SECTOR;
  r.firstSeqOf[next] = 0;
  if (esp_partition_erase_range(part, absOff(r, next), SECTOR_SIZE) != ESP_OK) return false;
  if (!writeHeader(r, next, nextFirst)) return false;
  r.firstSeqOf[next] = nextFirst;
  r.curSector = next;
  r.curSlot = 0;
  erasedSectors++;
  recomputeOldest(r);
  return true;
}

static bool scanRing(Ring &r) {
  uint32_t bestSeq = 0;
  int32_t best = -1;
  for (uint32_t s = 0; s < r.count; s++) {
    SectorHeader h;
    if (readHeader(r, s, h)) {
      r.firstSeqOf[s] = h.firstSeq;
      if (h.firstSeq > bestSeq) { bestSeq = h.firstSeq; best = (int32_t)s; }
    } else {
      r.firstSeqOf[s] = 0;
    }
  }
  if (best < 0) return formatRing(r);

  r.curSector = (uint32_t)best;
  r.curSlot = REC_PER_SECTOR;
  uint32_t lastValid = 0;
  for (uint32_t slot = 0; slot < REC_PER_SECTOR; slot++) {
    EventRecord e;
    if (!flashRead(absOff(r, r.curSector) + HDR_SIZE + slot * REC_SIZE, &e, REC_SIZE)) continue;
    if (isErased(&e, REC_SIZE)) { r.curSlot = slot; break; }
    if (recordOk(e, bestSeq + slot)) lastValid = e.seq;
  }
  r.newest = lastValid ? lastValid : (bestSeq > 1 ? bestSeq - 1 : 0);
  recomputeOldest(r);
  return true;
}

bool eventlogWriteDirect(const EventRecord &in) {
  if (!enabled) return false;
  Ring &r = rings[in.critical ? 0 : 1];
  EventRecord e = in;
  EvLock lock;
  if (r.curSlot >= REC_PER_SECTOR) {
    if (!advanceRing(r)) return false;
  }
  e.seq = r.firstSeqOf[r.curSector] + r.curSlot;
  e.crc = crc32buf(&e, offsetof(EventRecord, crc));
  uint32_t off = absOff(r, r.curSector) + HDR_SIZE + r.curSlot * REC_SIZE;
  bool ok = flashWrite(off, &e, REC_SIZE);
  r.curSlot++;  // mesmo se falhou: nao reutiliza um espaco possivelmente meio gravado
  if (!ok) return false;
  r.newest = e.seq;
  return true;
}

static void writerTask(void *) {
  EventRecord e;
  for (;;) {
    if (xQueueReceive(queue, &e, portMAX_DELAY) == pdTRUE) {
      writerBusy = true;
      eventlogWriteDirect(e);
      writerBusy = false;
    }
  }
}

bool eventlogInit() {
  mtx = xSemaphoreCreateMutex();
  part = esp_partition_find_first(ESP_PARTITION_TYPE_DATA, ESP_PARTITION_SUBTYPE_DATA_SPIFFS, nullptr);
  if (part == nullptr) {
    Serial.println("[evt] particao de dados nao encontrada: eventos desativados");
    return false;
  }
  uint32_t total = part->size / SECTOR_SIZE;
  if (total < EVENT_RESERVED_SECTORS + 8) {
    Serial.println("[evt] particao pequena demais: eventos desativados");
    return false;
  }
  uint32_t base = total - EVENT_RESERVED_SECTORS;  // os ultimos setores da particao
  rings[0].id = 0;
  rings[0].firstSector = base;
  rings[0].count = EVENT_SECTORS_CRITICAL;
  rings[1].id = 1;
  rings[1].firstSector = base + EVENT_SECTORS_CRITICAL;
  rings[1].count = EVENT_SECTORS_GENERAL;
  for (int i = 0; i < 2; i++) {
    rings[i].firstSeqOf = (uint32_t *)calloc(rings[i].count, sizeof(uint32_t));
    if (rings[i].firstSeqOf == nullptr) return false;
  }

  {
    EvLock lock;
    for (int i = 0; i < 2; i++) scanRing(rings[i]);
  }
  Serial.printf("[evt] flash: criticos %u..%u, gerais %u..%u\n",
                (unsigned)(rings[0].newest ? rings[0].oldest : 0), (unsigned)rings[0].newest,
                (unsigned)(rings[1].newest ? rings[1].oldest : 0), (unsigned)rings[1].newest);

  // Hora do ultimo dado gravado (antes de a coleta recomecar): serve para
  // estimar quanto tempo a placa ficou fora (evento TIME_VALID).
  uint32_t nw = logNewestSeq();
  if (nw != 0) {
    LogRecord r;
    if (logRead(nw, r) == LogReadResult::OK) lastDataEpochAtBoot = r.epoch;
  }

  queue = xQueueCreate(QUEUE_LEN, sizeof(EventRecord));
  if (queue == nullptr) return false;
  enabled = true;
  xTaskCreate(writerTask, "evlog", 3072, nullptr, 1, nullptr);
  return true;
}

void eventLog(uint16_t code, int32_t a, int32_t b, int32_t c, const char *text) {
  if (queue == nullptr) return;
  EventRecord e;
  memset(&e, 0, sizeof(e));
  time_t now = time(nullptr);
  e.epoch = now > VALID_TIME_MIN ? (uint32_t)now : 0;
  e.uptimeS = millis() / 1000UL;
  e.code = code;
  e.critical = code < 100 ? 1 : 0;
  e.a = a;
  e.b = b;
  e.c = c;
  if (text != nullptr) strncpy(e.text, text, sizeof(e.text) - 1);
  if (xQueueSend(queue, &e, 0) != pdTRUE) droppedCount++;
}

void eventlogFlush(uint32_t timeoutMs) {
  if (queue == nullptr) return;
  uint32_t t0 = millis();
  while ((uxQueueMessagesWaiting(queue) > 0 || writerBusy) && millis() - t0 < timeoutMs)
    vTaskDelay(pdMS_TO_TICKS(10));
}

void eventlogLogBoot() {
  int reason = (int)esp_reset_reason();
  int a = 0, b = 0, c = 0;
  sscanf(FW_VERSION, "%d.%d.%d", &a, &b, &c);
  eventLog(EVT_BOOT, reason, a * 10000 + b * 100 + c, (int32_t)ESP.getFreeHeap(), resetReasonName(reason));
}

uint32_t eventlogLastDataEpochAtBoot() { return lastDataEpochAtBoot; }

bool eventlogRead(bool critical, uint32_t seq, EventRecord &out) {
  if (!enabled) return false;
  Ring &r = rings[critical ? 0 : 1];
  EvLock lock;
  if (r.newest == 0 || seq > r.newest || seq < r.oldest || seq == 0) return false;
  uint32_t curFirst = r.firstSeqOf[r.curSector];
  uint32_t sector = r.curSector;
  if (seq < curFirst) {
    uint32_t back = (curFirst - seq + REC_PER_SECTOR - 1) / REC_PER_SECTOR;
    sector = (r.curSector + r.count - (back % r.count)) % r.count;
  }
  uint32_t f = r.firstSeqOf[sector];
  if (f == 0 || seq < f || seq >= f + REC_PER_SECTOR) {
    sector = r.count;
    for (uint32_t s = 0; s < r.count; s++) {
      if (r.firstSeqOf[s] != 0 && seq >= r.firstSeqOf[s] && seq < r.firstSeqOf[s] + REC_PER_SECTOR) { sector = s; break; }
    }
    if (sector == r.count) return false;
    f = r.firstSeqOf[sector];
  }
  uint32_t slot = seq - f;
  if (sector == r.curSector && slot >= r.curSlot) return false;
  if (!flashRead(absOff(r, sector) + HDR_SIZE + slot * REC_SIZE, &out, REC_SIZE)) return false;
  return recordOk(out, seq);
}

EventStats eventlogGetStats() {
  EventStats st = {};
  st.enabled = enabled;
  if (!enabled) return st;
  EvLock lock;
  st.critNewest = rings[0].newest;
  st.critOldest = rings[0].newest ? rings[0].oldest : 0;
  st.critCapacity = EVENT_SECTORS_CRITICAL * REC_PER_SECTOR;
  st.genNewest = rings[1].newest;
  st.genOldest = rings[1].newest ? rings[1].oldest : 0;
  st.genCapacity = EVENT_SECTORS_GENERAL * REC_PER_SECTOR;
  st.dropped = droppedCount;
  st.erasedSectors = erasedSectors;
  return st;
}

bool eventlogEraseAll() {
  if (!enabled) return false;
  EvLock lock;
  uint8_t zeros[HDR_SIZE];
  memset(zeros, 0, sizeof(zeros));
  bool ok = true;
  for (int i = 0; i < 2; i++) {
    for (uint32_t s = 0; s < rings[i].count; s++) {
      rings[i].firstSeqOf[s] = 0;
      flashWrite(absOff(rings[i], s), zeros, sizeof(zeros));
    }
    ok = formatRing(rings[i]) && ok;
  }
  return ok;
}

const char *eventName(uint16_t code) {
  switch (code) {
    case EVT_BOOT: return "BOOT";
    case EVT_WD_RESTART: return "WD_RESTART";
    case EVT_NOPROGRESS_RESTART: return "NOPROGRESS_RESTART";
    case EVT_OTA_START: return "OTA_START";
    case EVT_OTA_OK: return "OTA_OK";
    case EVT_OTA_FAIL: return "OTA_FAIL";
    case EVT_LOG_ERASED: return "LOG_ERASED";
    case EVT_LOG_ERROR: return "LOG_ERROR";
    case EVT_RESEND: return "RESEND";
    case EVT_WIFI_UP: return "WIFI_UP";
    case EVT_WIFI_DOWN: return "WIFI_DOWN";
    case EVT_MQTT_UP: return "MQTT_UP";
    case EVT_MQTT_DOWN: return "MQTT_DOWN";
    case EVT_MQTT_CONNECT_FAIL: return "MQTT_CONNECT_FAIL";
    case EVT_TIME_VALID: return "TIME_VALID";
    case EVT_INVERTER_FAIL_STREAK: return "INVERTER_FAIL_STREAK";
    case EVT_INVERTER_RECOVERED: return "INVERTER_RECOVERED";
    case EVT_INVERTER_FAULT_CHANGE: return "INVERTER_FAULT_CHANGE";
    case EVT_INVERTER_STATUS_CHANGE: return "INVERTER_STATUS_CHANGE";
    case EVT_SYNC_LOST: return "SYNC_LOST";
    case EVT_SYNC_SKIP_BAD: return "SYNC_SKIP_BAD";
    case EVT_MQTT_FORCE_RECONNECT: return "MQTT_FORCE_RECONNECT";
    case EVT_LOW_HEAP: return "LOW_HEAP";
    case EVT_COLLECT_WRITE_FAIL: return "COLLECT_WRITE_FAIL";
    case EVT_FALLBACK_ON: return "FALLBACK_ON";
    case EVT_FALLBACK_OFF: return "FALLBACK_OFF";
    default: return "?";
  }
}

const char *resetReasonName(int reason) {
  switch (reason) {
    case 1: return "POWERON";
    case 2: return "EXT";
    case 3: return "SW";
    case 4: return "PANIC";
    case 5: return "INT_WDT";
    case 6: return "TASK_WDT";
    case 7: return "WDT";
    case 8: return "DEEPSLEEP";
    case 9: return "BROWNOUT";
    case 10: return "SDIO";
    default: return "UNKNOWN";
  }
}

String eventToString(const EventRecord &e) {
  char buf[200];
  String ts = e.epoch ? timeFormatLocal(e.epoch) : String("(sem hora)");
  snprintf(buf, sizeof(buf), "#%u %s up=%us %s a=%d b=%d c=%d %s", (unsigned)e.seq, ts.c_str(),
           (unsigned)e.uptimeS, eventName(e.code), (int)e.a, (int)e.b, (int)e.c, e.text);
  return String(buf);
}
