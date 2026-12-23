// =============================================================================
// cloud_communication.cpp  -  Sincronizador log -> nuvem (store-and-forward)
// =============================================================================
// COMO FUNCIONA (v0.12.7)
//   O log circular na flash interna (flashlog.h) e sempre a fonte de verdade:
//   toda leitura do inversor e gravada la primeiro (modulo collector), antes de
//   qualquer tentativa de envio. Este modulo envia os registros em ordem, do mais
//   antigo ainda nao confirmado para o mais novo, ao broker PROPRIO (mqtt_cloud).
//
//   CONFIRMACAO: um registro so e marcado como enviado depois do PUBACK do broker
//   (QoS 1). O progresso e o NUMERO DE SEQUENCIA do ultimo registro confirmado,
//   guardado na NVS (a cada PERSIST_EVERY_ACKS confirmacoes e ao alcancar o
//   presente). Um reinicio retoma de la; no pior caso reenvia ate 10 registros.
//   Duplicata e inofensiva: o ponto tem o mesmo "t" e a mesma tag no InfluxDB,
//   que o sobrescreve (garantia "pelo menos uma vez").
//
//   RESERVA (TagoIO): se o broker proprio ficar inalcancavel por FALLBACK_AFTER_S
//   (com Wi-Fi conectado), a placa passa a conectar na TagoIO em "rajadas" a cada
//   FALLBACK_BURST_INTERVAL_S: envia o diagnostico (e os eventos do boot), e
//   desconecta. So UMA sessao TLS existe por vez, entao o pico de memoria nao
//   aumenta. Os DADOS nao vao para a TagoIO: continuam no log e seguem para o
//   broker quando ele voltar.
//
//   Se a internet cair por dias, a coleta continua gravando. Quando o anel da
//   flash enche, os registros mais antigos sao sobrescritos; o que ficou sem
//   ser enviado e contado em "lost" (variavel diag_log_lost).
// =============================================================================
#include "cloud_communication.h"

#include <WiFi.h>
#include <cmath>
#include <esp_system.h>
#include <stdarg.h>
#include <time.h>

#include "collector.h"
#include "debug_sim.h"
#include "eventlog.h"
#include "flashlog.h"
#include "inverter.h"
#include "mqtt_cloud.h"
#include "mqtt_config.h"
#include "remote_actions.h"
#include "settings.h"
#include "tagotip_client.h"
#include "timeutil.h"
#include "watchdog.h"
#include "wifi_manager.h"

#ifndef FW_VERSION
#define FW_VERSION "0.0.0"
#endif

// ---- Tempos e limites ------------------------------------------------------------
// Espera pelo ACK da TagoIO (so na reserva).
static const uint32_t ACK_TIMEOUT_MS = 4000;
// Intervalo entre eventos enviados a TagoIO (limite de mensagens/min deles).
static const uint32_t TAGO_EVENT_INTERVAL_MS = 1200;
// Pausa entre registros quando HA backlog (o publish QoS 1 ja espera o PUBACK;
// isto so cede CPU as outras tarefas).
static const uint32_t BACKLOG_PAUSE_MS = 20;
// Pausa quando NAO ha nada a enviar (alcancou o presente). Tambem e a cadencia
// de client.loop() (keepalive e mensagens recebidas).
static const uint32_t IDLE_INTERVAL_MS = 500;
// Leituras seguidas ilegiveis do MESMO registro antes de pula-lo.
static const uint8_t BAD_RECORD_MAX_STRIKES = 3;
// Envios seguidos sem PUBACK ate derrubar e refazer a conexao.
static const uint32_t CONSEC_FAILS_RECONNECT = 5;
// Sem NENHUM progresso (PUBACK, "nada a enviar" ou diagnostico da reserva) por
// tanto tempo, com Wi-Fi conectado, a placa se reinicia sozinha. v0.12.7: subiu
// de 10 para 15 min porque a reserva so liga apos FALLBACK_AFTER_S (10 min) e
// precisa de tempo para agir antes deste ultimo recurso.
static const uint32_t NO_PROGRESS_RESTART_MS = 15UL * 60UL * 1000UL;
static_assert(NO_PROGRESS_RESTART_MS >= (FALLBACK_AFTER_S + 300UL) * 1000UL,
              "o vigia de sem-progresso deve esperar a reserva (FALLBACK_AFTER_S + 5 min)");
