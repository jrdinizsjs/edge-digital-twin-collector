// =============================================================================
// eventlog.h  -  Registro PERMANENTE de eventos do sistema (v0.12.6)
// =============================================================================
// PARA QUE SERVE
//   Guarda, na flash interna, os eventos importantes do firmware (boot, motivo
//   do reinicio, travamentos, OTA, quedas de Wi-Fi/MQTT, falhas do inversor...).
//   Sobrevive a reinicio e a queda de energia, e e SEPARADO dos dados: as
//   leituras giram em dias, os eventos precisam durar meses.
//
// ONDE FICA
//   Nos ULTIMOS 48 setores da mesma particao "spiffs" do log de dados (192 KB),
//   sem mexer na tabela de particoes. O log de dados usa o resto da particao.
//
// DOIS ANEIS (cada um sobrescreve o proprio mais antigo)
//   CRITICO (codigos < 100), 16 setores = 1008 eventos: boot, reinicio pelo
//     supervisor, OTA, apagamento do log. Uma sequencia de quedas de Wi-Fi NAO
//     empurra esses registros para fora.
//   GERAL (codigos >= 100), 32 setores = 2016 eventos: Wi-Fi, MQTT, hora
//     valida, falhas do inversor, memoria baixa, perdas de envio.
//
// COMO E GRAVADO (para nunca travar quem registra)
//   eventLog() so coloca o evento numa fila em RAM e retorna na hora. Uma
//   tarefa propria grava na flash. Pode ser chamado de qualquer tarefa, de
//   callbacks de Wi-Fi e do supervisor, sem risco de bloquear. Se a fila encher
//   (rajada de eventos), o excesso e descartado e contado.
//
// COMO LER: console ("events status / tail / erase") e, no boot, os ultimos
//   eventos criticos sao enviados a nuvem (variaveis evt_*).
// =============================================================================
#pragma once
#include <Arduino.h>
#include <stddef.h>

constexpr uint32_t EVENT_SECTORS_CRITICAL = 16;
constexpr uint32_t EVENT_SECTORS_GENERAL = 32;
constexpr uint32_t EVENT_RESERVED_SECTORS = EVENT_SECTORS_CRITICAL + EVENT_SECTORS_GENERAL;

enum EventCode : uint16_t {
  // ---- CRITICOS (< 100) ----
  EVT_BOOT = 1,                // a=motivo do reset, b=versao (1205=0.12.5), c=heap livre
  EVT_WD_RESTART = 2,          // supervisor reiniciou: a=tarefa(1 nuvem,2 coleta), b=seg. parada, c=(etapa nuvem<<8)|etapa coleta
  EVT_NOPROGRESS_RESTART = 3,  // vigia de "sem progresso" reiniciou: a=seg. sem progresso
  EVT_OTA_START = 4,           // texto = versao nova
  EVT_OTA_OK = 5,              // firmware gravado, reiniciando; texto = versao
  EVT_OTA_FAIL = 6,            // a=causa (1 begin,2 http,3 tamanho,4 sha,5 end), b=detalhe
  EVT_LOG_ERASED = 7,          // log de dados apagado: a=token (0=console), b=1 ok/0 falhou
  EVT_LOG_ERROR = 8,           // erro grave no log de dados
  EVT_RESEND = 10,             // reenvio pedido por token: a=token, b=registro inicial
  // ---- GERAIS (>= 100) ----
  EVT_WIFI_UP = 100,           // a=RSSI, texto = rede
  EVT_WIFI_DOWN = 101,         // a=motivo, b=quedas omitidas desde o ultimo registro
  EVT_MQTT_UP = 102,           // broker proprio conectou: a=conexoes desde o boot
  EVT_MQTT_DOWN = 103,         // broker proprio caiu: a=erro da biblioteca MQTT
  EVT_MQTT_CONNECT_FAIL = 104, // falha ao conectar no broker proprio: a=erro da biblioteca, b=falhas seguidas, c=codigo TLS (-9984 = certificado nao confere)
  EVT_TIME_VALID = 105,        // 1a hora valida depois do boot: a=segundos desde o ultimo dado gravado (-1 = sem dado)
  EVT_INVERTER_FAIL_STREAK = 106, // inversor sem responder: a=leituras seguidas, b=resultado Modbus
  EVT_INVERTER_RECOVERED = 107,   // voltou a responder: a=leituras perdidas
  EVT_INVERTER_FAULT_CHANGE = 108,  // a=falha antes, b=falha agora, c=status
  EVT_INVERTER_STATUS_CHANGE = 109, // a=status antes, b=status agora
  EVT_SYNC_LOST = 110,         // registros sobrescritos antes do envio: a=quantos, b=de, c=ate
  EVT_SYNC_SKIP_BAD = 111,     // registro ilegivel pulado: a=numero
  EVT_MQTT_FORCE_RECONNECT = 112, // a=envios seguidos sem PUBACK
  EVT_LOW_HEAP = 113,          // a=heap minimo (bytes)
  EVT_COLLECT_WRITE_FAIL = 114,   // falha ao gravar leitura no log
  EVT_FALLBACK_ON = 115,       // v0.12.7: reserva TagoIO ligada: a=seg. sem broker proprio, b=ultimo erro MQTT, c=ultimo erro TLS
  EVT_FALLBACK_OFF = 116,      // v0.12.7: broker proprio voltou, reserva desligada: a=seg. em reserva
};

// Um evento armazenado: 64 bytes.
struct EventRecord {
  uint32_t seq;
  uint32_t epoch;     // hora (epoch UTC); 0 = ainda sem hora valida
  uint32_t uptimeS;   // segundos desde o boot
  uint16_t code;
  uint8_t critical;   // 1 = anel critico
  uint8_t reserved;
  int32_t a, b, c;
  char text[32];
  uint32_t crc;
};
static_assert(sizeof(EventRecord) == 64, "EventRecord deve ter 64 bytes");

struct EventStats {
  bool enabled;        // false = particao nao encontrada (eventos descartados)
  uint32_t critOldest, critNewest, critCapacity;
  uint32_t genOldest, genNewest, genCapacity;
  uint32_t dropped;    // eventos descartados (fila cheia)
  uint32_t erasedSectors;
};

// Abre a area de eventos na flash e inicia a tarefa de gravacao. Chamar no
// setup(), logo depois de logInit().
bool eventlogInit();

// Registra o evento de boot (motivo do reset, versao, heap).
void eventlogLogBoot();

// Registra um evento. Nunca bloqueia. "text" e truncado em 31 caracteres.
void eventLog(uint16_t code, int32_t a = 0, int32_t b = 0, int32_t c = 0, const char *text = "");

// Espera (ate timeoutMs) a fila esvaziar. Usar antes de um reinicio planejado.
void eventlogFlush(uint32_t timeoutMs);

// Leitura. Retorna false se o evento nao existe, foi sobrescrito ou esta ilegivel.
bool eventlogRead(bool critical, uint32_t seq, EventRecord &out);
EventStats eventlogGetStats();

// Hora do ultimo dado gravado no log de DADOS, lida no boot (0 = nenhum).
uint32_t eventlogLastDataEpochAtBoot();

// Apaga todos os eventos (irreversivel).
bool eventlogEraseAll();

const char *eventName(uint16_t code);
const char *resetReasonName(int reason);
String eventToString(const EventRecord &e);

// Gravacao direta, sem passar pela fila (usada pela tarefa de gravacao e testes).
bool eventlogWriteDirect(const EventRecord &e);
