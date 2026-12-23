// =============================================================================
// main.cpp  -  Ponto de entrada do firmware Edge Collector
// =============================================================================
// Este arquivo so "monta" os modulos. Cada funcionalidade fica no seu proprio
// arquivo (settings, wifi_manager, ota_updater, console), para o programa ficar organizado
// e cada parte poder ser testada isoladamente.
//
// O framework Arduino chama:
//   setup()  uma vez, ao ligar/reiniciar a placa;
//   loop()   repetidamente, para sempre, depois do setup().
// =============================================================================
#include <Arduino.h>
#include <esp_ota_ops.h>
#include <esp_system.h>
#include "console.h"
#include "ota_updater.h"
#include "collector.h"
#include "cloud_communication.h"
#include "cloud_pull.h"
#include <Wire.h>
#include "rtc.h"
#include "sensores.h"
#include "sensores_config.h"
#include "eventlog.h"
#include "flashlog.h"
#include "remote_actions.h"
#include "modbus.h"
#include "settings.h"
#include "watchdog.h"
#include "wifi_manager.h"

// Versao do firmware. Vem do platformio.ini (build_flags -DFW_VERSION=...).
#ifndef FW_VERSION
#define FW_VERSION "0.0.0"
#endif

// =============================================================================
// ROLLBACK
// =============================================================================
// O bootloader do ESP32 marca o firmware recem-instalado como "PENDING_VERIFY"
// (aguardando confirmacao). Se o firmware nao se confirmar antes de ser
// reiniciado (por exemplo, se travar ou ser resetado pelo watchdog), o
// bootloader entende que ele e invalido e VOLTA AUTOMATICAMENTE ao firmware
// anterior na proxima inicializacao.
//
// A funcao abaixo e chamada pelo proprio framework Arduino logo no inicio do
// boot (em initArduino(), antes do setup). O nome "verifyRollbackLater" e
// reservado pelo framework: se retornar TRUE, o framework NAO confirma o
// firmware sozinho, e a responsabilidade passa para nos (confirmamos no loop
// apos o Wi-Fi conectar). Se retornar FALSE (padrao), o framework confirma
// imediatamente, sem verificar nada.
//
// FLUXO NORMAL (firmware funcionando):
//   boot -> verifyRollbackLater() retorna true -> setup() -> loop() ->
//   Wi-Fi conecta -> confirmamos -> placa segue normalmente
//
// FLUXO COM FIRMWARE QUEBRADO:
//   boot -> verifyRollbackLater() retorna true -> firmware trava ou
//   watchdog reinicia -> bootloader ve "PENDING_VERIFY" -> volta ao anterior
// =============================================================================
bool verifyRollbackLater() { return true; }

// Confirma o firmware em execucao como valido (cancela o rollback pendente).
// So deve ser chamada apos o Wi-Fi conectar, que e nossa prova minima de que
// o firmware esta funcionando.
static bool rollbackConfirmed = false;
static void confirmFirmware() {
  if (rollbackConfirmed) return;  // ja confirmado, nao precisa repetir
  esp_ota_img_states_t state;
  const esp_partition_t *running = esp_ota_get_running_partition();
  if (esp_ota_get_state_partition(running, &state) == ESP_OK) {
    if (state == ESP_OTA_IMG_PENDING_VERIFY) {
      esp_ota_mark_app_valid_cancel_rollback();
      Serial.println("[rollback] firmware confirmado como valido");
    } else {
      // Nao estava pendente: firmware de fabrica ou ja confirmado antes.
      Serial.println("[rollback] firmware ja confirmado (sem rollback pendente)");
    }
  }
  rollbackConfirmed = true;
}

