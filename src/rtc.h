// =============================================================================
// rtc.h  -  Relogio de tempo real (RTC PCF8563)
// =============================================================================
// PARA QUE SERVE
//   O ESP32 nao tem um relogio proprio que sobreviva a queda de energia (ele
//   volta sempre para 1970). O PCF8563 e um chip a parte, com sua propria
//   bateria/capacitor, que continua contando o tempo mesmo com a placa
//   desligada. Por isso cada leitura do inversor sera marcada com a hora
//   vinda DESTE chip, e nao do relogio interno do ESP32.
//
// INTERFACE: I2C, pinos e endereco confirmados nos testes anteriores do
//   projeto (SDA=GPIO48, SCL=GPIO47, endereco 0x51).
// =============================================================================
#pragma once
#include <Arduino.h>

// Um instante de tempo, já convertido de BCD para numeros normais.
struct RtcDateTime {
  uint16_t year;   // ex.: 2026
  uint8_t month;   // 1-12
  uint8_t day;     // 1-31
  uint8_t hour;    // 0-23
  uint8_t minute;  // 0-59
  uint8_t second;  // 0-59
};

// Inicializa o barramento I2C e confirma que o PCF8563 responde.
// Retorna true se o chip foi encontrado no endereco esperado.
bool rtcInit();

// true se o rtcInit() encontrou o chip.
bool rtcIsPresent();

// Le a data/hora atual do chip. Retorna false se o RTC nao estiver presente
// ou se a leitura falhar (ex.: chip perdeu a hora apos falta de bateria).
bool rtcRead(RtcDateTime &out);

// Ajusta a data/hora do chip (usado pelo comando do console).
bool rtcSet(const RtcDateTime &value);

// Ajusta o RTC PCF8563 a partir da hora da internet (NTP). Precisa de Wi-Fi
// conectado. Pode levar ate ~15 segundos (tempo de resposta do servidor
// NTP). Retorna false se nao conseguir hora valida dentro desse prazo.
//
// PARA QUE SERVE: sem bateria de backup, o PCF8563 perde a hora toda vez
// que a placa fica sem energia. Esta funcao permite reajustar o relogio
// automaticamente ao ligar, sem precisar digitar "rtc set" manualmente.
bool rtcSyncFromNtp();

// Mutex do barramento I2C (compartilhado com o modulo de sensores). So existe
// depois de rtcInit(). Devolve SemaphoreHandle_t como void*.
void *rtcI2cMutex();

// Formata para "AAAA-MM-DD HH:MM:SS" (usado nos logs e no nome dos arquivos).
String rtcFormat(const RtcDateTime &dt);