// Intervalo da mensagem de diagnostico.
static const uint32_t DIAG_INTERVAL_MS = 60UL * 1000UL;
// Salva o ponteiro de envio na NVS a cada tantas confirmacoes.
static const uint32_t PERSIST_EVERY_ACKS = 10;
// Eventos criticos enviados por boot.
static const uint32_t BOOT_EVENTS_MAX = 8;

static TaskHandle_t cloudTaskHandle = nullptr;

static SemaphoreHandle_t statsMutex;
static CloudSyncStats stats;
struct CloudLock {
  CloudLock() { xSemaphoreTake(statsMutex, portMAX_DELAY); }
  ~CloudLock() { xSemaphoreGive(statsMutex); }
};

static uint32_t ackedSeq = 0;         // ultimo registro confirmado pelo broker
static uint32_t acksSincePersist = 0; // confirmacoes ainda nao salvas na NVS
static uint8_t badStrikes = 0;        // leituras seguidas ruins do mesmo registro
static uint32_t statSkipped = 0;      // registros ilegiveis pulados desde o boot
static uint32_t consecFails = 0;      // envios seguidos sem PUBACK
static uint32_t lastProgressMs = 0;   // ultimo progresso (ver NO_PROGRESS_RESTART_MS)
static uint32_t lastSentEpoch = 0;    // hora do ultimo registro confirmado
static bool linePending = false;      // havia registro pendente na ultima tentativa

static bool fallbackActive = false;   // reserva TagoIO ligada
static uint32_t fallbackSinceMs = 0;
static uint32_t fallbackCount = 0;
static uint32_t lastBurstMs = 0;      // fim da ultima rajada (0 = nenhuma ainda)

static uint32_t probeOk = 0;          // amostras de latencia concluidas
static uint32_t probeTimeout = 0;     // amostras sem eco

static void persistAck() {
  settingsSyncSetAcked(ackedSeq);
  acksSincePersist = 0;
}

// =============================================================================
// MONTAGEM DE JSON (sem alocar memoria dinamica)
// =============================================================================
// Um unico buffer estatico, usado so pela tarefa de nuvem (nunca em paralelo).
static char g_json[2048];

// Acrescenta texto formatado ao buffer, a partir de "pos", sem estourar.
// Retorna false (e trava o buffer) se faltar espaco: o JSON incompleto nunca e enviado.
static bool jf(size_t &pos, const char *fmt, ...) __attribute__((format(printf, 2, 3)));
static bool jf(size_t &pos, const char *fmt, ...) {
  if (pos >= sizeof(g_json)) return false;
  va_list ap;
  va_start(ap, fmt);
  int n = vsnprintf(g_json + pos, sizeof(g_json) - pos, fmt, ap);
  va_end(ap);
  if (n < 0 || (size_t)n >= sizeof(g_json) - pos) {
    pos = sizeof(g_json);
    return false;
  }
  pos += (size_t)n;
  return true;
}

// Numero em JSON. 7 algarismos significativos (o que um float guarda).
// NaN/infinito nao existem em JSON: vira null (o Node-RED descarta campos null).
static bool jNum(size_t &pos, float v) {
  return std::isfinite(v) ? jf(pos, "%.7g", (double)v) : jf(pos, "null");
}

// Telemetria: {"seq":N,"t":EPOCH_UTC,"sim":1?,"d":{"status":0,"ppv":0,...}}
// Retorna o tamanho, ou 0 se nao coube.
static size_t buildTelemetryJson(const LogRecord &r, bool sim) {
  size_t pos = 0;
  bool ok = jf(pos, "{\"seq\":%lu,\"t\":%lu", (unsigned long)r.seq, (unsigned long)r.epoch);
  if (ok && sim) ok = jf(pos, ",\"sim\":1");  // registro simulado (modo de depuracao)
  if (ok) ok = jf(pos, ",\"d\":{");
  for (int i = 0; ok && i < INVERTER_FIELD_COUNT; i++) {
    ok = jf(pos, "%s\"%s\":", i ? "," : "", INVERTER_FIELDS[i].name) && jNum(pos, r.v[i]);
  }
  if (ok) ok = jf(pos, "}}");
  return ok ? pos : 0;
}

