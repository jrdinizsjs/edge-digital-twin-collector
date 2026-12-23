// =============================================================================
// collector.h  -  Ciclo automatico de coleta de dados do inversor
// =============================================================================
// PARA QUE SERVE
//   Junta os modulos anteriores (hora, log em flash, Modbus/inversor) num
//   ciclo automatico: a cada X segundos, le o inversor, marca a hora e grava
//   um registro no log circular da flash interna (flashlog.h). E este modulo que transforma a
//   placa em um coletor de dados de verdade, funcionando sozinho.
//
// FUNCIONA MESMO SEM WI-FI: a coleta e o registro local nao dependem da
//   rede. O Wi-Fi so importa para o OTA e para o envio futuro à nuvem.
// =============================================================================
#pragma once
#include <Arduino.h>

// Estatisticas do ciclo de coleta, para o comando "collect status".
struct CollectorStats {
  uint32_t totalAttempts;    // quantas leituras foram tentadas desde o boot
  uint32_t totalSuccess;     // quantas tiveram sucesso (gravadas no log)
  uint32_t totalFailures;    // quantas falharam (timeout, CRC, etc.)
  uint32_t totalSimulated;   // quantas leituras foram SIMULADAS (modo de depuracao)
  bool lastSuccess;          // resultado da ULTIMA tentativa
  String lastTimestamp;      // hora (do RTC) da ultima tentativa, formatada
  String lastError;          // motivo da ultima falha (vazio se sucesso)
};

// Inicia a tarefa de coleta. Chamar no setup(), depois de rtcInit(), logInit()
// e modbusInit(). O intervalo entre leituras vem da NVS (ver settings.h);
// pode ser alterado em tempo real pelo console, sem precisar reiniciar.
void collectorStart();

// Pede uma leitura AGORA, sem esperar o proximo ciclo (usado pelo console
// para testes). Nao bloqueia: o resultado sai nos logs [collect].
void collectorRequestNow();

// Copia as estatisticas atuais (usado pelo comando "collect status").
CollectorStats collectorGetStats();

// Intervalo EFETIVO entre leituras, em segundos: o valor fixo do firmware
// (COLLECT_INTERVAL_OVERRIDE_S em remote_actions.h), se houver; senao o da NVS.
uint32_t collectorIntervalSec();