// Traduz o codigo numerico do motivo do ultimo reset para um texto legivel.
// POR QUE: depois, se a placa reiniciar sozinha no campo, este texto no log
// diz se foi queda de energia, travamento (watchdog) ou reinicio de software.
static const char *resetReasonName(esp_reset_reason_t reason) {
  switch (reason) {
    case ESP_RST_POWERON:   return "POWERON (energia ligada)";
    case ESP_RST_SW:        return "SOFTWARE (ESP.restart)";
    case ESP_RST_PANIC:     return "PANIC (erro fatal no programa)";
    case ESP_RST_INT_WDT:   return "INT_WDT (watchdog de interrupcao)";
    case ESP_RST_TASK_WDT:  return "TASK_WDT (tarefa travada)";
    case ESP_RST_WDT:       return "OTHER_WDT (outro watchdog)";
    case ESP_RST_DEEPSLEEP: return "DEEPSLEEP";
    case ESP_RST_BROWNOUT:  return "BROWNOUT (tensao baixa)";
    default:                return "OUTRO";
  }
}

// Imprime a "identidade" da placa e do firmware ao iniciar.
static void printBootInfo() {
  const esp_partition_t *running = esp_ota_get_running_partition();
  esp_ota_img_states_t state;
  const char *stateStr = "desconhecido";
  if (running && esp_ota_get_state_partition(running, &state) == ESP_OK) {
    switch (state) {
      case ESP_OTA_IMG_NEW:             stateStr = "NEW"; break;
      case ESP_OTA_IMG_PENDING_VERIFY:  stateStr = "PENDING_VERIFY"; break;
      case ESP_OTA_IMG_VALID:           stateStr = "VALID"; break;
      case ESP_OTA_IMG_INVALID:         stateStr = "INVALID"; break;
      case ESP_OTA_IMG_ABORTED:         stateStr = "ABORTED"; break;
      default:                          stateStr = "UNDEFINED"; break;
    }
  }

  Serial.println();
  Serial.println("=== Edge Collector ===");
  Serial.printf("FW version : %s\n", FW_VERSION);
  Serial.printf("Build      : %s %s\n", __DATE__, __TIME__);
  Serial.printf("Chip       : %s rev %u, %u nucleo(s), %u MHz\n",
                ESP.getChipModel(), (unsigned)ESP.getChipRevision(),
                (unsigned)ESP.getChipCores(), (unsigned)ESP.getCpuFreqMHz());
  Serial.printf("Flash      : %u MB\n", (unsigned)(ESP.getFlashChipSize() / (1024 * 1024)));
  Serial.printf("PSRAM      : %u MB\n", (unsigned)(ESP.getPsramSize() / (1024 * 1024)));
  Serial.printf("Reset      : %s\n", resetReasonName(esp_reset_reason()));
  if (running != nullptr) {
    Serial.printf("Particao   : %s @ 0x%06x [%s]\n",
                  running->label, (unsigned)running->address, stateStr);
  }
}

void setup() {
  // Fuso de Brasilia (UTC-3), definido SEMPRE no boot. O relogio do sistema
  // sobrevive a reinicios por software (OTA, supervisor), mas a variavel de
  // fuso NAO: sem isto, depois de um reinicio o NTP gravava no RTC a hora em
  // UTC (3 h a frente) em vez da hora de Brasilia, misturando as duas no CSV.
  setenv("TZ", "BRT3", 1);
  tzset();

  Serial.begin(115200);  // porta serial (via CH340K) a 115200 bps
  delay(1500);           // tempo para o monitor serial conectar

  printBootInfo();

  // ORDEM IMPORTA: RTC, log e Modbus sao inicializados ANTES do Wi-Fi.
  // A coleta de dados nao depende da rede.
  settingsInit();        // 1) abre a memoria de configuracao (NVS)
  rtcInit();             // 2) verifica se o RTC PCF8563 esta presente
  // 2a) v0.13.0: sensores do Edge 2 (HT304N + NTC via ADS1115), no mesmo I2C do RTC.
  //     Sensor ausente = campos nao publicados; o Edge funciona como antes.
  sensoresInicia(Wire, SENSORES_CFG, rtcI2cMutex());
  sensoresIniciaTarefa();
  logInit();             // 3) abre o log circular na flash interna (v0.12.0: sem cartao SD)
  eventlogInit();        // 3a) registro permanente de eventos na flash (v0.12.6)
  eventlogLogBoot();     //     1o evento: motivo do reset, versao, heap
  applyRemoteActions();  // 3b) acoes remotas pedidas pelo firmware (remote_actions.h)
  modbusInit();          // 4) inicia a UART do RS-485 (Serial1)
  collectorStart();      // 5) inicia o ciclo automatico de leitura + gravacao
  wifiManagerStart();          // 6) inicia a tarefa que mantem o Wi-Fi conectado
  otaStart();                  // 7) inicia a tarefa de atualizacao remota (OTA)
  initializeCloudCommunication();  // 8) inicia a sincronizacao log -> broker proprio (MQTT/TLS); TagoIO so como reserva
  cloudPullStart();                // 9) inicia a busca dos parametros sintonizados (Fase 4)
  wdStart();                       // 10) supervisor: reinicia se coleta/envio travarem (v0.11.16)

  Serial.println("Digite 'help' para ver os comandos.");
}