// =============================================================================
// DIAGNOSTICO (campos comuns ao broker proprio e a reserva TagoIO)
// =============================================================================
struct DiagField {
  const char *name;
  float v;
  const char *unit;
};
static const int DIAG_MAX = 48;
static DiagField g_diag[DIAG_MAX];       // estaticos: nao pesam na pilha da tarefa
static TagoTipField g_tagoFields[DIAG_MAX];

// Preenche g_diag. "compact" = so os campos essenciais (a reserva TagoIO tem um
// buffer MQTT menor e um limite de variaveis; a lista completa vai ao broker proprio).
static int collectDiag(uint32_t nowE, bool compact) {
  int n = 0;
  auto add = [&](const char *name, float v, const char *unit) {
    if (n < DIAG_MAX) g_diag[n++] = DiagField{name, v, unit};
  };

  int vMaj = 0, vMin = 0, vPat = 0;
  sscanf(FW_VERSION, "%d.%d.%d", &vMaj, &vMin, &vPat);

  CloudSyncStats st = cloudSyncGetStats();
  CollectorStats cs = collectorGetStats();
  LogStats ls = logGetStats();
  WdPrev wp = wdPrevRestart();  // caixa-preta do reinicio anterior (0 = nenhum)

  add("diag_fw", (float)(vMaj * 10000 + vMin * 100 + vPat), nullptr);
  add("diag_uptime", (float)(millis() / 1000UL), "s");
  add("diag_heap_free", (float)ESP.getFreeHeap(), "B");
  add("diag_heap_maxblk", (float)ESP.getMaxAllocHeap(), "B");
  add("diag_heap_min", (float)ESP.getMinFreeHeap(), "B");
  add("diag_rssi", (float)WiFi.RSSI(), "dBm");
  add("diag_reset", (float)esp_reset_reason(), nullptr);
  // Broker proprio: erro da biblioteca MQTT, codigo TLS (-9984 = certificado nao
  // confere), tempo sem conexao. Sem console, e assim que se descobre POR QUE
  // a placa nao fala com o broker.
  add("diag_own_err", (float)mqtt_cloud::lastError(), nullptr);
  add("diag_own_tls", (float)mqtt_cloud::lastTlsError(), nullptr);
  add("diag_own_down", (float)mqtt_cloud::downSeconds(), "s");
  add("diag_own_cfg", mqtt_cloud::configured() ? 1.0f : 0.0f, nullptr);
  add("diag_mqtt_conn", (float)mqtt_cloud::connectCount(), nullptr);  // conexoes ao broker proprio
  add("diag_fb", fallbackActive ? 1.0f : 0.0f, nullptr);              // reserva ligada
  add("diag_fb_n", (float)fallbackCount, nullptr);
  add("diag_pending", (float)st.pending, nullptr);
  add("diag_log_lost", (float)st.lost, nullptr);
  add("diag_log_hours", (ls.newestEpoch > ls.oldestEpoch) ? (float)(ls.newestEpoch - ls.oldestEpoch) / 3600.0f : 0.0f, "h");
  add("diag_col_ok", (float)cs.totalSuccess, nullptr);
  add("diag_col_fail", (float)cs.totalFailures, nullptr);
  add("diag_sim_mode", (float)DEBUG_SIM_MODE, nullptr);
  add("diag_evt_crit", (float)eventlogGetStats().critNewest, nullptr);  // total de eventos criticos ja registrados

  if (!compact) {
    add("diag_own_pub_ms", (float)mqtt_cloud::lastPublishMs(), "ms");  // ~1 RTT ate o broker
    add("diag_lag", lastSentEpoch ? (float)((long)nowE - (long)lastSentEpoch) : -1.0f, "s");
    add("diag_skipped", (float)statSkipped, nullptr);
    add("diag_fail", (float)st.totalFailed, nullptr);
    add("diag_log_ram", ls.persistent ? 0.0f : 1.0f, nullptr);
    add("diag_interval", (float)collectorIntervalSec(), "s");
    add("diag_evt_gen", (float)eventlogGetStats().genNewest, nullptr);
    add("diag_sim_count", (float)cs.totalSimulated, nullptr);
    add("diag_echo_ok", (float)probeOk, nullptr);
    add("diag_echo_to", (float)probeTimeout, nullptr);
    if (mqtt_cloud::rhoValid()) add("diag_rho_age", (float)mqtt_cloud::rhoAgeS(), "s");
    // Caixa-preta do ultimo reinicio causado pelo supervisor (watchdog.h).
    if (wp.valid) {
      add("diag_prev_task", (float)wp.trigger, nullptr);
      add("diag_prev_up", (float)wp.uptimeS, "s");
      add("diag_prev_cloud_stage", (float)wp.stage[0], nullptr);
      add("diag_prev_cloud_age", (float)wp.ageS[0], "s");
      add("diag_prev_col_stage", (float)wp.stage[1], nullptr);
      add("diag_prev_col_age", (float)wp.ageS[1], "s");
    }
  }

  // Alerta unico por boot quando a memoria livre chega perto do limite.
  static bool heapWarned = false;
  if (!heapWarned && ESP.getMinFreeHeap() < 70000) {
    heapWarned = true;
    eventLog(EVT_LOW_HEAP, (int32_t)ESP.getMinFreeHeap());
  }
  return n;
}

