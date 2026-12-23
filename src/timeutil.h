// =============================================================================
// timeutil.h  -  Hora do sistema: fonte unica e formatos (v0.12.0)
// =============================================================================
// PARA QUE SERVE
//   Todo registro do log leva a hora como "epoch UTC" (segundos desde 1970).
//   O epoch e a forma sem ambiguidade de fuso: nao ha mais mistura de UTC com
//   horario de Brasilia nos dados. So na hora de MOSTRAR (device_ts, console)
//   o epoch e convertido para horario de Brasilia (UTC-3).
//
// DE ONDE VEM A HORA
//   1) Relogio do sistema, se estiver valido (acertado por NTP e preservado
//      em reinicios por software).
//   2) Senao, o RTC PCF8563, se tiver uma data plausivel (>= 2024).
//   3) Senao, 0 = "sem hora": a coleta pula o ciclo em vez de gravar lixo.
// =============================================================================
#pragma once
#include <Arduino.h>

// Hora atual em epoch UTC, ou 0 se nao ha hora valida.
uint32_t timeNowEpoch();

// "AAAA-MM-DD HH:MM:SS" em horario de Brasilia (logs, console, device_ts).
String timeFormatLocal(uint32_t epoch);

// Converte "AAAA-MM-DD HH:MM:SS" (horario de Brasilia) em epoch UTC.
// Retorna 0 se o texto for invalido.
uint32_t timeParseLocal(const char *text);
