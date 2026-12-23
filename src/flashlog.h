// =============================================================================
// flashlog.h  -  Log circular na flash interna (substitui o cartao SD) - v0.12.0
// =============================================================================
// PARA QUE SERVE
//   Guarda as leituras do inversor na memoria flash do proprio ESP32-S3, que
//   NAO perde dados ao reiniciar nem ao ficar desligada por dias. Funciona
//   como a gravacao de uma camera: quando o espaco acaba, o registro MAIS
//   ANTIGO e apagado para dar lugar ao novo (anel / ring buffer).
//
// ONDE FICA
//   Na particao de dados "spiffs" (3,4 MB) da tabela default_16MB.csv, que o
//   firmware NAO usa para mais nada. A tabela de particoes nao muda (isso so
//   da para fazer por cabo), entao o espaco e fixo: ~19 mil registros, ou
//   ~6,6 dias a 1 leitura a cada 30 s (o dobro disso se o inversor ficar
//   desligado a noite).
//
// COMO SOBREVIVE A FALHAS (queda de energia no meio da gravacao)
//   - Cada registro tem CRC32 e numero de sequencia. Registro com gravacao
//     interrompida e detectado e ignorado.
//   - O anel e dividido em setores de 4 KB; cada setor tem cabecalho com CRC.
//     O setor so e apagado quando chega a vez dele de ser reutilizado.
//   - Cada setor e apagado ~1 vez a cada volta completa do anel: a 30 s por
//     leitura, isso da ~55 apagamentos por setor por ano (a flash aguenta
//     ~100 mil).
//
// SE A PARTICAO NAO EXISTIR
//   O modulo cai para um anel pequeno em RAM (120 registros, nao persiste) e
//   avisa em log_ram=1 no diagnostico. Assim o envio para a nuvem continua.
// =============================================================================
#pragma once
#include <Arduino.h>
#include <stddef.h>
#include "inverter.h"

// Um registro armazenado: hora + os 50 campos (42 do inversor + 8 dos sensores). 212 bytes (v0.13.0).
struct LogRecord {
  uint32_t seq;                       // numero de sequencia (1, 2, 3...) continuo
  uint32_t epoch;                     // hora da leitura, epoch UTC
  float v[INVERTER_FIELD_COUNT];      // campos, na ordem de INVERTER_FIELDS
  uint32_t crc;                       // CRC32 de tudo que vem antes
};
static_assert(sizeof(LogRecord) == 212, "LogRecord deve ter 212 bytes");

enum class LogReadResult {
  OK,       // registro lido
  NOT_YET,  // esse numero ainda nao foi gravado (nada novo)
  GONE,     // ja foi sobrescrito (e mais antigo que o que ha no log)
  BAD       // existe, mas esta ilegivel (gravacao interrompida)
};

struct LogStats {
  bool persistent;        // true = flash; false = RAM (particao nao encontrada)
  uint32_t partitionSize; // bytes da particao
  uint32_t sectors;       // setores de 4 KB
  uint32_t capacity;      // quantos registros cabem no anel
  uint32_t oldestSeq;     // 0 se vazio
  uint32_t newestSeq;     // 0 se vazio
  uint32_t oldestEpoch;
  uint32_t newestEpoch;
  uint32_t appended;      // registros gravados desde o boot
  uint32_t erasedSectors; // setores apagados (reutilizados) desde o boot
  uint32_t torn;          // registros ilegiveis encontrados no ultimo boot
};

// Abre a particao, recupera o estado depois de reinicio/queda de energia.
// Chamar no setup(), antes de iniciar a coleta. Retorna false se caiu para RAM.
bool logInit();

// Grava uma leitura. Retorna false se a gravacao falhou.
bool logAppend(const InverterReading &r, uint32_t epoch);

// Le o registro de numero "seq".
LogReadResult logRead(uint32_t seq, LogRecord &out);

uint32_t logOldestSeq();  // 0 se vazio
uint32_t logNewestSeq();  // 0 se vazio

// Primeiro registro com hora >= epoch (0 se nenhum). Usado pelo reenvio remoto.
uint32_t logFindSeqFromEpoch(uint32_t epoch);

// Apaga TODO o log (rapido: invalida os cabecalhos; o apagamento fisico de
// cada setor acontece quando ele for reutilizado). Irreversivel.
bool logEraseAll();

LogStats logGetStats();

// Registro como linha de texto (para o comando "log tail").
String logRecordToCsv(const LogRecord &r);