// Diagnostico no broker proprio: {"t":EPOCH,"d":{"diag_fw":1207,...}} (QoS 0).
static bool sendDiagnosticsOwn() {
  wdBeat(WD_CLOUD, 3);
  uint32_t nowE = timeNowEpoch();
  if (nowE == 0) return false;  // sem hora valida ainda
  int n = collectDiag(nowE, false);

  size_t pos = 0;
  bool ok = jf(pos, "{\"t\":%lu,\"d\":{", (unsigned long)nowE);
  for (int i = 0; ok && i < n; i++) {
    ok = jf(pos, "%s\"%s\":", i ? "," : "", g_diag[i].name) && jNum(pos, g_diag[i].v);
  }
  if (ok) ok = jf(pos, "}}");
  if (!ok) return false;

  wdBeat(WD_CLOUD, 4);
  return mqtt_cloud::publish(mqtt_cloud::Topic::DIAG, g_json, pos);
}

// =============================================================================
// EVENTOS DO BOOT
// =============================================================================
// Na 1a conexao depois de ligar, envia os ULTIMOS eventos CRITICOS (boot,
// reinicios, OTA...). A fila e retomada de onde parou se a conexao cair no meio.
static bool bootEventsSent = false;
static bool bootEvtPrepared = false;
static uint32_t bootEvtNext = 0, bootEvtEnd = 0;

static void prepareBootEvents() {
  if (bootEvtPrepared) return;
  bootEvtPrepared = true;
  EventStats es = eventlogGetStats();
  if (!es.enabled || es.critNewest == 0) {
    bootEventsSent = true;
    return;
  }
  uint32_t from = es.critNewest >= BOOT_EVENTS_MAX ? es.critNewest - (BOOT_EVENTS_MAX - 1) : es.critOldest;
  if (from < es.critOldest) from = es.critOldest;
  bootEvtNext = from;
  bootEvtEnd = es.critNewest;
}

// Evento no broker proprio: {"seq":N,"t":EPOCH,"d":{"code":1,"a":..,"b":..,"c":..,"up":..,"no_time":0}}
static size_t buildEventJson(const EventRecord &e, uint32_t stampEpoch) {
  size_t pos = 0;
  bool ok = jf(pos,
               "{\"seq\":%lu,\"t\":%lu,\"d\":{\"code\":%u,\"a\":%ld,\"b\":%ld,\"c\":%ld,\"up\":%lu,\"no_time\":%d}}",
               (unsigned long)e.seq, (unsigned long)stampEpoch, (unsigned)e.code, (long)e.a, (long)e.b,
               (long)e.c, (unsigned long)e.uptimeS, e.epoch == 0 ? 1 : 0);
  return ok ? pos : 0;
}

static void sendBootEventsOwn() {
  prepareBootEvents();
  if (bootEventsSent) return;
  uint32_t nowE = timeNowEpoch();
  if (nowE == 0) return;  // espera a hora valida
  while (bootEvtNext <= bootEvtEnd) {
    wdBeat(WD_CLOUD, 10);
    EventRecord e;
    if (eventlogRead(true, bootEvtNext, e)) {
      size_t len = buildEventJson(e, e.epoch ? e.epoch : nowE);
      if (len != 0 && !mqtt_cloud::publish(mqtt_cloud::Topic::EVENT, g_json, len)) return;  // tenta na proxima volta
    }
    bootEvtNext++;
  }
  bootEventsSent = true;
}

