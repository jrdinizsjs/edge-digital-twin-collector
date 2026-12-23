// =============================================================================
// rtc.cpp  -  Implementacao do RTC PCF8563
// =============================================================================
#include "rtc.h"
#include <Wire.h>
#include <time.h>

// Pinos e endereco: os MESMOS confirmados experimentalmente nos testes
// preliminares do projeto (nao inventados agora).
static const int RTC_SDA_PIN = 48;
static const int RTC_SCL_PIN = 47;
static const uint8_t PCF8563_ADDRESS = 0x51;

// Registrador onde comecam os dados de data/hora (0x02). Os 7 bytes
// seguintes sao, nesta ordem: segundos, minutos, horas, dia, dia-da-semana,
// mes, ano. Pulamos o dia-da-semana, porque nao precisamos dele.
static const uint8_t REG_DATETIME_START = 0x02;

static bool present = false;

// O "Wire" (I2C) NAO e seguro para uso simultaneo por varias tarefas: a coleta,
// o envio para a nuvem e o loop principal leem/gravam o RTC. Sem trava, duas
// transacoes podem se misturar. Este mutex serializa todo acesso ao chip.
static SemaphoreHandle_t i2cMutex = nullptr;
struct I2cLock {
  bool ok;
  I2cLock() : ok(i2cMutex == nullptr || xSemaphoreTake(i2cMutex, pdMS_TO_TICKS(2000)) == pdTRUE) {}
  ~I2cLock() { if (ok && i2cMutex != nullptr) xSemaphoreGive(i2cMutex); }
};

// O PCF8563 guarda os numeros em BCD (Binary-Coded Decimal): cada byte tem
// duas metades de 4 bits, e cada metade e um digito decimal separado.
// Exemplo: o numero 45 vira o byte 0x45 (não 0x2D, que seria 45 em binario
// puro). Por isso NAO da para usar o valor lido diretamente; e preciso
// "traduzir" com estas duas funcoes.
static uint8_t bcdToDec(uint8_t bcd) { return (bcd >> 4) * 10 + (bcd & 0x0F); }
static uint8_t decToBcd(uint8_t dec) { return ((dec / 10) << 4) | (dec % 10); }

bool rtcInit() {
  i2cMutex = xSemaphoreCreateMutex();
  Wire.begin(RTC_SDA_PIN, RTC_SCL_PIN);

  // "Ping" no endereco do chip: se ele responder (ACK), esta presente.
  Wire.beginTransmission(PCF8563_ADDRESS);
  present = (Wire.endTransmission() == 0);

  if (present) Serial.println("[rtc] PCF8563 encontrado no endereco 0x51");
  else Serial.println("[rtc] PCF8563 NAO respondeu no endereco 0x51 (verifique a fiacao)");
  return present;
}

bool rtcIsPresent() { return present; }

void *rtcI2cMutex() { return (void *)i2cMutex; }

bool rtcRead(RtcDateTime &out) {
  if (!present) return false;
  I2cLock lock;
  if (!lock.ok) return false;  // nao conseguiu a trava em 2 s: desiste desta leitura

  // Aponta para o primeiro registrador de data/hora...
  Wire.beginTransmission(PCF8563_ADDRESS);
  Wire.write(REG_DATETIME_START);
  if (Wire.endTransmission() != 0) return false;

  // ...e pede os 7 bytes seguintes (o chip incrementa o ponteiro sozinho).
  if (Wire.requestFrom((int)PCF8563_ADDRESS, 7) != 7) return false;

  // Cada byte de data/hora usa so ALGUNS bits; os demais tem outro
  // significado (ex.: bit 7 dos segundos indica "perda de energia detectada")
  // e precisam ser mascarados (& 0x7F etc.) antes de converter de BCD.
  uint8_t rawSec   = Wire.read() & 0x7F;
  uint8_t rawMin   = Wire.read() & 0x7F;
  uint8_t rawHour  = Wire.read() & 0x3F;
  uint8_t rawDay   = Wire.read() & 0x3F;
  Wire.read();  // dia da semana: nao usamos
  uint8_t rawMonth = Wire.read() & 0x1F;
  uint8_t rawYear  = Wire.read();  // 00-99 (ano completo, sem mascara)

  out.second = bcdToDec(rawSec);
  out.minute = bcdToDec(rawMin);
  out.hour   = bcdToDec(rawHour);
  out.day    = bcdToDec(rawDay);
  out.month  = bcdToDec(rawMonth);
  out.year   = 2000 + bcdToDec(rawYear);

  // Verificacao basica: se vier um valor impossivel, a leitura ou o chip
  // estao com problema (ex.: bateria acabou e a memoria corrompeu).
  bool valido = out.month >= 1 && out.month <= 12 && out.day >= 1 && out.day <= 31 &&
                out.hour <= 23 && out.minute <= 59 && out.second <= 59;
  if (!valido) Serial.println("[rtc] leitura com valores invalidos (RTC sem hora ajustada?)");
  return valido;
}

