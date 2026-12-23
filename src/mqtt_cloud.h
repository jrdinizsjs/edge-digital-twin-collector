// =============================================================================
// mqtt_cloud.h  -  Cliente do MQTT PROPRIO (Mosquitto) com TLS validado - v0.12.7
// =============================================================================
// PARA QUE SERVE
//   Fala com o broker Mosquitto da Oracle (porta 8883, TLS com a CA embutida em
//   mqtt_ca.h). Cuida de: conexao com reconexao automatica (espera crescente),
//   Last Will ("offline" retido), publicacao com confirmacao (QoS 1 + PUBACK),
//   recebimento do rho(t) retido (Nuvem -> Edge) e medicao de latencia por eco.
//
// REGRAS DE USO
//   - service(), publish() e probeLatency() devem ser chamados SEMPRE da mesma
//     tarefa (a de nuvem, em cloud_communication.cpp). A unica funcao chamada de
//     outras tarefas e publishOfflineAndStop() (antes de um reinicio planejado);
//     um mutex protege o cliente nesse caso.
//   - publish() devolve true so quando o broker CONFIRMOU (PUBACK, QoS 1).
//     O registro do log so e marcado como enviado nesse caso (cloud_communication).
//   - Nenhum callback desta biblioteca pode publicar (a biblioteca nao permite
//     publicar de dentro do callback).
//
// TOPICOS (serial = MQTT_SERIAL)
//   gemeo-digital/edge/<serial>/telemetria        Edge -> Nuvem  QoS 1
//   gemeo-digital/edge/<serial>/status            Edge -> Nuvem  QoS 1, retido (online/offline, LWT)
//   gemeo-digital/edge/<serial>/diag              Edge -> Nuvem  QoS 0
//   gemeo-digital/edge/<serial>/evento            Edge -> Nuvem  QoS 1
//   gemeo-digital/edge/<serial>/latencia/req      Edge -> Nuvem  QoS 1  (o Node-RED devolve em /resp)
//   gemeo-digital/edge/<serial>/latencia/resp     Nuvem -> Edge  QoS 1
//   gemeo-digital/edge/<serial>/latencia/amostra  Edge -> Nuvem  QoS 0  (resultado de cada medicao)
//   gemeo-digital/edge/<serial>/twin/rho          Nuvem -> Edge  QoS 1, retido
// =============================================================================
#pragma once
#include <Arduino.h>

namespace mqtt_cloud {

enum class Topic { TELEMETRY, DIAG, EVENT, LATENCY_SAMPLE };

// Prepara o cliente (idempotente). Chamar uma vez no inicio da tarefa de nuvem.
void begin();

// Mantem a conexao: reconecta se preciso (pode BLOQUEAR ate ~35 s no handshake
// TLS) e atende a rede quando conectado. Chamar a cada volta da tarefa de nuvem.
void service();

// Usuario, senha e host disponiveis (NVS ou mqtt_credentials.h)?
bool configured();

// Estado da conexao (atualizado por service()/publish(); seguro de qualquer tarefa).
bool isConnected();
uint32_t connectCount();    // conexoes bem-sucedidas desde o boot
uint32_t failStreak();      // falhas de conexao seguidas
uint32_t downSeconds();     // ha quanto tempo esta sem conexao (0 se conectado)
uint32_t lastPublishMs();   // duracao do ultimo publish de telemetria (~1 RTT ate o broker)
int lastError();            // ultimo codigo de erro da biblioteca (0 = ok)
int lastTlsError();         // ultimo codigo de erro do mbedTLS na conexao (0 = nenhum)
const char *errName(int lwmqttErr);

// Publica uma mensagem JSON. Retorna true so apos o PUBACK (QoS 1) ou, em
// QoS 0, depois de entregue ao socket. Se falhar, a biblioteca derruba a conexao
// e service() reconecta.
bool publish(Topic topic, const char *json, size_t len);

// Mede UMA latencia de ida e volta Edge -> broker -> Node-RED -> broker -> Edge.
//   id       numero da amostra
//   rttUs    microssegundos entre o inicio do publish da requisicao e a chegada do eco
//   ackMs    milissegundos ate o PUBACK da requisicao (~1 RTT ate o broker)
// Bloqueia ate timeoutMs. Retorna false se o eco nao chegou.
bool probeLatency(uint32_t &id, uint32_t &rttUs, uint32_t &ackMs, uint32_t timeoutMs);

// Ultimo rho(t) recebido (mensagem retida twin/rho: {"rho":0.912,"t":1759424400}).
bool rhoValid();
float rho();
uint32_t rhoEpoch();     // campo "t" da mensagem (epoch UTC)
uint32_t rhoAgeS();      // segundos desde que a mensagem chegou (UINT32_MAX se nunca)

// Publica "offline" (retido) e desconecta LIMPO. Um DISCONNECT limpo NAO dispara
// o Last Will, entao antes de reinicio planejado (OTA, reboot) isto avisa a nuvem.
// Pode ser chamada de outra tarefa; se o cliente estiver ocupado, desiste em 2 s
// (o Last Will cobre).
void publishOfflineAndStop();

// Derruba a conexao atual (libera a memoria do TLS); service() reconecta.
void forceReconnect();

}  // namespace mqtt_cloud
