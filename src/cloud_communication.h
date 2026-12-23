// =============================================================================
// cloud_communication.h  -  Contrato de comunicacao com a nuvem
// =============================================================================
// PARA QUE SERVE
//   Esta e a "porta" que o resto do firmware usa para falar com a nuvem, sem
//   saber o que existe por baixo.
//
// COMO SE ENCAIXA (v0.12.7)
//   cloud_communication   sincronizador log -> nuvem (esta interface)
//         |
//         +--> mqtt_cloud      broker PROPRIO (Mosquitto na Oracle, MQTT/TLS 8883):
//         |                    telemetria, diagnostico, eventos, latencia, rho(t)
//         |
//         +--> tagotip_client  TagoIO, so como RESERVA: quando o broker proprio
//                              fica inalcancavel, envia diagnostico + eventos
//                              para a placa nao ficar "cega" (ver mqtt_config.h)
// =============================================================================
#pragma once
#include <Arduino.h>

enum class CloudState {
  NOT_CONFIGURED,  // faltam host/usuario/senha do broker proprio
  DISCONNECTED,    // configurado, mas sem Wi-Fi
  CONNECTING,      // Wi-Fi ok, ainda sem conexao com o broker proprio
  CONNECTED        // conectado ao broker proprio
};

// Inicializa a comunicacao com a nuvem e inicia a tarefa que mantem a conexao
// e o sincronizador de dados pendentes. Chamar no setup(), depois do Wi-Fi.
void initializeCloudCommunication();

// Estado atual da conexao com o broker PROPRIO.
CloudState cloudCommunicationState();
bool isCloudConnected();

// Estatisticas do sincronizador (log -> nuvem), para o console.
struct CloudSyncStats {
  uint32_t ackedSeq;       // ultimo registro do log confirmado pelo broker (PUBACK)
  uint32_t pending;        // registros ainda nao enviados
  uint32_t totalSent;      // total de registros enviados desde o boot
  uint32_t totalFailed;    // tentativas sem confirmacao (serao repetidas)
  uint32_t lost;           // registros sobrescritos no log antes de serem enviados
  bool fallbackActive;     // reserva TagoIO ligada neste momento
  uint32_t fallbackCount;  // quantas vezes a reserva foi ligada desde o boot
  uint32_t echoOk;         // amostras de latencia concluidas
  uint32_t echoTimeout;    // amostras sem eco
  String lastError;
};
CloudSyncStats cloudSyncGetStats();
