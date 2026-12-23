// =============================================================================
// collector.cpp  -  Implementacao do ciclo de coleta
// =============================================================================
#include "collector.h"
#include "debug_sim.h"
#include "eventlog.h"
#include "inverter.h"
#include "sensores.h"
#include "sensores_config.h"
#include "remote_actions.h"
#include "flashlog.h"
#include "settings.h"
#include "timeutil.h"
#include "watchdog.h"

// Endereco Modbus do inversor. Fixo em 1 por enquanto (padrao de fabrica do
// Growatt); se no futuro houver mais de um inversor, isto vira configuravel.
static const uint8_t INVERTER_SLAVE_ID = 1;

uint32_t collectorIntervalSec() {
  if (COLLECT_INTERVAL_OVERRIDE_S > 0) return (uint32_t)COLLECT_INTERVAL_OVERRIDE_S;
  return settingsCollectorGetIntervalSec();
}

static TaskHandle_t collectorTaskHandle = nullptr;
static volatile bool forceNow = false;

static CollectorStats stats = {};
static SemaphoreHandle_t statsMutex;
struct CollectorLock {
  CollectorLock() { xSemaphoreTake(statsMutex, portMAX_DELAY); }
  ~CollectorLock() { xSemaphoreGive(statsMutex); }
};

// -----------------------------------------------------------------------------
// Executa UMA leitura completa: hora -> Modbus -> grava no log (flash).
// -----------------------------------------------------------------------------
// Acompanha o inversor REAL (antes de qualquer simulacao) e registra mudancas:
// falha prolongada de comunicacao, retorno, mudanca de falha e de estado.
static const uint32_t INV_STREAK_EVENT = 10;  // leituras seguidas sem resposta
static uint32_t invFailStreak = 0;
static bool invHaveLast = false;
static uint16_t invLastFault = 0;
static uint16_t invLastStatus = 0;

static void trackInverter(const InverterReading &r) {
  if (!r.valid) {
    invFailStreak++;
    if (invFailStreak == INV_STREAK_EVENT)
      eventLog(EVT_INVERTER_FAIL_STREAK, (int32_t)invFailStreak, (int32_t)r.status, 0, modbusResultName(r.status));
    return;
  }
  if (invFailStreak >= INV_STREAK_EVENT) eventLog(EVT_INVERTER_RECOVERED, (int32_t)invFailStreak);
  invFailStreak = 0;
  if (invHaveLast) {
    if (r.faultMaincode != invLastFault)
      eventLog(EVT_INVERTER_FAULT_CHANGE, (int32_t)invLastFault, (int32_t)r.faultMaincode, (int32_t)r.inverterStatus);
    if (r.inverterStatus != invLastStatus)
      eventLog(EVT_INVERTER_STATUS_CHANGE, (int32_t)invLastStatus, (int32_t)r.inverterStatus);
  }
  invLastFault = r.faultMaincode;
  invLastStatus = r.inverterStatus;
  invHaveLast = true;
}

