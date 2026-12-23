// =============================================================================
// sensores_config.h  -  Constantes de calibracao dos sensores do Edge 2 (v0.13.0)
// =============================================================================
// Estas constantes ficam versionadas no firmware. Ao mudar qualquer uma delas,
// incremente cal_ver (vai na telemetria e identifica o conjunto usado).
// =============================================================================
#pragma once
#include "sensores.h"

// Registrar sensores mesmo quando o inversor nao responde (noite): grava um
// registro so com G e temperaturas (os campos do inversor ficam nulos).
// Com DEBUG_SIM_MODE = 0 e o inversor desligado a noite, sem isto nao haveria
// nenhum registro de T_amb e G durante a noite.
#define SENSORES_REGISTRA_SEM_INVERSOR 1

static inline SensoresCfg sensoresCfgPadrao() {
  SensoresCfg c;
  c.endCel   = 0x48;      // ADS1115, ADDR no GND
  c.endNtc   = 0x48;      // mesmo chip (celula A0-A1, NTC1 A2, NTC2 A3). Use 0x49 se houver 2o chip
  c.vSup     = 3.300f;    // PREENCHER: medir os 3V3 da placa com multimetro
  c.rFixo    = 47000.0f;
  c.sMvKwm2  = 25.05f;    // HT304N MULTI, etiqueta do sensor
  c.alfa     = 0.0005f;   // 0,05 %/grau C
  c.vOffMv   = 0.0f;      // PREENCHER: media da leitura no escuro (mV)
  c.ntcR0[0] = 47000.0f;  c.ntcB[0] = 3950.0f;   // PREENCHER apos calibracao do NTC 1
  c.ntcR0[1] = 47000.0f;  c.ntcB[1] = 3950.0f;   // PREENCHER apos calibracao do NTC 2
  c.calVer   = 1;
  return c;
}
#define SENSORES_CFG (sensoresCfgPadrao())
