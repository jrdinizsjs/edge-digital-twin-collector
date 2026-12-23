// =============================================================================
// debug_sim.h  -  Leitura SIMULADA do inversor, para validar a cadeia (v0.12.2)
// =============================================================================
// PARA QUE SERVE
//   Permite testar TODO o caminho dos dados com o inversor desligado (a noite,
//   ou sem o inversor ligado ao RS-485):
//       coleta -> log na flash -> MQTT/TLS -> TagoIO
//   A leitura simulada e DETERMINISTICA (depende so da hora), para voce poder
//   conferir os valores na nuvem:
//     - ppv oscila como uma senoide entre 500 W e 2500 W, periodo de 10 min
//       (ppv = 1500 + 1000 * sin(2*pi*(epoch % 600)/600));
//     - pac = 0,95 * ppv; vpv1/vpv2 = 300 V +/- 20 V; vac1 ~ 220 V; fac = 60 Hz;
//     - energy_today sobe de 0 a 10 kWh ao longo do dia UTC (epoch % 86400);
//     - temperatura 25..35 C.
//
//   COMO IDENTIFICAR NA NUVEM (para nunca confundir com dado real):
//     - status = 99 (o inversor real so usa 0 a 4);
//     - variavel dbg_sim = 1;
//     - variavel dbg_seq = numero de sequencia do registro no log. Em dados
//       corretos ela cresce de 1 em 1: um salto indica registro perdido, e um
//       valor repetido indica reenvio (duplicata).
// =============================================================================
#pragma once
#include <Arduino.h>
#include "inverter.h"

// Valor de "status" que marca um registro simulado.
constexpr uint16_t DEBUG_SIM_STATUS = 99;

// Preenche "r" com uma leitura simulada para a hora "epoch" (UTC).
void debugSimReading(uint32_t epoch, InverterReading &r);