// Registra, uma vez por boot, quando a hora ficou valida e quanto tempo se
// passou desde o ultimo dado gravado (estima quedas de energia).
static void checkTimeEvent() {
  static bool done = false;
  if (done) return;
  uint32_t nowE = timeNowEpoch();
  if (nowE == 0) return;
  done = true;
  uint32_t last = eventlogLastDataEpochAtBoot();
  int32_t gap = (last != 0 && nowE >= last) ? (int32_t)(nowE - last) : -1;
  eventLog(EVT_TIME_VALID, gap);
}

// =============================================================================
// ENVIO DE UM REGISTRO AO BROKER PROPRIO
// =============================================================================
// Tenta enviar UM registro pendente. Retorna true se confirmado (PUBACK).
static bool trySendNext() {
  linePending = false;
  wdBeat(WD_CLOUD, 2);

  uint32_t seq = ackedSeq + 1;
  LogRecord rec;
  LogReadResult rr = logRead(seq, rec);

  if (rr == LogReadResult::NOT_YET) {
    // Nada novo. Se o ponteiro ficou ALEM do log (log apagado), volta ao fim.
    uint32_t newest = logNewestSeq();
    if (ackedSeq > newest) {
      Serial.printf("[cloud] ponteiro %u alem do log (%u); ajustando\n", (unsigned)ackedSeq, (unsigned)newest);
      ackedSeq = newest;
      persistAck();
    } else if (acksSincePersist > 0) {
      persistAck();  // alcancou o presente: salva o progresso
    }
    return false;
  }

  if (rr == LogReadResult::GONE) {
    // O anel girou e sobrescreveu registros ainda nao enviados.
    uint32_t oldest = logOldestSeq();
    if (oldest > seq) {
      CloudLock lock;
      stats.lost += oldest - seq;
      Serial.printf("[cloud] %u registro(s) sobrescrito(s) antes do envio; seguindo do %u\n",
                    (unsigned)(oldest - seq), (unsigned)oldest);
      eventLog(EVT_SYNC_LOST, (int32_t)(oldest - seq), (int32_t)seq, (int32_t)oldest);
      ackedSeq = oldest - 1;
      persistAck();
    }
    return false;
  }

  linePending = true;
  if (rr == LogReadResult::BAD) {
    // Gravacao interrompida (queda de energia): confere de novo antes de descartar.
    if (++badStrikes < BAD_RECORD_MAX_STRIKES) {
      Serial.printf("[cloud] registro %u ilegivel (tentativa %u/%u)\n", (unsigned)seq,
                    (unsigned)badStrikes, (unsigned)BAD_RECORD_MAX_STRIKES);
      return false;
    }
    badStrikes = 0;
    statSkipped++;
    Serial.printf("[cloud] registro %u ilegivel, pulando\n", (unsigned)seq);
    eventLog(EVT_SYNC_SKIP_BAD, (int32_t)seq);
    ackedSeq = seq;
    persistAck();
    return false;
  }
  badStrikes = 0;

  // Registro simulado (modo de depuracao): vai marcado com "sim":1.
  bool sim = (rec.v[0] == (float)DEBUG_SIM_STATUS);
  size_t len = buildTelemetryJson(rec, sim);
  if (len == 0) {
    // Nao deveria acontecer (42 campos cabem folgados no buffer). Se acontecer,
    // pula o registro em vez de travar o envio para sempre no mesmo ponto.
    statSkipped++;
    Serial.printf("[cloud] registro %u nao coube no buffer JSON, pulando\n", (unsigned)seq);
    eventLog(EVT_SYNC_SKIP_BAD, (int32_t)seq);
    ackedSeq = seq;
    persistAck();
    return false;
  }

  // QoS 1: so retorna true depois do PUBACK do broker (ou falha/timeout).
  wdBeat(WD_CLOUD, 4);
  bool ok = mqtt_cloud::publish(mqtt_cloud::Topic::TELEMETRY, g_json, len);

  CloudLock lock;
  if (ok) {
    wdBeat(WD_CLOUD, 5);
    ackedSeq = seq;  // so avanca depois do PUBACK: e a garantia de nao perder dado
    if (++acksSincePersist >= PERSIST_EVERY_ACKS) persistAck();
    stats.totalSent++;
    stats.lastError = "";
    consecFails = 0;
    lastProgressMs = millis();
    lastSentEpoch = rec.epoch;
    return true;
  }

  stats.totalFailed++;
  consecFails++;
  stats.lastError = String("mqtt: ") + mqtt_cloud::errName(mqtt_cloud::lastError());
  Serial.printf("[cloud] registro %u nao confirmado (%s)\n", (unsigned)seq, stats.lastError.c_str());
  if (consecFails >= CONSEC_FAILS_RECONNECT) {
    // Varios envios seguidos sem PUBACK: a conexao pode estar "meio morta".
    // Derruba e refaz o MQTT/TLS (tambem libera a memoria do TLS).
    Serial.println("[cloud] muitos envios sem PUBACK; refazendo a conexao MQTT");
    eventLog(EVT_MQTT_FORCE_RECONNECT, (int32_t)consecFails);
    consecFails = 0;
    mqtt_cloud::forceReconnect();
  }
  return false;
}