void loop() {
  consolePoll();  // processa comandos digitados no monitor serial

  // Confirma o firmware assim que o Wi-Fi conectar pela primeira vez.
  // POR QUE AQUI E NAO NO setup(): o Wi-Fi conecta em segundo plano (numa
  // tarefa separada) e pode demorar alguns segundos. O loop fica verificando
  // ate a conexao acontecer, entao confirmamos na primeira vez que for valido.
  if (!rollbackConfirmed && wifiState() == WifiState::CONNECTED) {
    confirmFirmware();
  }

  // Sincroniza o RTC pela internet (NTP) assim que o Wi-Fi conectar. Sem
  // bateria de backup, o PCF8563 perde a hora a cada queda de energia, entao
  // isto substitui a necessidade de digitar "rtc set" manualmente apos cada
  // reinicio. Tenta a cada 60 s ate conseguir, e depois refaz 1x por dia
  // (o cristal do PCF8563 tem uma pequena deriva ao longo do tempo).
  static bool rtcSyncedOnce = false;
  static bool wifiWasUp = false;
  static bool ntpStartedNoRtc = false;
  static uint32_t lastRtcSyncAttempt = 0;
  const uint32_t RTC_RETRY_MS = 60UL * 1000UL;
  const uint32_t RTC_DAILY_RESYNC_MS = 24UL * 60UL * 60UL * 1000UL;
  if (wifiState() == WifiState::CONNECTED) {
    // v0.12.0: a hora vem do relogio do sistema (NTP), entao a primeira
    // sincronizacao acontece JA quando o Wi-Fi conecta (antes esperava 60 s).
    if (!wifiWasUp) {
      wifiWasUp = true;
      lastRtcSyncAttempt = millis() - RTC_RETRY_MS;
    }
    // Sem o chip RTC, rtcSyncFromNtp() nao faz nada; inicia o NTP direto.
    if (!rtcIsPresent() && !ntpStartedNoRtc) {
      ntpStartedNoRtc = true;
      configTzTime("BRT3", "pool.ntp.org", "time.google.com");
    }
    uint32_t interval = rtcSyncedOnce ? RTC_DAILY_RESYNC_MS : RTC_RETRY_MS;
    if (millis() - lastRtcSyncAttempt >= interval) {
      lastRtcSyncAttempt = millis();
      if (rtcSyncFromNtp()) rtcSyncedOnce = true;
    }
  }

  // "Batimento cardiaco": uma linha de status a cada 15 s.
  static uint32_t lastBeat = 0;
  if (millis() - lastBeat >= 15000) {
    lastBeat = millis();
    Serial.printf("[hb] %lu s | heap %u | wifi: %s\n",
                  (unsigned long)(millis() / 1000), (unsigned)ESP.getFreeHeap(),
                  wifiStatusLine().c_str());
  }

  delay(10);  // cede tempo de CPU as outras tarefas (Wi-Fi etc.)
}