static void runOneCycle() {
  CollectorLock lock;
  stats.totalAttempts++;

  // 1) Hora atual (epoch UTC): relogio do sistema (NTP) ou, na falta dele, o
  //    RTC. Sem hora valida o ciclo e pulado: gravar com hora errada
  //    contaminaria os dados da pesquisa.
  wdBeat(WD_COLLECTOR, 2);
  uint32_t epoch = timeNowEpoch();
  if (epoch == 0) {
    stats.totalFailures++;
    stats.lastSuccess = false;
    stats.lastError = "sem hora valida (aguardando NTP)";
    Serial.println("[collect] ciclo pulado: sem hora valida (aguardando NTP)");
    return;
  }
  stats.lastTimestamp = timeFormatLocal(epoch);

  // 2) Le o inversor por Modbus.
  wdBeat(WD_COLLECTOR, 3);
  InverterReading reading = {};
  bool simulated = false;
  if (DEBUG_SIM_MODE == 2) {
    // Modo de depuracao: ignora o inversor e usa a leitura simulada.
    debugSimReading(epoch, reading);
    simulated = true;
  } else {
    reading = inverterRead(INVERTER_SLAVE_ID);
    trackInverter(reading);
    if (!reading.valid && DEBUG_SIM_MODE == 1) {
      // Inversor sem resposta (ex.: a noite): usa a leitura simulada para
      // manter a cadeia ativa e validavel.
      debugSimReading(epoch, reading);
      simulated = true;
    }
  }
  // 2a) Sensores do Edge 2 (v0.13.0): anexa G e temperaturas medias do ciclo.
  //     Campo ausente fica NaN e nao e publicado.
  SensoresMinuto sm = sensoresMinuto();
  bool temSensor = !isnan(sm.gMed) || !isnan(sm.tMod) || !isnan(sm.tAmb);
  if (!reading.valid && SENSORES_REGISTRA_SEM_INVERSOR && temSensor) {
    // Inversor sem resposta (noite): registro so de sensores.
    ModbusResult st = reading.status;
    reading = {};
    inverterClearSensors(reading);
    reading.valid = true;
    reading.status = st;
    reading.sensorOnly = true;
  }
  if (reading.valid) {
    reading.gCel = sm.gMed; reading.gCelMax = sm.gMax; reading.gCelMin = sm.gMin;
    reading.tMod = sm.tMod; reading.tAmb = sm.tAmb; reading.tCel = sm.tCel;
    reading.sSens = (float)sm.sSens; reading.calVer = (float)sm.calVer;
  }
  if (!reading.valid) {
    stats.totalFailures++;
    stats.lastSuccess = false;
    stats.lastError = modbusResultName(reading.status);
    Serial.printf("[collect] %s | inversor: %s\n",
                  stats.lastTimestamp.c_str(), modbusResultName(reading.status));
    return;
  }

  // 3) Grava no log circular da flash interna (sobrevive a reinicio e a
  //    queda de energia; ver flashlog.h).
  wdBeat(WD_COLLECTOR, 4);
  bool saved = logAppend(reading, epoch);
  if (!saved) {
    stats.totalFailures++;
    stats.lastSuccess = false;
    stats.lastError = "falha ao gravar no log (flash)";
    if (stats.totalFailures % 20 == 1) eventLog(EVT_COLLECT_WRITE_FAIL, (int32_t)stats.totalFailures);
    Serial.printf("[collect] %s | leitura OK mas FALHA ao gravar no log\n",
                  stats.lastTimestamp.c_str());
    return;
  }

  stats.totalSuccess++;
  if (simulated) stats.totalSimulated++;
  stats.lastSuccess = true;
  stats.lastError = "";
  if (reading.sensorOnly) {
    Serial.printf("[collect] %s | inversor sem resposta | G=%.1f W/m2 Tmod=%.1f Tamb=%.1f s=0x%02X | gravado (so sensores)\n",
                  stats.lastTimestamp.c_str(), reading.gCel, reading.tMod, reading.tAmb, (unsigned)reading.sSens);
  } else {
    Serial.printf("[collect] %s | Pac=%.1fW Ppv=%.1fW G=%.1f Tmod=%.1f Tamb=%.1f s=0x%02X | gravado%s\n",
                  stats.lastTimestamp.c_str(), reading.pac, reading.ppv,
                  reading.gCel, reading.tMod, reading.tAmb, (unsigned)reading.sSens,
                  simulated ? " (SIMULADO)" : "");
  }
}

// -----------------------------------------------------------------------------
// Tarefa: dorme em passos de 1 s (para poder atender um pedido de "agora"
// rapidamente) e roda um ciclo quando o intervalo configurado se completa OU
// quando o console pede uma leitura imediata.
// -----------------------------------------------------------------------------
static void collectorTask(void *) {
  uint32_t elapsedSec = 0;

  // Pequena espera inicial: da tempo do RTC e do SD terminarem de iniciar
  // (eles sao inicializados logo antes desta tarefa comecar).
  vTaskDelay(pdMS_TO_TICKS(2000));

  for (;;) {
    wdBeat(WD_COLLECTOR, 1);
    uint32_t intervalSec = collectorIntervalSec();

    if (forceNow) {
      forceNow = false;
      elapsedSec = 0;
      runOneCycle();
    } else if (elapsedSec >= intervalSec) {
      elapsedSec = 0;
      runOneCycle();
    }

    vTaskDelay(pdMS_TO_TICKS(1000));
    elapsedSec++;
  }
}

void collectorStart() {
  statsMutex = xSemaphoreCreateMutex();
  // Pilha de 8 KB: o Modbus e a escrita no SD usam buffers proprios na pilha.
  xTaskCreate(collectorTask, "collector", 8192, nullptr, 1, &collectorTaskHandle);
  Serial.printf("[collect] iniciado, intervalo atual: %u s\n",
                (unsigned)collectorIntervalSec());
}

void collectorRequestNow() { forceNow = true; }

CollectorStats collectorGetStats() {
  CollectorLock lock;
  return stats;
}