// =============================================================================
// LATENCIA Edge -> Nuvem -> Edge
// =============================================================================
#if LATENCY_PROBE_INTERVAL_S > 0
// Uma amostra: publica uma requisicao, o Node-RED devolve o eco e a placa mede
// o tempo de ida e volta no PROPRIO relogio (micros). Cada amostra vira uma
// mensagem em .../latencia/amostra (o Node-RED grava no InfluxDB).
static void runProbe() {
  wdBeat(WD_CLOUD, 12);
  uint32_t id = 0, rttUs = 0, ackMs = 0;
  bool ok = mqtt_cloud::probeLatency(id, rttUs, ackMs, LATENCY_PROBE_TIMEOUT_MS);
  if (!ok) {
    probeTimeout++;
    return;
  }
  probeOk++;
  uint32_t nowE = timeNowEpoch();
  if (nowE == 0) return;
  char b[128];
  int n = snprintf(b, sizeof(b), "{\"t\":%lu,\"id\":%lu,\"rtt_ms\":%.3f,\"ack_ms\":%lu,\"rssi\":%d}",
                   (unsigned long)nowE, (unsigned long)id, (double)rttUs / 1000.0, (unsigned long)ackMs,
                   (int)WiFi.RSSI());
  if (n > 0 && n < (int)sizeof(b)) mqtt_cloud::publish(mqtt_cloud::Topic::LATENCY_SAMPLE, b, (size_t)n);
}
#endif

// =============================================================================
// RESERVA TagoIO
// =============================================================================
#if TAGO_ROLE == 1

static bool tagoConfigured() {
  return settingsCloudGet("host").length() > 0 && settingsCloudGet("user").length() > 0 &&
         settingsCloudGet("pass").length() > 0 && settingsCloudGet("serial").length() > 0;
}

// Publica na TagoIO e espera o ACK.
static bool publishWait(const TagoTipField *f, int n, const String &ts, const char *tsVar) {
  wdBeat(WD_CLOUD, 4);
  if (!tagotipPublishReading(f, n, ts, tsVar)) return false;
  uint32_t start = millis();
  TagoTipAck ack = TagoTipAck::NONE;
  while (millis() - start < ACK_TIMEOUT_MS) {
    tagotipLoop();
    ack = tagotipLastAck();
    if (ack != TagoTipAck::NONE) break;
    vTaskDelay(pdMS_TO_TICKS(50));
  }
  return ack == TagoTipAck::OK;
}

// Diagnostico compacto na TagoIO (variaveis diag_*, com a hora em diag_ts).
static void sendDiagnosticsTago() {
  wdBeat(WD_CLOUD, 3);
  uint32_t nowE = timeNowEpoch();
  if (nowE == 0) return;
  int n = collectDiag(nowE, true);
  for (int i = 0; i < n; i++) g_tagoFields[i] = TagoTipField{g_diag[i].name, g_diag[i].v, g_diag[i].unit};
  if (publishWait(g_tagoFields, n, timeFormatLocal(nowE), "diag_ts")) {
    lastProgressMs = millis();  // a reserva funcionou: a placa nao esta "muda"
  } else {
    Serial.println("[cloud] diagnostico (reserva) sem confirmacao");
  }
}