bool rtcSet(const RtcDateTime &value) {
  if (!present) return false;
  I2cLock lock;
  if (!lock.ok) return false;

  Wire.beginTransmission(PCF8563_ADDRESS);
  Wire.write(REG_DATETIME_START);
  Wire.write(decToBcd(value.second));
  Wire.write(decToBcd(value.minute));
  Wire.write(decToBcd(value.hour));
  Wire.write(decToBcd(value.day));
  Wire.write(0x00);  // dia da semana: nao usamos, grava 0
  Wire.write(decToBcd(value.month));
  Wire.write(decToBcd(value.year % 100));  // o chip so guarda 2 digitos do ano
  return Wire.endTransmission() == 0;
}

String rtcFormat(const RtcDateTime &dt) {
  char buf[24];
  snprintf(buf, sizeof(buf), "%04u-%02u-%02u %02u:%02u:%02u",
           dt.year, dt.month, dt.day, dt.hour, dt.minute, dt.second);
  return String(buf);
}

bool rtcSyncFromNtp() {
  if (!present) {
    Serial.println("[rtc] sem sincronizar: chip PCF8563 nao encontrado");
    return false;
  }

  // "Relogio valido" = depois de 14/11/2023. Antes disso o ESP32 ainda esta
  // no valor de fabrica (1970) e sabemos que a resposta do NTP ainda nao
  // chegou.
  const time_t VALID_TIME_MIN = 1700000000;

  if (time(nullptr) <= VALID_TIME_MIN) {
    Serial.println("[rtc] sincronizando horario (NTP)...");
    // NAO usar configTime(gmtOffset, daylightOffset, ...) aqui: essa funcao
    // do framework monta a string de fuso horario de um jeito que SEMPRE
    // acrescenta uma clausula de horario de verao, mesmo pedindo
    // daylightOffset=0 -- e isso corrompe o deslocamento (confirmado: o
    // resultado observado era hora UTC pura, como se o -3h nunca tivesse
    // sido aplicado). configTzTime() aceita a string de fuso diretamente,
    // sem essa transformacao. Formato POSIX classico "BRT3" = abreviacao de
    // 3 letras (Brasilia Time) + deslocamento (3 = UTC-3), sem horario de
    // verao. Evitamos a sintaxe com colchetes "<-03>3": ela e valida em
    // sistemas com biblioteca C completa (testei e funcionou aqui no meu
    // ambiente), mas o newlib usado no ESP32 tem um bug documentado com
    // esse formato (fica silenciosamente em UTC) -- confirmado tanto pela
    // falha observada na placa quanto pelo historico do proprio repositorio
    // do framework, que registra esse bug e a mesma correcao.
    configTzTime("BRT3", "pool.ntp.org", "time.google.com");
    uint32_t start = millis();
    while (time(nullptr) <= VALID_TIME_MIN && millis() - start < 15000) {
      delay(500);
    }
  }

  time_t now = time(nullptr);
  if (now <= VALID_TIME_MIN) {
    Serial.println("[rtc] NTP nao respondeu a tempo; RTC nao foi ajustado");
    return false;
  }

  struct tm local;
  localtime_r(&now, &local);  // ja convertido para o fuso configurado acima

  RtcDateTime dt;
  dt.year = local.tm_year + 1900;
  dt.month = local.tm_mon + 1;
  dt.day = local.tm_mday;
  dt.hour = local.tm_hour;
  dt.minute = local.tm_min;
  dt.second = local.tm_sec;

  if (!rtcSet(dt)) {
    Serial.println("[rtc] falha ao gravar a hora recebida do NTP no chip");
    return false;
  }

  Serial.printf("[rtc] sincronizado pela internet: %s (horario de Brasilia)\n", rtcFormat(dt).c_str());
  return true;
}
