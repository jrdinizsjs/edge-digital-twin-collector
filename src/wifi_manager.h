// =============================================================================
// wifi_manager.h  -  Gerenciador de conexao Wi-Fi
// =============================================================================
// O QUE FAZ
//   Mantem a placa conectada a uma das redes salvas, sozinho, em segundo plano.
//   Se a conexao cair, ele procura de novo e reconecta, escolhendo a rede
//   conhecida com o sinal mais forte no momento.
// =============================================================================
#pragma once
#include <Arduino.h>

enum class WifiState {
  NO_NETWORKS,  // nenhuma rede salva na placa
  CONNECTING,   // procurando ou tentando conectar
  CONNECTED     // conectado, com IP
};

// Chamar uma vez no setup(), depois de settingsInit().
// Cria uma tarefa FreeRTOS que cuida do Wi-Fi para sempre.
void wifiManagerStart();

// Estado atual (leitura rapida, pode ser chamada de qualquer lugar).
WifiState wifiState();

// Texto pronto para log: rede, IP e intensidade do sinal.
String wifiStatusLine();