// Eventos do boot na TagoIO (so se o broker proprio ainda nao os recebeu).
static void sendBootEventsTago() {
  prepareBootEvents();
  if (bootEventsSent) return;
  uint32_t nowE = timeNowEpoch();
  if (nowE == 0) return;
  while (bootEvtNext <= bootEvtEnd) {
    EventRecord e;
    if (eventlogRead(true, bootEvtNext, e)) {
      TagoTipField f[8];
      int n = 0;
      f[n++] = TagoTipField{"evt_code", (float)e.code, nullptr};
      f[n++] = TagoTipField{"evt_a", (float)e.a, nullptr};
      f[n++] = TagoTipField{"evt_b", (float)e.b, nullptr};
      f[n++] = TagoTipField{"evt_c", (float)e.c, nullptr};
      f[n++] = TagoTipField{"evt_up", (float)e.uptimeS, "s"};
      f[n++] = TagoTipField{"evt_seq", (float)e.seq, nullptr};
      if (e.epoch == 0) f[n++] = TagoTipField{"evt_no_time", 1.0f, nullptr};
      if (!publishWait(f, n, timeFormatLocal(e.epoch ? e.epoch : nowE), "evt_ts")) return;
      vTaskDelay(pdMS_TO_TICKS(TAGO_EVENT_INTERVAL_MS));
    }
    bootEvtNext++;
  }
  bootEventsSent = true;
}

// A reserva deve atuar? Wi-Fi conectado e o broker proprio inalcancavel ha
// FALLBACK_AFTER_S (ou sem credenciais: nao ha broker a esperar).
static bool fallbackWanted() {
  if (wifiState() != WifiState::CONNECTED) return false;
  if (!mqtt_cloud::configured()) return true;
  return mqtt_cloud::downSeconds() >= (uint32_t)FALLBACK_AFTER_S;
}

// Uma "rajada": conecta na TagoIO, envia diagnostico (e eventos pendentes) e
// DESCONECTA, liberando o TLS para o broker proprio tentar a sua vez.
static void runFallbackBurst() {
  uint32_t now = millis();
  if (!fallbackActive) {
    fallbackActive = true;
    fallbackSinceMs = now;
    fallbackCount++;
    lastBurstMs = 0;
    eventLog(EVT_FALLBACK_ON, (int32_t)mqtt_cloud::downSeconds(), mqtt_cloud::lastError(), mqtt_cloud::lastTlsError());
    Serial.printf("[cloud] broker proprio fora ha %u s: reserva TagoIO ligada\n", (unsigned)mqtt_cloud::downSeconds());
  }
  if (lastBurstMs != 0 && now - lastBurstMs < FALLBACK_BURST_INTERVAL_S * 1000UL) return;

  if (!tagoConfigured()) {  // sem credenciais da TagoIO: confere de novo so na proxima rajada
    lastBurstMs = millis();
    return;
  }

  wdBeat(WD_CLOUD, 11);  // etapa 11: rajada da reserva (conectar + enviar + desconectar)
  tagotipLoop();         // conecta se preciso (bloqueia ate ~34 s); respeita 5 s entre tentativas
  if (!tagotipIsConnected()) return;  // nova tentativa na proxima volta

  sendBootEventsTago();
  sendDiagnosticsTago();
  tagotipDisconnect();
  lastBurstMs = millis();
}

static void leaveFallback() {
  uint32_t secs = (millis() - fallbackSinceMs) / 1000UL;
  fallbackActive = false;
  tagotipDisconnect();  // garante que a TagoIO nao fica conectada junto com o broker proprio
  eventLog(EVT_FALLBACK_OFF, (int32_t)secs);
  Serial.printf("[cloud] broker proprio voltou (reserva ficou %u s ligada)\n", (unsigned)secs);
}

#endif  // TAGO_ROLE == 1

