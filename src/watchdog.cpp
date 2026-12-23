// =============================================================================
// watchdog.cpp  -  Supervisor independente + "caixa-preta"
// =============================================================================
#include "watchdog.h"

#include <esp_attr.h>
#include "eventlog.h"
#include <esp_system.h>

// Tarefa sem bater o ponto por tanto tempo = travada. O pior caso legitimo
// (handshake TLS lento, leitura Modbus com timeout) fica bem abaixo de 1 minuto.
static const uint32_t STALE_MS = 60UL * 1000UL;
static const uint32_t CHECK_MS = 5000;

static volatile uint32_t lastBeatMs[WD_COUNT];
static volatile uint8_t lastStage[WD_COUNT];

// Caixa-preta. RTC_NOINIT_ATTR = memoria que SOBREVIVE a um reinicio por
// software (esp_restart) e tem lixo apos queda de energia. Por isso o valor
// "magico": so confiamos nos dados se ele conferir E o motivo do reset for
// por software.
static RTC_NOINIT_ATTR uint32_t bbMagic;
static RTC_NOINIT_ATTR uint8_t bbTrigger;
static RTC_NOINIT_ATTR uint8_t bbStage[WD_COUNT];
static RTC_NOINIT_ATTR uint32_t bbAgeS[WD_COUNT];
static RTC_NOINIT_ATTR uint32_t bbUptimeS;
static const uint32_t BB_MAGIC = 0xB10CB0C5UL;

static WdPrev prev = {false, 0, {0, 0}, {0, 0}, 0};

void wdBeat(WdTask task, uint8_t stage) {
  lastBeatMs[task] = millis();
  lastStage[task] = stage;
}

WdPrev wdPrevRestart() { return prev; }

static void wdTask(void *) {
  for (;;) {
    vTaskDelay(pdMS_TO_TICKS(CHECK_MS));
    uint32_t now = millis();
    for (int i = 0; i < WD_COUNT; i++) {
      uint32_t age = now - lastBeatMs[i];
      if (age > STALE_MS) {
        // Registra o estado de TODAS as tarefas (nao so a que disparou).
        for (int j = 0; j < WD_COUNT; j++) {
          bbStage[j] = lastStage[j];
          bbAgeS[j] = (now - lastBeatMs[j]) / 1000UL;
        }
        bbTrigger = (uint8_t)(i + 1);
        bbUptimeS = now / 1000UL;
        bbMagic = BB_MAGIC;
        Serial.printf("[wd] tarefa %d travada ha %u s (etapa %u); reiniciando\n",
                      i + 1, (unsigned)(age / 1000UL), (unsigned)lastStage[i]);
        Serial.flush();
        esp_restart();
      }
    }
  }
}

void wdStart() {
  // Le a caixa-preta do boot anterior e a consome (zera o magic).
  if (esp_reset_reason() == ESP_RST_SW && bbMagic == BB_MAGIC) {
    prev.valid = true;
    prev.trigger = bbTrigger;
    for (int j = 0; j < WD_COUNT; j++) {
      prev.stage[j] = bbStage[j];
      prev.ageS[j] = bbAgeS[j];
    }
    prev.uptimeS = bbUptimeS;
    {
      // Evento permanente do reinicio causado pelo supervisor (a caixa-preta so
      // dura ate o proximo boot; o evento fica para sempre).
      char txt[32];
      snprintf(txt, sizeof(txt), "nuv %u/%us col %u/%us", (unsigned)bbStage[0], (unsigned)bbAgeS[0],
               (unsigned)bbStage[1], (unsigned)bbAgeS[1]);
      uint8_t t = bbTrigger >= 1 && bbTrigger <= WD_COUNT ? bbTrigger : 1;
      eventLog(EVT_WD_RESTART, (int32_t)bbTrigger, (int32_t)bbAgeS[t - 1],
               (int32_t)(((uint32_t)bbStage[0] << 8) | bbStage[1]), txt);
    }
    Serial.printf("[wd] reinicio anterior: disparou a tarefa %u (nuvem etapa %u/%us, coleta etapa %u/%us)\n",
                  (unsigned)bbTrigger, (unsigned)bbStage[0], (unsigned)bbAgeS[0],
                  (unsigned)bbStage[1], (unsigned)bbAgeS[1]);
  }
  bbMagic = 0;

  uint32_t now = millis();
  for (int i = 0; i < WD_COUNT; i++) {
    lastBeatMs[i] = now;
    lastStage[i] = 0;
  }
  // Prioridade 2 (acima das tarefas de trabalho, que usam 1): o supervisor
  // continua rodando mesmo que outra tarefa esteja presa.
  xTaskCreate(wdTask, "watchdog", 3072, nullptr, 2, nullptr);
}
