// =============================================================================
// tagotip_client.h  -  Cliente do protocolo TagoTiP sobre MQTT
// =============================================================================
// PARA QUE SERVE
//   Fala especificamente o protocolo da TagoIO: conecta no broker MQTT deles,
//   monta mensagens no formato compacto do TagoTiP (ex.: "[pac:=2480.0#W]") e
//   interpreta as respostas (ACK) que o servidor manda de volta.
//
// REFERENCIA
//   Especificacao oficial: https://docs.tago.io/docs/tagotip/transports/mqtt
//   Formato do payload: variavel:=valor#unidade, separadas por ";", entre [ ].
// =============================================================================
#pragma once
#include <Arduino.h>

// Um campo a enviar: nome da variavel, valor numerico e unidade (opcional).
struct TagoTipField {
  const char *name;
  float value;
  const char *unit;  // nullptr = sem unidade
};

enum class TagoTipAck {
  NONE,        // nenhuma resposta chegou ainda (continue chamando tagotipLoop)
  OK,          // "OK|N" - servidor confirmou o recebimento
  ERROR,       // "ERR|..." - servidor rejeitou (ver ultimo erro)
  TIMEOUT      // nenhuma resposta dentro do prazo
};

// Inicializa o cliente (prepara o MQTT, mas ainda nao conecta).
// Chamar uma vez no setup(). As credenciais vem da NVS (settings.h).
void tagotipInit();

// Mantem a conexao MQTT viva: reconecta se necessario, processa mensagens
// recebidas. Chamar continuamente (a cada iteracao da tarefa de nuvem).
void tagotipLoop();

bool tagotipIsConnected();

// Publica UMA leitura (varios campos) no topico $tip/{serial}/push, com um
// texto de data/hora anexado como variavel "ts" (string, nao numerica).
// Retorna false se a mensagem nem saiu (ex.: desconectado ou payload grande
// demais). O sucesso da ENTREGA (confirmada pela nuvem) so e sabido depois,
// consultando tagotipLastAck().
// "tsVariable" e o nome da variavel de texto que leva a hora (padrao
// "device_ts"; as mensagens de diagnostico usam "diag_ts" para nao misturar).
bool tagotipPublishReading(const TagoTipField *fields, int fieldCount,
                            const String &timestampText,
                            const char *tsVariable = "device_ts");

// Derruba a conexao MQTT/TLS atual (liberando a memoria do TLS) e permite
// reconectar na proxima chamada de tagotipLoop(). Usado quando os envios
// ficam sem confirmacao varias vezes seguidas (conexao "meio morta").
void tagotipForceReconnect();

// Desconexao proposital (fim de uma rajada da reserva, v0.12.7). Libera o TLS.
void tagotipDisconnect();

// Quantas vezes o MQTT conectou com sucesso desde o boot (diagnostico).
uint32_t tagotipReconnectCount();

// Ultimo ACK recebido desde a ultima chamada a tagotipPublishReading, e o
// texto de erro associado (quando ERROR). "NONE" enquanto nao chegou nada.
TagoTipAck tagotipLastAck();
String tagotipLastError();