// =============================================================================
// TAREFA PRINCIPAL
// =============================================================================
static void cloudTask(void *) {
  vTaskDelay(pdMS_TO_TICKS(3000));  // da tempo do log/Wi-Fi comecarem

  ackedSeq = settingsSyncGetAcked();
  uint32_t newest = logNewestSeq();
  if (ackedSeq > newest) ackedSeq = newest;  // log apagado/refeito

  mqtt_cloud::begin();

  lastProgressMs = millis();
  uint32_t lastDiagMs = millis();
#if LATENCY_PROBE_INTERVAL_S > 0
  uint32_t lastProbeMs = millis();
#endif

  for (;;) {
    wdBeat(WD_CLOUD, 1);
    mqtt_cloud::service();  // (re)conecta ao broker proprio e atende a rede
    bool own = mqtt_cloud::isConnected();

    {
      CloudLock lock;
      stats.ackedSeq = ackedSeq;
      uint32_t nw = logNewestSeq();
      stats.pending = nw > ackedSeq ? nw - ackedSeq : 0;
      stats.fallbackActive = fallbackActive;
      stats.fallbackCount = fallbackCount;
      stats.echoOk = probeOk;
      stats.echoTimeout = probeTimeout;
    }

    checkTimeEvent();

    if (own) {
#if TAGO_ROLE == 1
      if (fallbackActive) leaveFallback();
#endif
      sendBootEventsOwn();
      trySendNext();
      // Conectado e sem nada a enviar (alcancou o presente, ou noite sem
      // leituras) tambem conta como "tudo certo" para o vigia abaixo.
      if (!linePending) lastProgressMs = millis();

#if LATENCY_PROBE_INTERVAL_S > 0
      // So mede com o canal livre (sem backlog): mede a rede, nao a fila.
      if (!linePending && millis() - lastProbeMs >= LATENCY_PROBE_INTERVAL_S * 1000UL) {
        lastProbeMs = millis();
        runProbe();
      }
#endif

      if (millis() - lastDiagMs >= DIAG_INTERVAL_MS) {
        lastDiagMs = millis();
        if (sendDiagnosticsOwn()) lastProgressMs = millis();  // conexao comprovadamente saudavel
      }
      wdBeat(WD_CLOUD, 6);
      vTaskDelay(pdMS_TO_TICKS(linePending ? BACKLOG_PAUSE_MS : IDLE_INTERVAL_MS));
    } else {
      linePending = false;
#if TAGO_ROLE == 1
      if (fallbackWanted()) runFallbackBurst();
#endif
      vTaskDelay(pdMS_TO_TICKS(500));
    }

    // Vigia: Wi-Fi conectado, nuvem configurada e nenhum progresso ha muito
    // tempo -> reinicia (a coleta e o ponteiro de envio ficam salvos na flash/NVS).
    if (cloudCommunicationState() != CloudState::NOT_CONFIGURED &&
        wifiState() == WifiState::CONNECTED &&
        millis() - lastProgressMs > NO_PROGRESS_RESTART_MS) {
      Serial.println("[cloud] sem progresso ha 15 min com Wi-Fi conectado; reiniciando");
      Serial.flush();
      eventLog(EVT_NOPROGRESS_RESTART, (int32_t)((millis() - lastProgressMs) / 1000UL));
      eventlogFlush(800);
      persistAck();
      mqtt_cloud::publishOfflineAndStop();  // reinicio planejado: avisa a nuvem
      delay(200);
      ESP.restart();
    }
  }
}

void initializeCloudCommunication() {
  statsMutex = xSemaphoreCreateMutex();
#if TAGO_ROLE == 1
  tagotipInit();
#endif
  // Pilha de 10 KB: o handshake TLS roda dentro desta tarefa.
  xTaskCreate(cloudTask, "cloud", 10240, nullptr, 1, &cloudTaskHandle);
}

CloudState cloudCommunicationState() {
  if (!mqtt_cloud::configured()) return CloudState::NOT_CONFIGURED;
  if (mqtt_cloud::isConnected()) return CloudState::CONNECTED;
  return wifiState() == WifiState::CONNECTED ? CloudState::CONNECTING : CloudState::DISCONNECTED;
}

bool isCloudConnected() { return mqtt_cloud::isConnected(); }

CloudSyncStats cloudSyncGetStats() {
  CloudLock lock;
  return stats;
}
